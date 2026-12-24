"""Race a real prepared service receipt read against its first journal append."""
import argparse
from pathlib import Path

from service_fixture import free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_runs_runtime import finished, submit, task


def inject(f):
    # Synchronize only the disposable copy. The normal worker creates the
    # journal, and the status reader must validate its new snapshot.
    for file, anchor, hook in [
        ("runs/manager.c", "    if ( !MdoAgentRunStart(Run, Error) )", '''
    (void)MdoHomeAtomicWrite("service/prepared","1",1,false);
    for (int i=0; i<2500; ++i) {
        bool read=false;
        if (MdoHomeExternalStat("service/reading",&read,NULL) && read) break;
        xrtSleep(2);
    }
'''),
        ("sessions/events.c", "    /* The journal appends complete lines.", '''
    if (Cursor && !Reader->File) {
        (void)MdoHomeAtomicWrite("service/reading","1",1,false);
        for (int i=0; i<2500; ++i) {
            bool ready=false;
            xfileinfo info={0};
            if (MdoHomeExternalStat(Path,&ready,&info) && ready && info.Size) {
                (void)MdoHomeAtomicWrite("service/overlap","1",1,false);
                break;
            }
            xrtSleep(2);
        }
    }
''')]:
        path = f.base / "src" / file
        source = path.read_text(encoding="utf-8")
        assert source.count(anchor) == 1
        path.write_text(source.replace(anchor, hook + anchor), encoding="utf-8")


def check(host):
    with isolated(host, prepare=inject) as f:
        port = free_port()
        _, _, key = provision(f)
        change(f, "configure", enabled=True, port=port)
        f.model.hold = True
        body = dict(input="first event")
        run = submit(port, key, "original", body)["run_id"]
        until((f.home / "service/prepared").exists)
        current = task(port, key, run)
        assert (f.home / "service/overlap").exists()
        assert not current["terminal"]
        f.model.release.set()
        assert finished(port, key, run)["status"] == "succeeded"
        assert submit(port, key, "original", body, 200)["run_id"] == run
        assert len(f.model.calls) == 1
        print("PASS first journal publication during receipt read, one execution")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

"""Transient transport loss and post-execution storage failures, real XS."""
import argparse
from pathlib import Path

from service_fixture import free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_artifacts_runtime import LongReply
from test_service_runs_runtime import http, submit, task


class DisconnectOnce(LongReply):
    attempts = 0

    def do_POST(self):
        type(self).attempts += 1
        if self.attempts == 1:
            self.rfile.read(int(self.headers["Content-Length"]))
            self.close_connection = True
            self.started.set()
            return
        super().do_POST()


def inject(f):
    # Emulate atomic replacement between the path lookup and opening the
    # actual handle, without scheduling-dependent races or production hooks.
    store = f.base / "src/service/store.c"
    source = store.read_text(encoding="utf-8")
    anchor = "MdoHomeOpenRead(Path)"
    assert source.count(anchor) == 1
    source = source.replace(anchor, "OpenSnapshot(Path)")
    store.write_text(source.replace("bool MdoServiceRead(", r'''
static xfile OpenSnapshot(cstr Path)
{
    bool swap=false;
    if (strstr(Path,"/result.json") &&
        MdoHomeExternalStat("service/swap",&swap,NULL) && swap) {
        const char next[]="{\"status\":\"succeeded\",\"terminal\":true,\"reason\":\"snapshot\"}";
        if (!MdoHomeAtomicWrite(Path,next,sizeof(next)-1,false)) return NULL;
    }
    return MdoHomeOpenRead(Path);
}
bool MdoServiceRead('''), encoding="utf-8")
    for file, anchor, name in [
        ("store.c", "    size_t Size = 0u;\n    char* Json = xrtJsonStringify", "result.json"),
        ("result_retry.inc.c", "    return MdoHomeAtomicWrite(Path,Text,Bytes,false);", "output.txt"),
    ]:
        path = f.base / "src/service" / file
        source = path.read_text(encoding="utf-8")
        assert source.count(anchor) == 1
        block = f'''    if (strstr(Path,"/{name}")) {{
        bool exists=false;
        xfileinfo stat;
        if (MdoHomeExternalStat("service/break-{name}", &exists, &stat) && exists) {{
            (void)MdoHomeAtomicWrite("service/paused-{name}","1",1,false);
            return false;
        }}
    }}
'''
        path.write_text(source.replace(anchor, block + anchor), encoding="utf-8")


def check(host):
    with isolated(host, handler=DisconnectOnce, prepare=inject) as f:
        port = free_port()
        app, _, key = provision(f, scopes=["read", "submit", "files"])
        change(f, "configure", enabled=True, port=port)
        for i, name in enumerate(("result.json", "output.txt"), 1):
            marker = f.home / "service" / ("break-" + name)
            marker.touch()
            body = dict(input="report", external_id=name)
            run = submit(port, key, name, body)["run_id"]
            assert f.model.started.wait(5)
            until((marker.parent / ("paused-" + name)).exists, seconds=35)
            until(lambda: task(port, key, run).get("reason") == "result_storage")
            view = task(port, key, run)
            assert view["status"] == "waiting_service" and not view["terminal"]
            assert submit(port, key, name, body)["run_id"] == run
            result = marker.parent / "jobs" / run / "result.json"
            assert not result.exists()
            marker.unlink()
            until(result.exists)  # No polling client needed for recovery.
            f.stop()
            f.start()
            done = submit(port, key, name, body, 200)
            assert done["run_id"] == run and done["status"] == "succeeded"
            first = http(port, key, done["output"]["href"])
            last = http(port, key, done["output"]["href"] + "?offset=" + str(first["next_offset"]))
            assert first["text"] + last["text"] == LongReply.text
            assert len(f.model.calls) == i and f.model.attempts == i + 1
        (f.home / "service/swap").touch()
        assert task(port, key, run)["reason"] == "snapshot"
        assert len(f.model.calls) == 2
        print("PASS reconnect, storage retry and snapshot replacement without re-execution")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

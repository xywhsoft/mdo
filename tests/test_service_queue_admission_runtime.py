"""Queue admission I/O may delay a start, never lose or duplicate it."""
import argparse
from pathlib import Path
import time

from service_fixture import free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_runs_runtime import cancel, finished, submit, task


def inject(f):
    # Only the test copy of the queue fails. Exercise both outcomes of an
    # uncertain write, then lose the dispatcher's first observation or repair.
    api = f.base / "src/api"
    path = api / "queue.c"
    src = path.read_text(encoding="utf8")
    mark = "static bool MdoQueueReceiptClaim("
    start = src.index(mark)
    end = src.index("static bool MdoQueueLoad(", start)
    helper = """
static bool Fault(cstr Stage)
{
    char Path[96]; bool Exists=false;
    snprintf(Path,sizeof(Path),"service/block-%s",Stage);
    if (!MdoHomeExternalStat(Path,&Exists,NULL) || !Exists) return false;
    snprintf(Path,sizeof(Path),"service/seen-%s",Stage);
    MdoHomeAtomicWrite(Path,"1",1,false);
    return true;
}
"""
    body = src[start:end].replace("return Written > 0", 'return !Fault("claim") && Written > 0')
    body = body.replace("Written, false);", 'Written, false) && !Fault("persisted");')
    assert body.count("Fault(") == 2
    path.write_text(src[:start] + helper + body + src[end:], encoding="utf8")
    path = api / "queue_dispatch.inc.c"
    src = path.read_text(encoding="utf8")
    for line, fault in [("MdoQueueRead(Path, Session->ProjectId, Session->Id, &After)", "read"),
                        ("MdoQueueWrite(Path, &After)", "repair")]:
        assert src.count(line) == 1
        src = src.replace(line, f'!Fault("{fault}") && {line}')
    path.write_text(src, encoding="utf8")


def check(host, cases):
    with isolated(host, prepare=inject) as f:
        port = free_port()
        app, kid, key = provision(f)
        reader = change(f, "issue_key", app_id=app["id"], name="observer", scopes=["read"])["secret"]
        change(f, "configure", enabled=True, port=port)
        flags = f.home / "service"
        for case in cases:
            faults = ["persisted" if case.startswith("persisted") else "claim"]
            if case in ("read", "repair", "restart", "persisted-read"):
                faults.append("repair" if case == "repair" else "read")
            for name in faults:
                (flags / ("seen-" + name)).unlink(missing_ok=True)
                (flags / ("block-" + name)).touch()
            before = len(f.model.calls)
            body = dict(input="fixture", external_id=case)
            run = submit(port, key, case, body)["run_id"]
            until(lambda: all((flags / ("seen-" + name)).exists() for name in faults))
            if case == "restart":
                f.stop()
            if case == "cancel":
                cancel(port, key, run)
            if case == "revoke":
                change(f, "revoke_key", key_id=kid)
            for name in faults:
                (flags / ("block-" + name)).unlink()
            if case.startswith("persisted") or case == "restart":
                if case == "restart":
                    f.start()
                expected = "paused" if case == "restart" else "reconciling"
                until(lambda: task(port, key, run)["status"] == expected)
                time.sleep(1)
                assert task(port, key, run)["status"] == expected
                assert len(f.model.calls) == before
            elif case == "revoke":
                until(lambda: task(port, reader, run)["status"] == "paused")
                assert len(f.model.calls) == before
            elif case == "cancel":
                assert finished(port, reader, run)["status"] == "cancelled"
                assert len(f.model.calls) == before
            else:
                def settled():
                    view = task(port, key, run)
                    return view if view["terminal"] or view["status"] == "paused" else None
                view = until(settled)
                assert view["status"] == "succeeded", (case, view["status"], view.get("reason"))
                assert submit(port, key, case, body, 200)["run_id"] == run
                assert len(f.model.calls) == before + 1
            print(case, "PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("cases", nargs="*")
    args = parser.parse_args()
    check(args.host, args.cases or ["claim", "read", "repair", "cancel", "persisted",
                                    "persisted-read", "restart", "revoke"])

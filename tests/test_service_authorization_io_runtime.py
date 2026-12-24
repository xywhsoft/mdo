"""A read error cannot grant access or permanently cancel an authorized job."""
import argparse
from pathlib import Path
import time

from service_fixture import free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_runs_runtime import cancel, finished, submit, task


def inject(f):
    # Only the disposable runtime loses the reads. Status endpoints and
    # cancellation stay available so this observes the real scheduler.
    for file, stage, anchor in [
        ("job.c", "dispatch", "MdoServiceJobRead(Id,false,&Record)"),
        ("job.c", "result", "MdoServiceJobRead(Id,true,&Final)"),
        ("job.c", "seal", "MdoServiceSealJob(Id,Record)"),
        ("sessions.c", "authorization", "MdoServiceJobRead(Id,false,&Job)"),
        ("sessions.c", "binding", "MdoServiceSessionsOpen(&T,&F)")]:
        path = f.base / "src/service" / file
        source = path.read_text(encoding="utf8")
        helper = f'''
static bool Check_{stage}(void)
{{
    bool block=false;
    if (MdoHomeExternalStat("service/block-{stage}",&block,NULL) && block) {{
        MdoHomeAtomicWrite("service/seen-{stage}","1",1,false);
        return false;
    }}
    return true;
}}
'''
        at = source.index("bool MdoServiceWorkCheck(" if file == "job.c" else "static bool MdoServiceCheckWork(")
        assert source[at:].count(anchor) == 1, anchor
        source = source[:at] + helper + source[at:].replace(anchor, f"(Check_{stage}() && {anchor})", 1)
        path.write_text(source, encoding="utf8")
    path = f.base / "src/service/sessions.c"
    source = path.read_text(encoding="utf8")
    # Arm the metadata fault after admission.
    source = source.replace("MdoSession* Session=MdoSessionLoad(P->Project,Id,&Error);", """
    bool block=false, armed=false;
    MdoSession* Session=NULL;
    if (MdoHomeExternalStat("service/block-meta",&block,NULL) && block &&
        MdoHomeExternalStat("service/arm-meta",&armed,NULL) && armed) {
        MdoHomeAtomicWrite("service/seen-meta","1",1,false);
        Error.eCode=XWORK_ERROR_IO;
        xrtSetErrorKind(XERR_IO);
    } else Session=MdoSessionLoad(P->Project,Id,&Error);""", 1)
    start = source.index("static bool MdoServiceCheckWork(")
    tail = source[start:].replace("bool Ok=Read", 'MdoHomeAtomicWrite("service/arm-meta","1",1,false); bool Ok=Read', 1)
    path.write_text(source[:start] + tail, encoding="utf8")


def check(host, stages):
    with isolated(host, prepare=inject) as f:
        app, kid, key = provision(f)
        port = free_port()
        reader = change(f, "issue_key", app_id=app["id"], name="observer", scopes=["read"])["secret"]
        change(f, "configure", enabled=True, port=port)
        for name in stages:
            stage = name if name not in ("cancel", "revoke", "rename", "other_key") else "authorization"
            block = f.home / "service" / ("block-" + stage)
            seen = block.with_name("seen-" + stage)
            seen.unlink(missing_ok=True)
            block.with_name("arm-meta").unlink(missing_ok=True)
            block.touch()
            count = len(f.model.calls)
            body = dict(input="fixture", external_id=name)
            run = submit(port, key, name, body)["run_id"]
            until(seen.exists)
            time.sleep(.35)
            if stage == "meta":
                # The status endpoint also needs the unreadable session.
                assert task(port, reader, run, 503)["error"]["code"] == "service_unavailable"
            else:
                view = task(port, reader, run)
                print(name, view["status"], view.get("reason", ""), flush=True)
                assert not view["terminal"] and view["status"] != "paused"
                if stage in ("authorization", "binding"):
                    assert view["status"] == "waiting_service" and view["reason"] == "storage"
            assert len(f.model.calls) == count
            if name == "revoke":
                change(f, "revoke_key", key_id=kid)
            elif name == "cancel":
                cancel(port, key, run)
            elif name == "rename":
                change(f, "update_app", app_id=app["id"], name="Renamed")
            elif name == "other_key":
                other = change(f, "issue_key", app_id=app["id"], name="other", scopes=["read"])
                change(f, "revoke_key", key_id=other["secret"][4:36])
            if name in ("cancel", "revoke"):
                assert finished(port, reader, run)["status"] == "cancelled"
                block.unlink()
                assert len(f.model.calls) == count
            else:
                block.unlink()
                assert finished(port, reader, run)["status"] == "succeeded"
                assert submit(port, key, name, body, 200)["run_id"] == run
                assert len(f.model.calls) == count + 1
            print(name, "PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("stages", nargs="*")
    args = parser.parse_args()
    check(args.host, args.stages or ["dispatch", "result", "seal", "authorization", "binding", "meta",
                                    "rename", "other_key", "cancel", "revoke"])

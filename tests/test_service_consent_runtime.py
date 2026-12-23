"""Local consent must win against delayed requests and queued admission."""
import argparse
from pathlib import Path
import time

from service_fixture import free_port, isolated
from test_service_access_runtime import provision, change
from test_service_listener_runtime import http
from test_service_runs_runtime import RUNS, submit, task, finished
from test_service_sessions_runtime import SESSIONS


def check(host):
    with isolated(host) as f:
        port=free_port()
        app, _, key=provision(f)
        change(f,"configure",enabled=True,port=port)

        def manage(action, expected=200, **fields):
            return change(f,action,expected,app_id=app["id"],**fields)

        f.model.hold=True
        first=submit(port,key,"1",dict(input="work",external_id="x"))
        sid=first["session_id"]
        assert f.model.started.wait(4)
        second=submit(port,key,"2",dict(input="follow",session_id=sid))
        rows=manage("bindings")
        assert rows["items"][0]["session_id"]==sid and rows["items"][0]["running"]
        hold=manage("takeover",session_id=sid,consent_revision=rows["consent_revision"])
        submit(port,key,"3",dict(input="blocked",external_id="x"),409)
        assert task(port,key,first["run_id"],409)["error"]["code"]=="session_taken_over"
        http(port,key,SESSIONS+"/"+sid+"/messages",409)
        assert not http(port,key,SESSIONS)["items"] and not http(port,key,RUNS)["items"]
        f.model.release.set()
        time.sleep(.8)
        assert (f.home / "service/jobs" / first["run_id"] / "result.json").exists()
        assert len(f.model.calls)==1
        f.stop()
        f.start()
        assert manage("bindings")["items"][0]["taken"]
        manage("handback",409,session_id=sid,consent_revision=0,confirm=True)
        manage("handback",422,session_id=sid,consent_revision=hold["consent_revision"])
        manage("handback",session_id=sid,consent_revision=hold["consent_revision"],confirm=True)
        assert finished(port,key,second["run_id"])["status"]=="succeeded"
        assert len(f.model.calls)==2
        print("owner takeover, hold across restart and explicit handback PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

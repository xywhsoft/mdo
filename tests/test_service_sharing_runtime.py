"""The original and the owner-approved context must never be interchangeable."""
import argparse
import json
from pathlib import Path

from service_fixture import isolated, free_port
from test_service_access_runtime import change, provision
from test_service_listener_runtime import http
from test_service_sessions_runtime import SESSIONS
from test_service_runs_runtime import cancel, submit, task


def check(host):
    with isolated(host) as f:
        port=free_port()
        app,_,key=provision(f)
        _,_,other=provision(f,"Other")
        change(f,"configure",enabled=True,port=port)
        def manage(action, sid, expected=200, **fields):
            version=change(f,"bindings",app_id=app["id"])["consent_revision"]
            return change(f,action,expected,app_id=app["id"],session_id=sid,
                          consent_revision=version,**fields)

        local=f.session()
        path="/projects/default/sessions/"+local
        root=f.ui("POST",path+"/runs",{"prompt":"local-private-prompt"},202)
        assert f.finished(root["id"])["state"]=="succeeded"
        url=SESSIONS+"/"+local+"/messages"
        http(port,key,url,404)
        manage("share",local,422,mode="read")
        alias=manage("share",local,mode="read",confirm=True)["session_id"]
        assert alias!=local
        url=SESSIONS+"/"+alias+"/messages"
        summary=http(port,key,SESSIONS+"/"+alias)
        assert summary["mode"]=="read" and "local_session_id" not in summary
        assert change(f,"bindings",app_id=app["id"])["items"][0]["local_session_id"]==local
        assert "local-private-prompt" in json.dumps(http(port,key,url))
        http(port,other,url,404)
        submit(port,key,"write",dict(input="write",session_id=alias),403)
        manage("unshare",alias)
        http(port,key,url,404)
        manage("share",local,422,mode="continue",confirm=True)
        copy=manage("share",local,mode="continue",confirm=True,context="selected passage")["session_id"]
        assert copy!=local and len(f.model.calls)==1
        aid=submit(port,key,"continue",dict(input="question",session_id=copy,wait_ms=6000),200)["run_id"]
        data=json.dumps(f.model.calls[-1])
        assert "selected passage" in data and "question" in data and "local-private-prompt" not in data
        cancel(port,key,aid,403)
        http(port,other,SESSIONS+"/"+copy,404)
        manage("unshare",copy)
        task(port,key,aid,404)
        copy=manage("share",local,mode="control",confirm=True,context="another passage")["session_id"]
        aid=submit(port,key,"control",dict(input="act",session_id=copy,wait_ms=6000),200)["run_id"]
        assert cancel(port,key,aid)["status"]=="succeeded"
        assert len(f.model.calls)==3
        print("explicit read grant, filtered continuation, control, revocation and isolation PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

"""Optimistic history preconditions include appended replies, not just metadata."""
import argparse
from pathlib import Path
from test_service_runs_runtime import change, finished, free_port, http, isolated, provision, submit, task, until


def check(host):
    with isolated(host) as f:
        port=free_port()
        _,_,key=provision(f)
        change(f,"configure",enabled=True,port=port)
        sessions="/service/v1/sessions"
        new=http(port,key,sessions,201,method="POST",body={},idem="create")
        sid=new["session_id"]
        def revision():
            return http(port,key,sessions+"/"+sid)["history_revision"]
        before=revision()
        assert before==new["history_revision"]
        submit(port,key,"bad",dict(input="x",expected_revision=before),422)
        first=dict(input="one",session_id=sid,expected_revision=before)
        f.model.hold=True
        job=submit(port,key,"one",first)
        assert f.model.started.wait(5),task(port,key,job["run_id"])
        current=revision()
        next_job=submit(port,key,"two",dict(input="two",session_id=sid,expected_revision=current))
        f.model.release.set()
        assert finished(port,key,job["run_id"])["status"]=="succeeded"
        assert revision()!=current
        assert submit(port,key,"one",first,200)["run_id"]==job["run_id"]
        assert submit(port,key,"old",first,409)["error"]["code"]=="history_changed"
        def paused():
            value=task(port,key,next_job["run_id"])
            return value if value["status"]=="paused" else None
        view=until(paused)
        assert view["reason"]=="history_changed" and len(f.model.calls)==1,view
        print("session history stamp, replay and queued dispatch conflict PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

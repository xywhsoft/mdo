"""Recheck service execution grants after publication and at model boundaries."""
import argparse
from pathlib import Path

from test_service_collaboration_runtime import AskingModel
from test_service_runs_runtime import change, finished, free_port, isolated, provision, submit, task, until


def check(host):
    with isolated(host, handler=AskingModel) as f:
        port=free_port()
        app, kid, key=provision(f)
        read=change(f,"issue_key",app_id=app["id"],name="read",scopes=["read"])["secret"]
        change(f,"configure",enabled=True,port=port)
        def ask(tag):
            f.model.calls.clear()
            run=submit(port,key,tag,dict(input=tag,wait_ms=5000))
            assert run["status"]=="waiting_input",run
            path="/projects/default/sessions/"+run["session_id"]+"/asks"
            return run["run_id"], path

        run,path=ask("switch")
        change(f,"update_app",app_id=app["id"],name="Renamed",requests_per_minute=500)
        assert task(port,read,run)["status"]=="waiting_input"
        change(f,"configure",enabled=False,port=port)
        question=f.ui("GET",path)["items"][0]
        f.ui("PUT",path+"/"+str(question["id"]),dict(answer="A"))
        until(lambda:len(f.model.calls)==2)
        change(f,"configure",enabled=True,port=port)
        assert finished(port,read,run)["status"]=="succeeded"

        run,path=ask("revoke")
        change(f,"revoke_key",key_id=kid)
        assert finished(port,read,run)["status"]=="cancelled"
        assert len(f.model.calls)==1 and not f.ui("GET",path)["items"]
        key=change(f,"issue_key",app_id=app["id"],name="write")["secret"]
        run,path=ask("disabled")
        change(f,"update_app",app_id=app["id"],enabled=False)
        until(lambda:not f.ui("GET",path)["items"])
        change(f,"update_app",app_id=app["id"],enabled=True)
        assert finished(port,read,run)["status"]=="cancelled" and len(f.model.calls)==1
        print("active listener shutdown, non-authority edits, revocation and app disable PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

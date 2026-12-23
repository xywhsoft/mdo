"""Switching off is durable. Stop-all cannot touch a local conversation."""
import argparse
from pathlib import Path
import time

from test_service_questions_runtime import AskingModel, two_workers
from test_service_runs_runtime import change, finished, free_port, isolated, provision, submit, task, until


def check(host):
    with isolated(host, handler=AskingModel, prepare=two_workers) as f:
        port=free_port()
        app,_,key=provision(f)
        aid=app["id"]
        def toggle(on):
            change(f,"configure",enabled=on,port=port)
        def pending():
            return change(f,"pending",app_id=aid)["items"]
        toggle(True)
        first=submit(port,key,"a",dict(input="a",wait_ms=5000))
        assert first["status"]=="waiting_input"
        sid=first["session_id"]
        path="/projects/default/sessions/"+sid+"/asks"
        q=f.ui("GET",path)["items"][0]
        second=submit(port,key,"b",dict(input="b",session_id=sid))["run_id"]
        toggle(False)
        toggle(True)
        assert task(port,key,second)["status"]=="paused"
        f.ui("PUT",path+"/"+str(q["id"]),dict(answer="A"))
        assert finished(port,key,first["run_id"])["status"]=="succeeded"
        time.sleep(1)
        assert len(f.model.calls)==2
        f.stop()
        f.start()
        jobs=pending()
        assert len(jobs)==1 and jobs[0]["suspended"],jobs
        assert len(f.model.calls)==2
        change(f,"resume_job",422,app_id=aid,run_id=second)
        change(f,"resume_job",app_id=aid,run_id=second,confirm=True)
        until(lambda:task(port,key,second)["status"]=="waiting_input")
        third=submit(port,key,"c",dict(input="c",session_id=sid))["run_id"]
        fourth=submit(port,key,"d",dict(input="d",session_id=sid))["run_id"]
        change(f,"stop_job",app_id=aid,run_id=third,confirm=True)
        assert finished(port,key,third)["status"]=="cancelled"
        assert {row["run_id"] for row in pending()}=={second,fourth}
        f.model.calls.clear()
        local="/projects/default/sessions/"+f.session()
        native=f.ui("POST",local+"/runs",{"prompt":"local"},202)["id"]
        question=until(lambda:f.ui("GET",local+"/asks")["items"])[0]
        change(f,"stop_all",422)
        stopped=change(f,"stop_all",confirm=True)
        assert stopped["changed"]==2 and not stopped["failed_apps"],stopped
        for job in (second,fourth):
            assert finished(port,key,job)["status"]=="cancelled"
        assert not pending()
        f.ui("PUT",local+"/asks/"+str(question["id"]),dict(answer="A"))
        assert f.finished(native)["state"]=="succeeded"
        print("durable suspension, local review, exact release, single and service-only stops PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

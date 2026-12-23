"""Bidirectional business questions operate on the same native turn."""
import argparse
from pathlib import Path

from service_fixture import isolated, free_port, until
from test_service_access_runtime import change, provision
from test_service_listener_runtime import http
from test_service_questions_runtime import AskingModel
from test_service_runs_runtime import RUNS, submit, finished, task


def check(host):
    with isolated(host, handler=AskingModel) as f:
        port = free_port()
        app, _, key = provision(f)
        _, _, b = provision(f, "other")
        read = change(f,"issue_key",app_id=app["id"],name="reader",scopes=["read"])["secret"]
        change(f,"configure",enabled=True,port=port)
        start = submit(port,key,"first",dict(input="first",wait_ms=3000))
        sid, run = start["session_id"], start["run_id"]
        path = "/projects/default/sessions/" + sid
        def questions(run_id):
            return RUNS + "/" + run_id + "/questions"
        assert start["status"] == "waiting_input", start
        summary="/service/v1/sessions/"+sid
        assert http(port,key,summary)["active_run_id"]==run
        local = f.ui("GET", path + "/asks")["items"][0]
        remote = http(port,key,questions(run))["items"][0]
        assert remote["id"] == local["id"] and remote["options"] == ["A","B"]
        http(port,b,questions(run),404)
        f.ui("PUT", path + "/asks/" + str(remote["id"]), {"answer":"A"})
        done = finished(port,key,run)
        assert done["status"] == "succeeded" and done["output"]["text"]=="Done.", done
        assert done["usage"]["input_tokens"]==40 and done["usage"]["output_tokens"]==4
        assert done["usage"]["tool_calls"]==1
        live = f.ui("POST",path + "/runs",{"prompt":"second"},202)["id"]
        qid = until(lambda:f.ui("GET",path+"/asks")["items"])[0]["id"]
        assert not http(port,key,questions(run))["items"]
        assert "active_run_id" not in http(port,key,summary)
        f.ui("PUT",path+"/asks/"+str(qid),{"answer":"B"})
        assert f.finished(live)["state"]=="succeeded"
        latest=submit(port,key,"third",dict(input="third",session_id=sid,wait_ms=3000))
        third=latest["run_id"]
        current=http(port,key,questions(third))["items"][0]
        def answer(k, rid, qid, value, idem, expected=200):
            return http(port,k,questions(rid)+"/"+str(qid)+"/answer",expected,
                        method="POST",body={"answer":value},idem=idem)
        answer(key,third,local["id"],"B","wrong",404)
        answer(key,run,current["id"],"B","wrong-run",404)
        answer(b,third,current["id"],"B","other",404)
        answer(read,third,current["id"],"B","reader",403)
        assert answer(key,third,current["id"],"B","yes")["answered"]
        assert finished(port,key,third)["status"]=="succeeded"
        assert answer(key,third,current["id"],"B","yes")["answered"]
        answer(key,third,current["id"],"A","yes",409)
        answer(key,third,current["id"],"B","again",404)
        from test_api_runtime import session_events
        events=session_events(f.port,"/api/v1"+path)
        assert [e.get("service_app_id") for e in events if e["kind"]=="agent_start"]==[app["id"],None,app["id"]]
        history="/service/v1/sessions/"+sid+"/messages"
        http(port,b,history,404)
        page=http(port,key,history+"?limit=2")
        def plain(view):
            return [(item["role"],item["text"]) for item in view["items"]]
        assert plain(page)==[("user","second"),("assistant","Done."),("user","third"),("assistant","Done.")],page
        assert [i["source"] for i in page["items"]] == ["local","assistant","application","assistant"]
        assert page["items"][-1]["run_id"] == third and "run_id" not in page["items"][1]
        old=http(port,key,history+"?cursor="+page["before"])
        assert plain(old)==[("user","first"),("assistant","Done.")],old
        assert old["items"][0]["run_id"]==run
        assert not http(port,key,history+"?cursor="+page["after"])["items"]
        http(port,key,history+"?cursor="+"0"*64+page["after"][64:],409)
        assert "Which route?" not in str(page) and "tool_call" not in str(page)
        assert len(f.model.calls)==6
        print("External to UI to external, cumulative usage, scoped question IDs and replay PASS")


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

"""Real HTTP, durable intent IDs, exact starts, usage, late and queued cancel."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from service_fixture import isolated, free_port, until
from test_service_listener_runtime import http
from test_service_access_runtime import change, provision

RUNS = "/service/v1/runs"


def submit(port, key, idem, body, expected=202):
    return http(port, key, RUNS, expected, method="POST", body=body, idem=idem, timeout=18)


def task(port, key, run, expected=200):
    return http(port, key, RUNS + "/" + run, expected)


def finished(port, key, run):
    def read():
        current = task(port,key,run)
        return current if current["terminal"] else None
    return until(read)


def cancel(port, key, run, expected=200):
    return http(port,key,RUNS+"/"+run+"/cancel",expected,method="POST",idem="stop-"+run)


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        _, _, outsider = provision(f, "other")
        read = change(f,"issue_key",app_id=app["id"],name="read",scopes=["read"])["secret"]
        change(f,"configure",enabled=True,port=port)
        first = dict(input="original",external_id="case",client_request_id="first")
        submit(port,read,"one",first,403)
        submit(port,key,"one",dict(**first,wait_ms=30001),422)
        submit(port,key,"one",dict(**first,tools=["exec"]),422)
        f.model.hold = True
        with ThreadPoolExecutor(max_workers=12) as pool:
            replies = list(pool.map(lambda _: submit(port,key,"one",first),range(100)))
        ids = {(r["session_id"],r["run_id"]) for r in replies}
        assert len(ids) == 1
        sid, run = ids.pop()
        view = task(port, key, run)
        assert f.model.started.wait(4), (view,task(port,key,run))
        assert len(f.model.calls) == 1
        assert len(http(port,key,"/service/v1/sessions")["items"]) == 1
        task(port,outsider,run,404)
        cancel(port,outsider,run,404)
        cancel(port,read,run,403)
        submit(port,key,"one",dict(first,input="different"),409)
        submit(port,key,"busy",dict(session_id=sid,input="busy",if_busy="reject"),409)
        queued = submit(port,key,"two",dict(session_id=sid,input="never"))["run_id"]
        assert task(port,key,queued)["status"] == "queued"
        cancel(port,key,queued)
        assert finished(port,key,queued)["status"] == "cancelled"
        f.model.release.set()
        done = finished(port,read,run)
        assert done["status"] == "succeeded" and done["output"]["text"] == "Done.", done
        assert done["usage"] == {"model_calls":1,"tool_calls":0,"input_tokens":20,"output_tokens":2}, done
        assert done["client_request_id"] == "first"
        assert submit(port,key,"one",first,200)["status"] == "succeeded"
        assert submit(port,key,"one",dict(first,wait_ms=20),200)["run_id"] == run
        assert len(f.model.calls) == 1
        f.model.started.clear()
        f.model.release.clear()
        f.model.hold = True
        live = submit(port,key,"three",dict(external_id="case",input="second",wait_ms=30))
        assert live["session_id"] == sid and f.model.started.wait(5), live
        assert cancel(port,key,run)["status"] == "succeeded"
        assert task(port,key,live["run_id"])["status"] == "running"
        cancel(port,key,live["run_id"])
        f.model.release.set()
        assert finished(port,key,live["run_id"])["status"] == "cancelled"
        f.stop()
        f.start()
        assert task(port,key,run)["usage"] == done["usage"]
        assert submit(port,key,"one",dict(first,wait_ms=100),200)["output"] == done["output"]
        assert len(f.model.calls)==2
        new = submit(port,key,"new",dict(input="separate",wait_ms=5000),200)
        assert new["session_id"] != sid and new["status"] == "succeeded"
        assert len(f.model.calls)==3
        newest = http(port,key,RUNS+"?limit=1")
        assert newest["items"][0]["run_id"] == new["run_id"]
        older = http(port,key,RUNS+"?cursor="+newest["next_cursor"]+"&session_id="+sid)
        assert [e["run_id"] for e in older["items"]] == [live["run_id"],queued,run], older
        assert all("output" not in e for e in older["items"])
        by_case = http(port,key,RUNS+"?client_request_id=first&status=succeeded")
        assert [e["run_id"] for e in by_case["items"]]==[run]
        assert not http(port,outsider,RUNS)["items"]
        assert not http(port,key,RUNS+"?before="+str(done["created_at"]))["items"]
        http(port,key,RUNS+"?cursor=18446744073709551616",422)
        print("100 retries, one start, scoped wait/read/cancel, restart replay PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

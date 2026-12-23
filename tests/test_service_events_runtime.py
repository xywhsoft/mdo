"""Authorized SSE status replay, pressure and stream lifetime."""
import argparse
from http.client import HTTPConnection
import json
from pathlib import Path

from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_listener_runtime import http
from test_service_runs_runtime import RUNS, submit, task, finished


def stream(port, key, path, cursor=None):
    conn = HTTPConnection("127.0.0.1",port,timeout=6)
    headers = {"Authorization":"Bearer "+key}
    if cursor:
        headers["Last-Event-ID"] = cursor
    conn.request("GET",path,headers=headers)
    res = conn.getresponse()
    assert res.status == 200, res.status
    assert res.getheader("Content-Type") == "text/event-stream" and res.getheader("X-Request-Id")
    return res


def event(response):
    header = {}
    for raw in response:
        if raw.startswith(b":"):
            continue
        if raw == b"\n":
            if not header:
                continue
            data = json.loads(header["data"])
            assert header["event"] == "run.status" and header["id"] == data["id"]
            assert set(data) == {"status","terminal","id","run_id","observed_at"}
            return data
        key, value = raw.decode().strip().split(": ",1)
        header[key] = value
    return None


def check(host, verify=None):
    with isolated(host) as f:
        port=free_port()
        app, kid, key=provision(f)
        _, _, other=provision(f,"Other")
        spare=change(f,"issue_key",app_id=app["id"],name="subscriber")
        change(f,"configure",enabled=True,port=port)
        f.model.hold=True
        run=submit(port,key,"one",dict(input="secret input"))["run_id"]
        assert f.model.started.wait(4)
        path=RUNS+"/"+run+"/events"
        http(port,other,path,404)
        expired=http(port,key,path,410,headers={"Last-Event-ID":"wrong"})
        assert expired["error"]["code"] == "cursor_expired"
        with stream(port,key,path) as a, stream(port,spare["secret"],path) as b:
            first=event(a)
            assert first == event(b) and first["status"] == "running", first
            assert http(port,key,path,429)["error"]["code"] == "subscription_limit"
            assert task(port,key,run)["status"] == "running"
            change(f,"revoke_key",key_id=spare["keys"][-1]["id"])
            assert event(b) is None
            f.model.release.set()
            last=event(a)
            assert last["terminal"] and last["status"] == "succeeded"
            assert event(a) is None
        assert finished(port,key,run)["output"]["text"] == "Done."
        f.stop()
        f.start()
        with stream(port,key,path,first["id"]) as c:
            assert event(c) == last and event(c) is None
        with stream(port,key,path,last["id"]) as d:
            assert event(d) is None
        if verify:
            verify(first)
            verify(last)
        assert len(f.model.calls)==1
        print("SSE cursors, restart, revocation, slow clients and replay PASS")


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

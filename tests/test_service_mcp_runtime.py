"""Drive the real stdio adapter process against a disposable mdo service."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
from service_fixture import ROOT, free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import finished, submit


def check(host):
    with isolated(host) as f:
        port=free_port()
        app, _, key=provision(f)
        change(f,"configure",enabled=True,port=port)
        body={"input":"one","external_id":"case","wait_ms":5000}
        original=submit(port,key,"first",body,200)
        run=original["run_id"]
        def invoke(secret,requests):
            env=dict(os.environ,MDO_SERVICE_KEY=secret,MDO_SERVICE_URL=f"http://127.0.0.1:{port}/service/v1")
            wire=[{"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25"}},
                  {"jsonrpc":"2.0","method":"notifications/initialized"},
                  {"jsonrpc":"2.0","id":1,"method":"tools/list"}]
            for i,(name,args) in enumerate(requests,2):
                wire.append(dict(jsonrpc="2.0",id=i,method="tools/call",params={"name":"mdo_"+name,"arguments":args}))
            result=subprocess.run([sys.executable,str(ROOT/"sdk/python/mdo_mcp.py")],
                input=b"".join(json.dumps(m).encode()+b"\n" for m in wire),env=env,
                capture_output=True,timeout=30)
            assert result.returncode==0 and secret.encode() not in result.stdout+result.stderr
            replies=[json.loads(s) for s in result.stdout.splitlines()]
            assert [r["id"] for r in replies]==list(range(len(requests)+2))
            assert replies[0]["result"]["protocolVersion"]=="2025-11-25"
            return {t["name"] for t in replies[1]["result"]["tools"]},replies[2:]
        tools,result=invoke(key,[
            ("submit",dict(text="one",key="first",external_id="case")),
            ("submit",dict(text="two",key="second",session_id=original["session_id"],agent_id="mdo.default")),
            ("run",dict(run_id=run)),
            ("submit",dict(text="different",key="first",external_id="case")),
            ("submit",dict(text="third",key="third",tools=["exec"])),
            ("_request",dict(path="/connector/service")),
            ("agents",{})])
        assert "mdo_artifact" not in tools and "mdo_submit" in tools and "mdo_agents" in tools
        def data(i):
            return result[i]["result"]["structuredContent"]
        assert data(6)["items"] == [{"id": "mdo.default"}]
        assert data(0)["run_id"]==run and data(2)["status"]=="succeeded"
        assert finished(port,key,data(1)["run_id"])["status"]=="succeeded"
        assert data(3)["code"]=="idempotency_conflict" and result[3]["result"]["isError"]
        assert result[4]["error"]["code"]==result[5]["error"]["code"]==-32602
        reader=change(f,"issue_key",app_id=app["id"],name="reader",scopes=["read"])["secret"]
        tools,reply=invoke(reader,[("submit",dict(text="bad",key="read")),("run",dict(run_id=run))])
        assert "mdo_submit" not in tools and "error" in reply[0]
        assert reply[1]["result"]["structuredContent"]["output"]["text"]=="Done."
        assert len(f.model.calls)==2
        print("MCP subprocess, key-scoped discovery, HTTP replay, continuation and denied calls PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

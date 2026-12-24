"""The operator CLI must use private control and never a service bearer."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from service_fixture import ROOT, isolated, free_port
from test_service_listener_runtime import http, closed
from test_service_agents_runtime import roles


def check(host):
    with isolated(host, prepare=roles) as f:
        port=free_port()
        def cli(*args):
            return json.loads(subprocess.check_output([sys.executable,str(ROOT/"tools/service/admin.py"),
                "--ui-port",str(f.port),*args],timeout=20))
        assert not cli("status")["enabled"]
        app=cli("create","fixture","--model","queue-fixture")["id"]
        key=cli("issue",app,"test")
        assert cli("enable","--port",str(port))["listening"]
        assert http(port,key["secret"])["app_id"]==app
        ci=cli("create","CI","--model","queue-fixture","--agent","agent.reviewer",
               "--allow-agent","agent.fixer","--scopes","read","submit","execute")
        repair=cli("issue",ci["id"],"repair","--scopes","read","submit","execute")
        identity=http(port,repair["secret"])
        assert identity["agent_id"]=="agent.reviewer" and "execute" in identity["scopes"]
        assert [a["id"] for a in http(port,repair["secret"],"/service/v1/agents")["items"]]==ci["agent_ids"]
        next_key=cli("rotate",key["key_id"])
        http(port,key["secret"],expected=401)
        http(port,next_key["secret"])
        cli("revoke",next_key["key_id"])
        http(port,next_key["secret"],expected=401)
        assert "secret" not in json.dumps(cli("status"))
        assert not cli("pending",app)["items"] and cli("audit",app)["items"]
        assert not cli("disable")["listening"] and closed(port)
        print("loopback CLI management, status, issue, rotate, revoke and shutdown PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

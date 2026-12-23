"""A copy at a different Home path must not listen or trust old keys."""
import argparse
from pathlib import Path
import shutil

from service_fixture import isolated, free_port
from test_service_access_runtime import change, provision, ADMIN
from test_service_listener_runtime import http, closed
from test_service_runs_runtime import submit, task


def check(host):
    with isolated(host) as f:
        port = free_port()
        _, _, key = provision(f)
        change(f,"configure",enabled=True,port=port)
        response=submit(port,key,"original",dict(input="private",wait_ms=5000),200)
        f.stop()
        original=f.home
        f.home=original.with_name("restored")
        shutil.copytree(original,f.home)
        f.start()
        view=f.ui("GET",ADMIN)
        assert view["moved"] and not view["enabled"] and not view["listening"] and closed(port)
        assert not view["applications"] and not view["keys"]
        change(f,"configure",409,enabled=True,port=port)
        change(f,"reset_after_move",409)
        view=change(f,"reset_after_move",confirm=True)
        assert not view["moved"] and not view["listening"] and not view["applications"]
        change(f,"reset_after_move",422,confirm=True)
        _, _, fresh=provision(f)
        change(f,"configure",enabled=True,port=port)
        http(port,key,expected=401)
        task(port,fresh,response["run_id"],404)
        assert any(item["id"]==response["session_id"] for item in f.ui("GET","/sessions")["items"])
        f.stop()
        f.start()
        http(port,key,expected=401)
        http(port,fresh)
        print("moved Home disabled, reset local only, grants revoked and session preserved PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

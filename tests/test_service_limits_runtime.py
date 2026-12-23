"""Application traffic shares a bucket, survives rotation and refills over time."""
import argparse
from http.client import HTTPConnection
from pathlib import Path
import time

from service_fixture import isolated, free_port
from test_service_access_runtime import change, provision
from test_service_listener_runtime import http


def check(host):
    with isolated(host) as f:
        port=free_port()
        app, kid, key=provision(f)
        _, _, other=provision(f,"unrelated")
        for rate in (0,6001,"1"):
            change(f,"update_app",422,app_id=app["id"],requests_per_minute=rate)
        change(f,"update_app",app_id=app["id"],requests_per_minute=1)
        change(f,"configure",enabled=True,port=port)
        assert http(port,key)["requests_per_minute"]==1
        rotated=change(f,"rotate_key",key_id=kid)["secret"]
        conn=HTTPConnection("127.0.0.1",port,timeout=4)
        try:
            conn.request("GET","/service/v1/me",headers={"Authorization":"Bearer "+rotated})
            res=conn.getresponse()
            assert res.status==429 and res.getheader("Retry-After")=="60"
            assert b"rate_limited" in res.read()
        finally:
            conn.close()
        http(port,key,expected=401)
        change(f,"update_app",app_id=app["id"],requests_per_minute=60)
        http(port,rotated,expected=429)
        assert http(port,other)["requests_per_minute"]==600
        time.sleep(1.1)
        http(port,rotated)
        print("per-application bucket, Retry-After, key rotation and refill PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

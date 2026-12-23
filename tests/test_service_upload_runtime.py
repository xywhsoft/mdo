"""Exercise actual binary upload, scoped image claims and the provider payload."""
import argparse
from base64 import b64decode, b64encode
from http.client import HTTPConnection
import json
from pathlib import Path

from service_fixture import isolated, free_port
from test_api_runtime import request
from test_service_access_runtime import change, provision
from test_service_listener_runtime import http
from test_service_sessions_runtime import SESSIONS
from test_service_runs_runtime import submit

PNG = b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAwUBAScY42YAAAAASUVORK5CYII=")


def vision(f):
    status, headers, raw = request(f.port,"GET","/api/v1/models/config")
    assert status==200
    config=json.loads(raw)["data"]
    model=next(item for item in config["items"] if item["id"]=="queue-fixture")
    model["attachments"]=["image"]
    model["capabilities"].append("media-input")
    status, _, raw=request(f.port,"PUT","/api/v1/settings/models",
        body=json.dumps(dict(schema_version=1,patch=config)).encode(),
        headers={"Content-Type":"application/json","If-Match":headers["etag"]})
    assert status==200, raw


def check(host, verify=None):
    with isolated(host) as f:
        port=free_port()
        app, _, key=provision(f, scopes=["read","submit","files"])
        _, _, foreign=provision(f,"Other",["files"])
        limited=change(f,"issue_key",app_id=app["id"],name="limited",scopes=["read","submit"])["secret"]
        change(f,"configure",enabled=True,port=port)
        def session(item):
            return http(port,key,SESSIONS,201,method="POST",body=dict(external_id=item),idem=item)["session_id"]
        sid=session("one")
        other=session("two")
        def upload(expected=201, credential=key, raw=PNG, mime="image/png", idem="upload"):
            client=HTTPConnection("127.0.0.1",port,timeout=5)
            try:
                client.request("POST","/service/v1/attachments?session_id="+sid,body=raw,
                    headers={"Content-Type":mime,"Authorization":"Bearer "+credential,"Idempotency-Key":idem})
                r=client.getresponse()
                data=json.loads(r.read())
                assert r.status==expected,(r.status,data)
                if verify and expected<300:
                    verify(data)
                return data
            finally:
                client.close()
        upload(403,limited)
        upload(404,foreign)
        upload(415,raw=b"invalid",idem="bad")
        upload(415,mime="text/plain")
        image=upload()
        aid=image["attachment_id"]
        assert image["bytes"]==len(PNG) and "url" not in image
        assert upload(200)["attachment_id"]==aid
        upload(409,raw=PNG+b"x")
        body=dict(input="image",session_id=sid,attachments=[aid],wait_ms=8000)
        submit(port,limited,"scope",body,403)
        submit(port,key,"wrong",dict(body,session_id=other),404)
        submit(port,key,"unknown",dict(body,attachments=["a"*32]),404)
        submit(port,key,"unsupported",body,422)
        assert not f.model.calls
        vision(f)
        result=submit(port,key,"send",body,200)
        assert result["status"]=="succeeded", result
        assert b64encode(PNG).decode() in json.dumps(f.model.calls[-1])
        assert submit(port,key,"send",body,200)["run_id"]==result["run_id"]
        assert len(f.model.calls)==1
        print("scoped binary upload, image model dispatch and replay PASS")


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

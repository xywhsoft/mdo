"""Exercise the SDK against all 17 live resource operations and webhook verification."""
import argparse
import hashlib
import hmac
import json
from pathlib import Path
import sys
from service_fixture import ROOT, isolated, free_port, until
from test_service_access_runtime import change, provision
from test_service_questions_runtime import AskingModel
from test_service_artifacts_runtime import LongReply
from test_service_upload_runtime import PNG, vision

sys.path.insert(0,str(ROOT/"sdk/python"))
from mdo_service import Client, ServiceError, verify_webhook


def check(host):
    def client(f):
        port=free_port()
        app, _, key=provision(f,scopes=["read","submit","answer","cancel","files"])
        change(f,"configure",enabled=True,port=port)
        return Client(key,f"http://127.0.0.1:{port}/service/v1",timeout=8),app
    with isolated(host,handler=AskingModel) as f:
        c,app=client(f)
        assert c.identity()["app_id"]==app["id"]
        assert c.projects()["items"] and c.agents()["items"] and c.models()["items"]
        session=c.create_session(key="session",external_id="Q 服务")
        sid=session["session_id"]
        assert c.sessions(external_id="Q 服务")["items"][0]["session_id"]==sid
        assert c.session(sid)["history_revision"]==session["history_revision"]
        result=c.submit("one",session_id=sid,key="first",wait_ms=5000)
        run=result["run_id"]
        assert c.runs(session_id=sid)["items"][0]["run_id"]==run
        question=c.questions(run)["items"][0]
        assert c.answer(run,question["id"],"A",key="reply")["answered"]
        assert list(c.events(run))[-1]["terminal"]
        assert c.text(c.run(run))=="Done."
        assert c.messages(sid)["items"]
        retry=c.submit("one",session_id=sid,key="first")
        assert retry["run_id"]==run and len(f.model.calls)==2
        try:
            c.submit("two",session_id=sid,key="first")
            raise AssertionError("different input accepted")
        except ServiceError as e:
            assert e.code=="idempotency_conflict" and e.status==409 and e.request_id
        other=c.submit("two",session_id=sid,key="second",wait_ms=5000)["run_id"]
        c.cancel(other,key="cancel")
        until(lambda:c.run(other)["status"]=="cancelled")
    with isolated(host,handler=LongReply) as f:
        c,_=client(f)
        vision(f)
        sid=c.create_session(key="new")["session_id"]
        image=c.upload(sid,PNG,"image/png",key="media")
        result=c.submit("image",session_id=sid,attachments=[image["attachment_id"]],key="test",wait_ms=6000)
        assert c.text(result)==LongReply.text
    body=json.dumps({"type":"run.terminal","run_id":run}).encode()
    secret="ef"*32
    signature=hmac.new(secret.encode(),f"1000.{run}.".encode()+body,hashlib.sha256).hexdigest()
    headers={"Mdo-Timestamp":"1000","Mdo-Event-Id":run,"Mdo-Signature":"v1="+signature}
    assert verify_webhook(secret,headers,body,now=1000)["run_id"]==run
    for data,now in [(body,1320),(body+b" ",1000)]:
        try:
            verify_webhook(secret,headers,data,now=now)
            raise AssertionError("invalid webhook accepted")
        except ValueError:
            pass
    print("Python client full resource coverage, stable retries and webhook verification PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

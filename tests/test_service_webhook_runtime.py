"""Sign exact bytes, use durable IDs, never retry the business submission."""
import argparse
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import threading
import time
from test_service_runs_runtime import change, free_port, isolated, provision, submit, until


class Receiver(BaseHTTPRequestHandler):
    def log_message(self,*_):
        pass

    def do_POST(self):
        raw=self.rfile.read(int(self.headers["Content-Length"]))
        self.server.calls.append((time.time(),self.path,dict(self.headers),raw))
        code=self.server.replies.pop(0) if self.server.replies else 204
        self.send_response(code)
        if code==307:
            self.send_header("Location",f"http://127.0.0.1:{self.server.server_port}/wrong")
        self.send_header("Content-Length","0")
        self.end_headers()


def exercise(host,server):
    with isolated(host) as f:
        port=free_port()
        app,_,key=provision(f)
        other,_,_=provision(f,"other")
        ident=app["id"]
        url=f"http://127.0.0.1:{server.server_port}/receive"
        def configure():
            return change(f,"webhook",app_id=ident,url=url,allow_loopback=True,confirm=True)["secret"]
        secret=configure()
        change(f,"configure",enabled=True,port=port)
        def send(label):
            return submit(port,key,label,dict(input="private-body",external_id=label,wait_ms=6000),200)["run_id"]
        def rows(app_id=ident):
            return change(f,"deliveries",app_id=app_id)["items"]
        def observed(run,state):
            return next((r for r in rows() if r["run_id"]==run and r["state"]==state
                         and (state!="retrying" or r["attempts"])),None)
        def received(run,state):
            try:
                return until(lambda:observed(run,state),18)
            except AssertionError:
                raise AssertionError((len(server.calls),[(r["state"],r["attempts"],r.get("http_status")) for r in rows()]))
        def verify(index,run,signing_key):
            at,path,h,raw=server.calls[index]
            assert path=="/receive" and "Authorization" not in h
            assert json.loads(raw)==dict(type="run.terminal",app_id=ident,run_id=run,status="succeeded")
            assert h["Mdo-Event-Id"]==run and abs(int(h["Mdo-Timestamp"])-at)<12
            data=(h["Mdo-Timestamp"]+"."+run+".").encode()+raw
            assert hmac.compare_digest(h["Mdo-Signature"],"v1="+hmac.new(signing_key.encode(),data,hashlib.sha256).hexdigest())
        server.replies=[503,204,307,204]
        run=send("one")
        assert received(run,"delivered")["attempts"]==2
        assert server.calls[1][0]-server.calls[0][0]>=.95
        verify(0,run,secret)
        verify(1,run,secret)
        assert not rows(other["id"])
        second=send("two")
        assert received(second,"failed")["http_status"]==307
        assert len(server.calls)==3
        f.stop()
        f.start()
        assert received(second,"failed")["attempts"]==1
        change(f,"redeliver",app_id=ident,run_id=second,confirm=True)
        received(second,"delivered")
        verify(3,second,secret)
        assert send("two")==second
        assert len(f.model.calls)==2
        new=configure()
        change(f,"redeliver",409,app_id=ident,run_id=second,confirm=True)
        server.replies=[503,204]
        third=send("three")
        received(third,"retrying")
        f.stop()
        f.start()
        received(third,"delivered")
        verify(4,third,new)
        verify(5,third,new)
        assert len(server.calls)==6 and len(f.model.calls)==3
        raw=(f.home/"service/private/deliveries.json").read_text()
        assert all(v not in raw for v in (secret,new,key,"private-body","Done."))
        print("HMAC, stable events, retry, redirect rejection, manual redelivery, rotation, restart PASS")


def backpressure(host, server):
    def small_outbox(f):
        path=f.base/"src/service/webhook_queue.inc.c"
        source=path.read_text(encoding="utf-8")
        path.write_text(source.replace("#define MDO_HOOK_LIMIT 1024u", "#define MDO_HOOK_LIMIT 1u"), encoding="utf-8")

    with isolated(host, prepare=small_outbox) as f:
        port=free_port()
        app, _, key=provision(f)
        ident=app["id"]
        change(f,"update_app",app_id=ident,max_pending=1)
        change(f,"webhook",app_id=ident,url=f"http://127.0.0.1:{server.server_port}/receive",
               allow_loopback=True,confirm=True)
        change(f,"configure",enabled=True,port=port)
        def state():
            rows=change(f,"deliveries",app_id=ident)["items"]
            return rows[0]["state"] if rows else None
        def send(name,expected=200):
            return submit(port,key,name,dict(input=name,external_id=name,wait_ms=5000),expected)
        server.replies=[307,204,204,204]
        first=send("first")
        until(lambda: state()=="failed")
        assert send("backlog",503)["error"]["code"]=="outbox_unavailable"
        assert len(f.model.calls)==1
        change(f,"redeliver",app_id=ident,run_id=first["run_id"],confirm=True)
        until(lambda: state()=="delivered")
        assert send("independent")["status"]=="succeeded"
        until(lambda: state()=="delivered")
        assert send("backlog")["status"]=="succeeded"
        until(lambda: state()=="delivered")
        assert len(f.model.calls)==3
        print("Outbox saturation preserves pending capacity and same-key retry PASS")


def check(host):
    with ThreadingHTTPServer(("127.0.0.1",0),Receiver) as server:
        server.calls=[]
        worker=threading.Thread(target=server.serve_forever,daemon=True)
        worker.start()
        try:
            exercise(host,server)
            backpressure(host,server)
        finally:
            server.shutdown()
            worker.join(2)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

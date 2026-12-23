"""Public previews and exact UTF-8 pages are isolated from host paths."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler
import json
from pathlib import Path

from service_fixture import isolated, free_port
from test_service_listener_runtime import http
from test_service_access_runtime import change, provision
from test_service_runs_runtime import submit, task


class LongReply(BaseHTTPRequestHandler):
    text = "正文🌲" + "".join(str(i)+" → "+hashlib.sha256(str(i).encode()).hexdigest()+"\n" for i in range(1400))

    def log_message(self,*_):
        pass

    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        type(self).calls.append(body)
        raw=json.dumps({"id":"large","model":body["model"],
            "choices":[{"index":0,"message":{"role":"assistant","content":self.text},"finish_reason":"stop"}],
            "usage":{"prompt_tokens":20,"completion_tokens":25000}}).encode()
        self.send_response(200)
        self.send_header("Content-Type","application/json")
        self.send_header("Content-Length",str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def check(host):
    with isolated(host,handler=LongReply) as f:
        port=free_port()
        app, kid, key=provision(f,scopes=["read","submit","files"])
        _, _, b=provision(f,"other",["read","files"])
        read=change(f,"issue_key",app_id=app["id"],name="reader",scopes=["read"])["secret"]
        change(f,"configure",enabled=True,port=port)
        done=submit(port,key,"large",dict(input="report",wait_ms=8000),200)
        assert done["status"]=="succeeded",done["status"]
        output=done["output"]
        assert output["truncated"] and LongReply.text.startswith(output["text"])
        assert len(output["text"].encode())<=16384 and output["bytes"]==len(LongReply.text.encode())
        href=output["href"]
        http(port,b,href,404)
        http(port,read,href,403)
        http(port,key,href+"?offset=1",422)
        http(port,key,href+"?path=other",422)
        first=http(port,key,href)
        offset=first["next_offset"]
        assert len(first["text"].encode())==offset
        change(f,"revoke_key",key_id=kid)
        http(port,key,href+"?offset="+str(offset),401)
        new=change(f,"issue_key",app_id=app["id"],name="archive",scopes=["read","files"])["secret"]
        f.stop()
        f.start()
        second=http(port,new,href+"?offset="+str(offset))
        assert first["text"]+second["text"]==LongReply.text
        assert "next_offset" not in second
        assert task(port,new,done["run_id"])["output"]==output
        assert len(f.model.calls)==1
        print("Bounded preview, exact artifact, revocation and restart PASS",output["bytes"])


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

"""Service transport using a disposable CA-trusted loopback certificate."""
import argparse
import http.client as http_client
import json
from pathlib import Path
import shutil
import ssl
import subprocess

from service_fixture import isolated, free_port
from test_service_access_runtime import change, provision, ADMIN
from test_service_listener_runtime import http


def certificate(folder, algorithm):
    cert, key = folder/"fullchain.pem", folder/"server-key.pem"
    tool=shutil.which("openssl") or "C:/Program Files/Git/usr/bin/openssl.exe"
    subprocess.run([tool,"req","-new","-x509","-newkey",algorithm,"-nodes",
                    *(["-pkeyopt","ec_paramgen_curve:P-256"] if algorithm=="EC" else []),
                    "-days","1","-subj","/CN=localhost","-addext","subjectAltName=IP:127.0.0.1",
                    "-keyout",str(key),"-out",str(cert)],check=True,capture_output=True,timeout=15)
    return ssl.create_default_context(cafile=str(cert))


def check(host):
    with isolated(host) as f:
        app, _, key = provision(f)
        old, port = free_port(), free_port()
        change(f,"configure",enabled=True,port=old)
        opts=dict(address="127.0.0.1",port=port,https=True,enabled=True,cidr="127.0.0.1/32")
        for fields in [dict(address="0.0.0.0"),dict(address="192.168.1.2",https=False),
                       dict(address="192.168.1.2",cidr=""),dict(cidr="127.0.0.1/24"),
                       dict(cidr="127.0.0.1/33"),dict(cidr="0.0.0.0/0"),dict(address="::")]:
            change(f,"configure",422,**dict(opts,**fields))
        change(f,"configure",409,**opts)
        assert http(old,key)["app_id"]==app["id"]
        private=f.home/"service/private"

        def secure(context, body=None, forged=False):
            conn=http_client.HTTPSConnection("127.0.0.1",port,timeout=6,context=context)
            headers={"Authorization":"Bearer "+key}
            if forged:
                headers["X-Forwarded-For"]="127.0.0.2"
            try:
                if body:
                    headers.update({"Content-Type":"application/json","Idempotency-Key":"secure"})
                    conn.request("POST","/service/v1/runs",body=json.dumps(body).encode(),headers=headers)
                else:
                    conn.request("GET","/service/v1/me",headers=headers)
                res=conn.getresponse()
                assert res.status==200, res.status
                return json.loads(res.read())
            finally:
                conn.close()

        ctx=certificate(private,"EC")
        state=change(f,"configure",**opts)
        assert state["https"] and state["listening"]
        assert secure(ctx)["app_id"]==app["id"]
        reply=secure(ctx,dict(input="secure",wait_ms=4000))
        assert reply["output"]["text"]=="Done."
        f.stop()
        f.start()
        assert f.ui("GET",ADMIN)["listening"] and secure(ctx)["app_id"]==app["id"]
        change(f,"configure",**dict(opts,enabled=False))
        ctx=certificate(private,"rsa:2048")
        port=opts["port"]=free_port()
        change(f,"configure",**opts)
        assert secure(ctx)["app_id"]==app["id"]
        port=opts["port"]=free_port()
        change(f,"configure",**dict(opts,cidr="127.0.0.2/32"))
        try:
            secure(ctx,forged=True)
        except (ConnectionError,ssl.SSLError,http_client.RemoteDisconnected):
            pass
        else:
            raise AssertionError("CIDR must ignore forwarded addresses")
        assert change(f,"configure",**dict(opts,enabled=False))["listening"] is False
        print("TLS P256/RSA verified, CIDR enforced, rollback, secure submission and restart PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

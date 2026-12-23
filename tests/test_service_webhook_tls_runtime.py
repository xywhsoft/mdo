"""Verify an outbound signed HTTPS callback and reject a different host name.

Only the temporary site resolves the test domains to the loopback receiver
and trusts the test CA. No external DNS or operating system trust changes.
"""
import argparse
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import ssl
import subprocess
import tempfile
import threading

from test_service_webhook_runtime import Receiver, change, free_port, isolated, provision, submit, until


def certificates(folder):
    tool = shutil.which("openssl") or "C:/Program Files/Git/usr/bin/openssl.exe"

    def generate(*args):
        subprocess.run([tool, *args], check=True, cwd=folder, capture_output=True, timeout=15)

    generate("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
             "-nodes", "-days", "1", "-subj", "/CN=Test CA", "-keyout", "ca.key",
             "-addext", "basicConstraints=critical,CA:TRUE", "-out", "ca.pem")
    generate("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
             "-nodes", "-subj", "/CN=receive.example.test", "-keyout", "site.key", "-out", "site.csr")
    (folder / "extensions").write_text("subjectAltName=DNS:receive.example.test\n"
                                      "basicConstraints=critical,CA:FALSE\nextendedKeyUsage=serverAuth\n")
    generate("x509", "-req", "-in", "site.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
             "-days", "1", "-extfile", "extensions", "-out", "site.pem")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(folder / "site.pem", folder / "site.key")
    return ctx, (folder / "ca.pem").read_text()


def exercise(host, server, pem):
    def prepare(f):
        path = f.base / "src/service/webhook_transport.inc.c"
        source = path.read_text(encoding="utf-8")
        anchor = "    if (!MdoHookParse(Url,&Target) || !MdoRemoteNetInit(&Net,Engine,NULL)) return 0;"
        assert source.count(anchor) == 1
        source = source.replace(anchor, f'''    const char* Root={json.dumps(pem)};
    xx509store* Trust=xrtX509StoreCreate();
    bool Ready=Trust && xrtX509StoreAddPem(Trust,Root,strlen(Root),NULL) &&
        MdoHookParse(Url,&Target) && MdoRemoteNetInit(&Net,Engine,Trust);
    xrtX509StoreFree(Trust);
    if (!Ready) return 0;''')
        source = source.replace("xrtNetResolveAsync(Net->Resolver,T->Host,",
                                'xrtNetResolveAsync(Net->Resolver,"127.0.0.1",')
        source = source.replace("!MdoHookPublic(A)", "!xrtNetAddrIsLoopback(A)")
        path.write_text(source, encoding="utf-8")

    with isolated(host, prepare=prepare) as f:
        port = free_port()
        app, _, key = provision(f)
        change(f, "configure", enabled=True, port=port)
        for name, expected in [("receive", "delivered"), ("other", "retrying")]:
            url = f"https://{name}.example.test:{server.server_port}/receive"
            change(f, "webhook", app_id=app["id"], url=url, confirm=True)
            run = submit(port, key, name, dict(input=name, wait_ms=5000), 200)["run_id"]

            def observed():
                items = change(f, "deliveries", app_id=app["id"])["items"]
                return next((item for item in items if item["run_id"] == run and item["attempts"]), None)

            row = until(observed)
            assert row["state"] == expected, row
            assert len(server.calls) == 1
            assert server.calls[0][2]["Host"] == f"receive.example.test:{server.server_port}"
            assert "Mdo-Signature" in server.calls[0][2]
        print("PASS trusted TLS webhook, pinned peer, hostname mismatch blocked before HTTP")


def check(host):
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Receiver) as server:
        context, pem = certificates(Path(tmp))
        server.socket = context.wrap_socket(server.socket, server_side=True)
        server.calls, server.replies = [], []
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            exercise(host, server, pem)
        finally:
            server.shutdown()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

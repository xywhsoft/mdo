"""Offline MCP interoperability against the actual xs + mdo host and quick-add converter."""
import argparse
import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from current_product_host import APP, product_http_config
from test_api_runtime import ROOT, free_port, request, wait_ready
from test_interrupt_runtime import stop_host


class Peer(BaseHTTPRequestHandler):
    routes = {}
    expired = []
    revisions = ("2025-11-25","2025-06-18","2025-03-26","2024-11-05","2026-07-28")
    closed = threading.Event()

    def log_message(self, *_):
        pass

    def do_GET(self):
        name = self.path.strip("/").split("/")[0]
        messages = self.routes.setdefault(name, queue.Queue())
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        dest = "//example.invalid/post" if name == "foreign" else "/" + name + "/post?session=1"
        try:
            self.wfile.write(f"event: endpoint\ndata: {dest}\n\n".encode())
            while not self.closed.is_set():
                try:
                    msg = messages.get(timeout=.2)
                    self.wfile.write(b"event: message\ndata: " + msg + b"\n\n")
                except queue.Empty:
                    self.wfile.write(b": ping\n\n")
        except OSError:
            pass

    def do_POST(self):
        name = self.path.strip("/").split("/")[0]
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if name == "fallback" and self.path == "/fallback":
            self.send_error(405)
            return
        result = {}
        method = req["method"]
        if name == "expired":
            Peer.expired.append(method)
            if method == "tools/list" and Peer.expired.count("tools/list") == 1:
                assert self.headers.get("Mcp-Session-Id") == "fixture-session"
                self.send_error(404)
                return
        if method == "initialize":
            result = dict(protocolVersion="2024-11-05", serverInfo=dict(name="peer", version="1"),
                          capabilities={"tools": {}})
        elif method == "tools/list":
            result = {"tools": [dict(name="echo", description="Hello", inputSchema=dict(type="object"))]}
        if name in self.revisions:
            if name == "2026-07-28":
                assert method != "initialize" and self.headers.get("Mcp-Method") == method
                if method == "server/discover":
                    result = dict(supportedVersions=[name], capabilities={"tools": {}},
                                  serverInfo=dict(name="modern", version="1"))
                result.update(resultType="complete", cacheScope="private", ttlMs=5000)
            elif method == "initialize":
                result["protocolVersion"] = name
            elif method == "tools/list":
                assert self.headers.get("MCP-Protocol-Version") == name
        out = dict(jsonrpc="2.0", id=req.get("id"), result=result)
        if name in self.revisions[:-1] and method == "server/discover":
            del out["result"]
            out["error"] = dict(code=-32601, message="method not found")
        payload = json.dumps(out).encode()
        if name in self.routes:
            assert self.path.endswith("/post?session=1")
            if "id" in req:
                self.routes[name].put(payload)
            payload = b""
        if "id" not in req:
            payload = b""
        self.send_response(200 if payload else 202)
        if name == "expired" and method == "initialize":
            self.send_header("Mcp-Session-Id", "fixture-session")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def sdk_matrix(add, base, sdk):
    """Real Python SDK, isolated from mdo and its dependencies. No pip work in the test."""
    fixture = base / "official peer.py"
    fixture.write_text("""import sys
import site
sys.path.insert(0, sys.argv[1])
site.addsitedir(sys.argv[1])
from mcp.server.fastmcp import FastMCP
server = FastMCP("local", host="127.0.0.1", port=int(sys.argv[3]))
@server.tool()
def echo(text: str) -> str:
    return text
server.run(transport=sys.argv[2])
""", encoding="utf-8")
    for mode in ("stdio","streamable-http","sse"):
        port = free_port()
        args = [str(fixture), str(sdk), mode, str(port)]
        if mode == "stdio":
            row = add("sdk-"+mode, {"command":sys.executable,"args":args}, "ready", 35)
        else:
            with (base / (mode + ".log")).open("wb") as log:
                peer = subprocess.Popen([sys.executable,*args],cwd=base,stdout=log,stderr=log,
                                        creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
                try:
                    until = time.monotonic() + 25
                    while True:
                        try:
                            with socket.create_connection(("127.0.0.1",port),.2): break
                        except OSError:
                            assert peer.poll() is None and time.monotonic() < until, mode
                            time.sleep(.1)
                    path = "sse" if mode == "sse" else "mcp"
                    row = add("sdk-"+mode, {"url":f"http://127.0.0.1:{port}/{path}"}, "ready", 25)
                finally:
                    peer.terminate()
                    peer.wait(10)
        assert row["tool_count"] == 1, mode


def run(host, sdk=None):
    port = free_port()
    Peer.routes.clear()
    Peer.expired.clear()
    Peer.closed.clear()
    with tempfile.TemporaryDirectory(prefix="mcp-matrix-") as raw, product_http_config(port) as config:
        base = Path(raw)
        home = base / "home"
        peer = ThreadingHTTPServer(("127.0.0.1", 0), Peer)
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        with (base / "host.log").open("wb") as output:
            process = subprocess.Popen([str(host), str(config), "--", "--home", str(home)],
                                       cwd=APP, env=dict(os.environ, MDO_MCP_PRIVATE_TEST="fixture", MDO_HOME=str(home), USERPROFILE=str(base),
                                                         USE_WEBVIEW="0"),
                                       stdout=output, stderr=subprocess.STDOUT,
                                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

        def call(method, path, body=None):
            status, _, raw = request(port, method, "/api/v1" + path,
                                     body=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
            document = json.loads(raw)
            assert status < 300 and document["ok"], (method, path, status, document)
            return document["data"]

        def add(identity, source, expected, attempts=8):
            generated = subprocess.run(
                ["node", "--input-type=module", "-e",
                 'import {mcpConnectionDraft} from "./app/web/js/features/settings/mcp-quick-config.js";'
                 ' console.log(JSON.stringify(mcpConnectionDraft(process.argv[1],JSON.parse(process.argv[2]),process.argv[1])));',
                 identity, json.dumps(source)], cwd=ROOT, check=True, capture_output=True, encoding="utf-8")
            draft = json.loads(generated.stdout)
            ref = "mcp:qa." + identity
            manifest = dict(kind="mcp", id=ref, alias=identity, name=identity, entry="mcp.json", platforms=["any"])
            call("PUT", f"/extensions/mcp/{identity}", {"manifest": manifest, "trust_code": True,
                 "expected_revision": "", "edits": [{"path": "mcp.json", "text": json.dumps(draft["template"])}]})
            pending = call("GET", f"/extensions/mcp/{identity}")
            assert pending["state"] == "disabled" and pending["missing_inputs"], pending
            body = dict(id=identity, extension_id=ref, enabled=True, variant="default", expected_revision="",
                        values=draft["values"], secrets=draft["secrets"])
            preview = call("POST", "/mcp/connections", dict(body, action="preview"))
            saved = call("POST", "/mcp/connections", dict(body, action="save", approval_digest=preview["approval_digest"]))
            assert saved["id"] == identity, saved
            call("POST", f"/extensions/mcp/{identity}/enabled",
                 dict(enabled=True, expected_revision=pending["revision"]))
            end = time.monotonic() + attempts
            while time.monotonic() < end:
                row = call("GET", f"/extensions/mcp/{identity}")
                if row["state"] in ("ready", "failed", "needs_authorization", "needs_configuration"):
                    print(identity, row["state"], row["error_code"], row["tool_count"], flush=True)
                    assert row["state"] == expected, (identity, row["state"], row["error_code"])
                    if expected == "ready":
                        assert row["active_transport"] and row["negotiated_protocol"] not in ("", "auto")
                    if identity in ("qa-events","qa-fallback"):
                        assert (row["active_transport"],row["negotiated_protocol"]) == ("SSE","2024-11-05")
                    if identity == "qa-large": assert row["catalog_at_limit"]
                    if identity == "qa-noise": assert row["error_code"] == "mcp_stdio_preamble"
                    if identity == "qa-foreign": assert row["error_code"] == "mcp_sse_endpoint"
                    return row
                time.sleep(.08)
            raise AssertionError((identity, row["state"], row["error_code"]))

        try:
            wait_ready(port, process)
            if sdk:
                sdk_matrix(add, base, sdk.resolve())
                return
            url = f"http://127.0.0.1:{peer.server_port}/"
            script = base / "stdio fixture.py"
            script.write_text("""import json, os, sys
assert os.environ.get("PATH") and not os.environ.get("MDO_MCP_PRIVATE_TEST")
case=sys.argv[1]
if case == "cold":
    import time
    time.sleep(3.65)
if case == "banner": print("Loading sample server")
if case == "blank": print("")
if case == "bom": sys.stdout.buffer.write(bytes([239,187,191]))
if case == "noise": print("Starting server\\n"*10)
if case == "broken": print("{oops")
if case == "stderr": print("Example banner",file=sys.stderr)
for line in sys.stdin.buffer:
    msg=json.loads(line)
    if 'id' not in msg: continue
    if msg['method']=='server/discover' and case=='silent': continue
    if case == "cold":
        assert msg["method"] != "initialize"
        result = dict(supportedVersions=["2026-07-28"], capabilities={"tools": {}},
                      serverInfo=dict(name="cold", version="1")) if msg["method"] == "server/discover" else dict(
                      tools=[dict(name="echo", description="Hello", inputSchema=dict(type="object"))])
        result.update(resultType="complete", cacheScope="private", ttlMs=5000)
    elif msg['method']=='initialize':
        result=dict(protocolVersion=msg['params']['protocolVersion'],capabilities={'tools':{}},serverInfo={'name':'study','version':'1'})
    elif msg['method']=='tools/list':
        result=dict(tools=[dict(name='simple',description='Hello',inputSchema={'type':'object','properties':{}})])
        if case == "large":
            result['tools'] = [dict(name='tool_'+str(n), description='x'*1100, inputSchema={}) for n in range(1030)]
            result['nextCursor'] = 'should-not-fetch'
            assert not msg['params'].get('cursor')
    else: result={}
    print(json.dumps({'jsonrpc':'2.0','id':msg['id'],'result':result}),flush=True)
""", encoding="utf-8")
            for variant in ("plain", "blank", "banner", "bom", "stderr", "broken", "noise"):
                add("qa-"+variant, {"command":sys.executable,"args":[str(script),variant]},
                    "failed" if variant in ("noise","broken") else "ready")
            cold = add("qa-cold", {"command":sys.executable, "args":[str(script),"cold"]}, "ready", 14)
            assert cold["negotiated_protocol"] == "2026-07-28", cold
            add("qa-silent", {"command":sys.executable, "args":[str(script),"silent"]}, "ready", 10)
            assert add("qa-large", {"command":sys.executable,"args":[str(script),"large"]},
                       "ready", 15)["tool_count"] == 1024
            add("qa-expired", {"url": url + "expired"}, "ready")
            assert Peer.expired.count("initialize") == 2 and Peer.expired.count("server/discover") == 1, Peer.expired
            assert Peer.expired.count("tools/list") == 2 and "tools/call" not in Peer.expired
            for name in ("events", "fallback"):
                path = name + "/sse" if name == "events" else name
                assert add("qa-" + name, {"url": url + path}, "ready")["tool_count"] == 1
            add("qa-foreign", {"type": "sse", "url": url + "foreign/events"}, "failed")
            for version in Peer.revisions:
                row = add("rev-"+version, {"url": url + version}, "ready")
                assert row["negotiated_protocol"] == version and row["tool_count"] == 1

        finally:
            Peer.closed.set()
            stop_host(process)
            peer.shutdown()
            peer.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--python-sdk", type=Path, help="Run the SDK cases only, using this Python package directory")
    args = parser.parse_args()
    run(args.host.resolve(), args.python_sdk)

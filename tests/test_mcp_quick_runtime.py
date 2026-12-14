"""Exercise the quick-add JS recipe through a live product and loopback MCP peers."""
import argparse
import json
import os
import subprocess
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlencode

from current_product_host import APP, product_http_config
from test_api_runtime import ROOT, free_port, request, wait_ready
from test_interrupt_runtime import stop_host
from test_mcp_automatic_native import Peer


class QuickPeer(Peer):
    def do_POST(self):
        if self.path == "/auth" and self.headers.get("Authorization") == "Bearer quick-fixture-token":
            self.path = "/retry"
        super().do_POST()


def run(host, cc, browser=None):
    port = free_port()
    with tempfile.TemporaryDirectory(prefix="mcp-quick-", dir=ROOT / ".build") as raw, product_http_config(port) as config:
        base = Path(raw)
        home = base / "home"
        program = base / "fixture space.exe"
        subprocess.run([cc, "-Os", "-DQA_STANDALONE", str(ROOT / "tests/fixtures/mcp-directory-server.c"),
                        "-o", str(program)], check=True, capture_output=True)
        peer = ThreadingHTTPServer(("127.0.0.1", 0), QuickPeer)
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        log = base / "host.log"
        environment = dict(os.environ, MDO_HOME=str(home), USERPROFILE=str(base), USE_WEBVIEW="0")
        with log.open("wb") as output:
            process = subprocess.Popen([str(host), str(config), "--", "--home", str(home)],
                                       cwd=APP, env=environment, stdout=output, stderr=subprocess.STDOUT,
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
            deadline = time.monotonic() + attempts
            observed_retry = False
            while time.monotonic() < deadline:
                row = call("GET", f"/extensions/mcp/{identity}")
                if row["retry_after_seconds"] > 0:
                    assert row["retry_after_seconds"] > 0 and row["attempt"] > 0, row
                    assert row["http_status"] == 503 and row["error_code"] == "mcp_http_error", row
                    observed_retry = True
                if row["state"] == expected:
                    if identity == "quick-public":
                        assert observed_retry, row
                    activation = call("GET", f"/mcp/connections/{identity}")["activation"]
                    assert activation["state"] == expected, activation
                    if expected == "ready":
                        assert not activation["error_code"] and not activation["http_status"], activation
                    return row
                time.sleep(0.1)
            raise AssertionError((identity, expected, row))

        try:
            wait_ready(port, process)
            base_url = f"http://127.0.0.1:{peer.server_port}"
            public = add("quick-public", {"url": base_url + "/retry"}, "ready")
            assert public["tool_count"] == 1
            add("quick-protected", {"url": base_url + "/auth"}, "needs_authorization")
            assert Peer.auth_requests == 1
            auth = call("GET", "/mcp/connections/quick-protected")
            fields = {key: auth[key] for key in ("id", "extension_id", "variant", "approval_digest", "enabled", "values")}
            saved = call("POST", "/mcp/connections", dict(fields, action="save",
                         expected_revision=auth["revision"], secrets={"authorization": "Bearer quick-fixture-token"}))
            live = call("GET", "/mcp/connections/quick-protected")
            assert saved["secrets_set"]["authorization"] and live["secrets_set"]["authorization"], (
                saved["secrets_set"], live["secrets_set"], live["activation"]["state"])
            assert "quick-fixture-token" not in json.dumps(saved)
            private = home / "data" / "mcp" / "connections" / "quick-protected.json"
            assert b"quick-fixture-token" not in private.read_bytes()
            assert b"quick-fixture-token" not in (home / "mcp" / "quick-protected" / "mcp.json").read_bytes()
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline:
                if call("GET", "/mcp/connections/quick-protected")["activation"]["state"] == "ready":
                    break
                time.sleep(0.1)
            else:
                raise AssertionError("Static Authorization did not recover a connection that first returned HTTP 401")
            local = add("quick-stdio", {"command": str(program), "args": ["word with spaces"]}, "ready")
            assert local["tool_count"] >= 1
            if os.name == "nt":
                node = base / "node fixture"
                cli = node / "node_modules/npm/bin/npx-cli.js"
                cli.parent.mkdir(parents=True)
                cli.write_text("// stand-in entry point")
                (node / "npx.cmd").write_text("exit /b 1")
                (node / "node.exe").write_bytes(program.read_bytes())
                launch = {"command": str(node / "npx.cmd"),
                          "args":["--include","word with spaces","--include","","a&b"]}
                assert add("qa-launcher", launch, "ready")["tool_count"] >= 1
            missing = add("quick-missing", {"command": str(base / "missing.exe")}, "failed")
            assert missing["error_code"] == "mcp_program_unavailable", missing
            scopes = {row["id"]: row for row in call("GET", "/mcp/availability/mdo.default?project=default")}
            assert scopes["quick-stdio"]["restriction"] == "", scopes
            rules = home / "workspace" / ".mdo"
            rules.mkdir(parents=True, exist_ok=True)
            (rules / "mcp.json").write_text(json.dumps({"mcp:qa.quick-stdio": False}), encoding="utf-8")
            scopes = {row["id"]: row for row in call("GET", "/mcp/availability/mdo.default?project=default")}
            assert scopes["quick-stdio"]["restriction"] == "project", scopes
            if browser:
                for width in (1400, 390):
                    query = urlencode({"mcp": base_url + f"/browser-{width}"})
                    result = subprocess.run(
                        ["node", str(ROOT / "tests/queue_browser_driver.mjs"), str(browser),
                         str(base / f"browser-{width}"), f"http://127.0.0.1:{port}/?{query}#/settings/mcp",
                         str(width), str(base / f"mcp-{width}.png"),
                         str(ROOT / "tests/mcp_quick_browser_driver.js"), "desktop"],
                        capture_output=True, encoding="utf-8", timeout=50)
                    assert result.returncode == 0 and json.loads(result.stdout)["passed"], (result.stdout, result.stderr)
                    # Both viewports run the same real add/import interactions.
                    record = next(row for row in call("GET", "/mcp/connections") if row["name"] == "Browser MCP fixture")
                    call("POST", "/mcp/connections", dict(action="remove", id=record["id"], expected_revision=record["revision"]))
                    directory_id = record["directory_id"]
                    directory = call("GET", f"/extensions/mcp/{directory_id}")
                    call("POST", f"/extensions/mcp/{directory_id}/actions",
                         dict(action="remove", expected_revision=directory["revision"]))
            print("MCP quick add: public retry, observed HTTP 401, stdio argv, extension and connection writes passed")
        finally:
            stop_host(process)
            peer.shutdown()
            peer.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--cc", default="E:/software/w64devkit/bin/gcc.exe")
    parser.add_argument("--browser", type=Path)
    args = parser.parse_args()
    run(args.host.resolve(), args.cc, args.browser)

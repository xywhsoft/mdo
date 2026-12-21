"""Run the real supplier wizard API against a loopback provider only."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from model_fixture import model_catalog
from test_api_runtime import ROOT, free_port, request, wait_ready


class Supplier(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, data):
        raw = json.dumps(data).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        self.server.calls.append((self.path, self.headers))
        if self.path == "/public/models":
            common = {"type": "chat", "limit": {"context": 1000000, "output": 131072},
                      "capabilities": {"tools": {"supported": True},
                                       "reasoning": {"supported": True, "effort": ["low", "high", "max"]}},
                      "modalities": {"input": ["text", "image/png", "image/jpeg"]}}
            self.reply({"data": [dict(common, id=k, api={k: {"base_url": "https://ignored.invalid"}})
                                 for k in ["chat-completions", "responses", "messages", "generate-content"]] +
                                [{"id": "not-chat", "type": "embedding"}]})
            return
        self.reply({"data": [{"id": "fixture"}]})

    def do_POST(self):
        self.server.calls.append((self.path, self.headers))
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        replay = any(m["role"] == "tool" for m in body["messages"])
        msg = {"role": "assistant", "content": "OK"}
        if body.get("tools") and not replay:
            msg = {"role": "assistant", "content": None, "tool_calls": [
                {"type": "function", "id": "call_1", "function": {
                    "name": "mdo_connection_probe", "arguments": "{}"}}]}
        self.reply({"id": "qa", "model": body["model"], "choices": [{
            "index": 0, "message": msg, "finish_reason": "tool_calls" if "tool_calls" in msg else "stop"}],
            "usage": {"prompt_tokens": 25, "completion_tokens": 1}})


def verify(port, server):
    def api(path, payload=None, status=200, etag=None):
        headers = {"Content-Type": "application/json"}
        if etag:
            headers["If-Match"] = etag
        actual, head, data = request(port, "POST" if payload else "GET", "/api/v1/models/" + path,
                                     body=json.dumps(payload).encode() if payload else None, headers=headers)
        assert b"header-fixture-key" not in data and b"env-fixture-only" not in data
        assert actual == status, (path, actual, data[:480])
        return json.loads(data).get("data"), head.get("etag")

    base = f"http://127.0.0.1:{server.server_port}"
    config = model_catalog(endpoint=base + "/go/openai/v1/chat/completions")
    provider, model = config["providers"][0], config["items"][0]
    provider.update(auth_mode="bearer", models_url=base + "/go/v1/models", headers=[
        {"name": "x-opencode-session", "value": "ses_${session.id}", "scope": "inference"},
        {"name": "X-Trace", "value": "${request.id}"},
        {"name": "X-Company", "secret_ref": "env:MDO_EXTRA_QA"},
        {"name": "X-Discovery", "value": "list", "scope": "discovery"},
        {"name": "User-Agent", "value": "${app.ua} test"}])
    model["headers"] = [{"name": "x-company", "value": "model"}]
    key = "header-fixture-key"
    for invalid in [{"name": "Host", "value": "example"},
                    {"name": "X-Bad", "value": "value\r\nno"},
                    {"name": "X-Invalid", "value": "${env.PATH}"},
                    {"name": "Authorization", "value": "plaintext"},
                    {"name": "X-Company", "value": "duplicate"}]:
        changed = dict(provider, headers=provider["headers"] + [invalid])
        api("discover", {"provider": changed, "key": key}, 422)
    api("discover", {"provider": dict(provider, models_url="http://localhost:1/models"), "key": key}, 422)
    assert not server.calls
    data, _ = api("discover", {"provider": provider, "key": key})
    assert data["items"] == ["fixture"]
    path, h = server.calls[-1]
    assert path == "/go/v1/models" and "x-opencode-session" not in h
    assert h.get_all("User-Agent")[0].endswith(" test") and len(h.get_all("User-Agent")) == 1
    assert h["X-Company"] == "env-fixture-only" and h["X-Discovery"] == "list"
    assert h.get_all("Authorization") == ["Bearer " + key]
    _, revision = api("config")
    added, _ = api("add", {"provider": provider, "model": model, "key": key}, 201, revision)
    assert added["added"] and added["verification_saved"]
    saved, _ = api("config")
    assert saved["providers"][0]["credential"]["secret_ref"].startswith("vault:")
    assert saved["items"][0]["headers"] == model["headers"]
    api("test", {"model_id": model["id"], "tools": True})
    calls = server.calls[1:]
    assert len(calls) == 5, len(calls)
    for path, h in calls:
        assert path == "/go/openai/v1/chat/completions"
        assert h.get_all("Authorization") == ["Bearer " + key] and "x-api-key" not in h
        assert h.get_all("X-Company") == ["model"] and "X-Discovery" not in h
        assert len(h.get_all("User-Agent")) == 1 and h["User-Agent"].endswith(" test")
    ids = [h["x-opencode-session"] for _, h in calls]
    assert all(re.fullmatch("ses_[a-f0-9]{32}", s) for s in ids)
    assert ids[1] == ids[2] and ids[3] == ids[4] and len(set(ids)) == 3
    assert len({h["X-Trace"] for _, h in calls}) == len(calls)
    profile = dict(provider, template_id="opencode", models_url=base + "/public/models",
                   endpoints={**provider["endpoints"], "responses": base + "/go/openai/v1/responses",
                              "anthropic_messages": base + "/go/anthropic/v1/messages"})
    data, _ = api("discover", {"provider": profile, "key": key})
    assert data["items"] == ["chat-completions", "responses", "messages"]
    assert [r["protocol"] for r in data["parameters"]] == [
        "openai-chat-completions", "openai-responses", "anthropic-messages"]
    for row in data["parameters"]:
        fields = {k: f["value"] for k, f in row["fields"].items()}
        assert fields["context_tokens"] == 1000000 and fields["max_output_tokens"] == 131072
        assert fields["tools"] and fields["input_modalities"] == ["text", "image"]
        assert fields["reasoning"]["efforts"] == ["low", "high", "max"]
    anonymous = dict(provider, auth_mode="none", credential={"secret_ref": "env:MDO_MISSING_QA_KEY"})
    api("discover", {"provider": anonymous})
    assert "Authorization" not in server.calls[-1][1]
    anonymous["id"] = "anonymous"
    _, revision = api("config")
    before = len(server.calls)
    api("add", {"provider": anonymous, "model": dict(model, id="anonymous", provider="anonymous")}, 201, revision)
    assert len(server.calls) == before + 3 and all("Authorization" not in h for _, h in server.calls[before:])
    for mode in ["auto", "none", "custom", "api-key", "bearer"]:
        changed = dict(provider, endpoints={"anthropic_messages": base + "/v1/messages"}, auth_mode=mode)
        if mode == "custom":
            changed["headers"] = [{"name": "Authorization", "value": "Token ${credential.api_key}"}]
        if mode == "api-key":
            changed["auth_header"] = "Api-Key"
        api("discover", {"provider": changed, "key": key})
        h = server.calls[-1][1]
        assert h.get_all("anthropic-version") == ["2023-06-01"]
        assert h.get_all("x-api-key") == ([key] if mode == "auto" else None)
        assert h.get_all("Api-Key") == ([key] if mode == "api-key" else None)
        assert h.get_all("Authorization") == {"custom": ["Token " + key], "bearer": ["Bearer " + key]}.get(mode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="header-test-", dir=ROOT / ".build") as raw, \
            ThreadingHTTPServer(("127.0.0.1", 0), Supplier) as server:
        server.calls = []
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base, port = Path(raw), free_port()
        exe = base / "mdo.exe"
        shutil.copy2(args.packed.resolve(), exe)
        config = {"services": [{"class": "http", "enabled": True, "name": "headers-qa",
            "ip": "127.0.0.1", "port": port, "host_default": {"enabled": True, "name": "mdo",
            "path": "web", "devlang": "c", "devfile": "generated/mdo_unity.c"}}]}
        (base / "xs.json").write_text(json.dumps(config))
        with (base / "native.log").open("wb") as log:
            process = subprocess.Popen([str(exe)], cwd=base, stdout=log, stderr=log,
                env=dict(os.environ, USE_WEBVIEW="0", MDO_HOME=str(base / "home"), MDO_EXTRA_QA="env-fixture-only"),
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            try:
                wait_ready(port, process)
                verify(port, server)
            finally:
                process.terminate()
                process.wait(timeout=10)
                server.shutdown()
        raw_log = (base / "native.log").read_bytes()
        assert b"header-fixture-key" not in raw_log and b"env-fixture-only" not in raw_log
    print("PASS model HTTP headers, discovery, verification, tool replay, vault, auth modes")


if __name__ == "__main__":
    main()

"""Bounded summary recovery, cancellation and continuation on real packs.

Serial cases use only a synthetic loopback model and disposable Home.
No production credentials, paid models, tools, stress or high-load tests.
"""
from model_fixture import conversation_catalog
import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time

from test_api_runtime import ROOT, free_port, request, session_events, wait_ready
from test_packed_compaction_recovery import CODING_SUMMARY


class Model(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    mode = "valid"
    calls = Counter()
    requests = []

    def log_message(self, *_):
        pass

    def handle(self):
        try:
            super().handle()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass

    def send_responses_fixture(self, body):
        summary = "Create a precise continuation summary" in json.dumps(body)
        kind = "summary" if summary else "normal"
        type(self).calls[kind] += 1
        interrupted = (summary and self.mode != "main-draft" and
                       (self.calls[kind] == 1 or self.mode == "persistent")) or (
                       not summary and self.mode == "main-draft")
        if interrupted:
            code = self.mode if self.mode in ("insufficient_quota", "permission_denied") else "synthetic_upstream_fault"
            frames = [{"type": "response.output_text.delta", "output_index": 0,
                       "content_index": 0, "delta": "INCOMPLETE_PRIVATE_DRAFT"},
                      {"type": "error", "error": {"type": "server_error", "code": code, "message": "offline"}}]
            raw = "".join("data: " + json.dumps(frame) + "\n\n" for frame in frames).encode()
        else:
            assert "INCOMPLETE_PRIVATE_DRAFT" not in json.dumps(body)
            tokens = 11400 if self.mode == "valid" else 300
            raw = json.dumps(dict(id="resp_sample", object="response", status="completed", model=body["model"],
                output=[dict(id="msg_sample", type="message", role="assistant", status="completed",
                             content=[dict(type="output_text", text=CODING_SUMMARY if summary else "Done", annotations=[])])],
                usage=dict(input_tokens=tokens, output_tokens=50, total_tokens=tokens + 50))).encode()
        self.send_response(200)
        if interrupted and self.mode == "once":
            self.send_header("Retry-After", "2")
        self.send_header("Content-Type", "text/event-stream" if interrupted else "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(raw)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if "input" in body:
            return self.send_responses_fixture(body)
        summary = any(str(m.get("content")).startswith("Create a precise continuation summary") for m in body["messages"])
        kind = "summary" if summary else "normal"
        type(self).calls[kind] += 1
        type(self).requests.append({"kind": kind, "has_marker": "PIXEL_KEEP" in json.dumps(body["messages"]),
            "user_messages": sum(m["role"] == "user" for m in body["messages"]),
            "tools": len(body.get("tools", []))})
        failure = summary and self.mode in ("quota", "wait")
        if failure:
            value = {"error": {"code": "daily_token_limit" if self.mode == "quota" else "rate_limit_exceeded",
                "message": "Synthetic summary service response"}}
        else:
            text = ("invalid summary" if summary and self.mode == "quality" else CODING_SUMMARY
                if summary else "Reply complete; PIXEL_KEEP: dimensions32 palette8 output pixels.png.")
            value = {"id": "compaction-failure-fixture", "model": body["model"], "choices": [{"index": 0,
                "message": {"role": "assistant", "content": text}, "finish_reason": "stop"}],
                "usage": {"prompt_tokens": max(1, len(json.dumps(body["messages"])) // 4),
                    "completion_tokens": max(1, len(text) // 4)}}
        status = 429 if failure else 200
        if not summary and self.mode == "completed-tool":
            if body["messages"][-1]["role"] == "tool":
                status = 401
                value = {"error": {"code": "invalid_api_key", "message": "fixture refusal"}}
            else:
                value["choices"][0].update(finish_reason="tool_calls", message=dict(role="assistant",
                    content=None, tool_calls=[dict(id="completed-read", type="function",
                    function=dict(name="read", arguments=json.dumps(dict(path="fixture.txt"))))]))
        if not summary and self.mode == "pending-user":
            status = 401
            value = {"error": {"code": "invalid_api_key", "message": "fixture refusal"}}
        if not summary and self.mode == "resume-tool":
            assert body["messages"][-1]["role"] == "tool", body["messages"][-1]["role"]
            assert body["messages"][-1]["tool_call_id"] == "completed-read"
            assert "OLD-CONTENT" in body["messages"][-1]["content"]
        raw = json.dumps(value).encode()
        self.send_response(status)
        if summary and self.mode == "quota":
            self.send_header("Retry-After", "2")
        if summary and self.mode == "wait":
            self.send_header("Retry-After", "10")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(raw)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed", type=Path, required=True)
    parser.add_argument("--record", type=Path)
    parser.add_argument("--serve-ui", action="store_true", help="Keep the passing fixture open until its stop file is created")
    args = parser.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", 0), Model)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    records = []
    try:
        with tempfile.TemporaryDirectory(prefix="packed-context-failure-", dir=ROOT / ".build") as raw:
            base = Path(raw)
            exe = base / "mdo.exe"
            shutil.copy2(args.packed.resolve(), exe)
            port = free_port()
            (base / "xs.json").write_text(json.dumps({"services": [{"class": "http", "enabled": True,
                "name": "summary-failure-qa", "ip": "127.0.0.1", "port": port,
                "host_default": {"enabled": True, "name": "mdo", "path": "web", "devlang": "c",
                    "devfile": "generated/mdo_unity.c"}}]}))
            log = (base / "native.log").open("wb")
            env = dict(os.environ, USE_WEBVIEW="0", MDO_HOME=str(base / "home"), MDO_CONTEXT_FIXTURE_KEY="fixture-only")
            process = None
            try:
                process = subprocess.Popen([str(exe)], cwd=base, env=env, stdout=log, stderr=log,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                wait_ready(port, process)
                def call(method, path, body=None, headers=None, status=200):
                    actual, fields, value = request(port, method, "/api/v1" + path,
                        body=None if body is None else json.dumps(body).encode(),
                        headers={"Content-Type": "application/json", **(headers or {})})
                    assert actual == status, (path, actual, value[:500])
                    return json.loads(value)["data"], fields
                def wait(run, timeout=20):
                    deadline = time.monotonic() + timeout
                    while time.monotonic() < deadline:
                        value, _ = call("GET", "/runs/" + run["id"])
                        if value["terminal"]:
                            return value
                        time.sleep(.02)
                    raise AssertionError("bounded run did not finish")
                settings, fields = call("GET", "/models/config")
                provider = json.loads(json.dumps(conversation_catalog()["providers"][0]))
                provider.update(id="context-fixture", name="Context fixture", builtin=False, editable=True, removable=True,
                    endpoints={"chat_completions": f"http://127.0.0.1:{server.server_port}/v1",
                               "responses": f"http://127.0.0.1:{server.server_port}/v1/responses"},
                    credential={"secret_ref": "env:MDO_CONTEXT_FIXTURE_KEY"})
                model = json.loads(json.dumps(conversation_catalog()["items"][0]))
                model.update(id="context-fixture", name="Context fixture", provider="context-fixture", builtin=False,
                    free=False, editable=True, removable=True, protocols=["openai-chat-completions"],
                    default_protocol="openai-chat-completions")
                model["window"].update(context_tokens=16384, max_input_tokens=16384, max_output_tokens=1024,
                    output_reserve_tokens=1024)
                settings["providers"].append(provider)
                settings["items"].append(model)
                settings["items"].append(dict(model, id="summary-stream", name="Summary stream",
                    protocols=["openai-responses"], default_protocol="openai-responses"))
                settings.pop("runtime_override", None)
                call("PUT", "/settings/models", {"schema_version": 1, "patch": settings}, {"If-Match": fields["etag"]})
                for mode in ("quality", "no-retries", "quota", "wait"):
                    _, fields = call("GET", "/settings")
                    limit = 0 if mode == "no-retries" else 2
                    call("PATCH", "/settings/settings", {"schema_version": 1, "patch": {
                        "agent": {"recovery_retries": limit}}}, {"If-Match": fields["etag"]})
                    Model.mode = "valid"
                    Model.calls = Counter()
                    Model.requests = []
                    session, _ = call("POST", "/sessions", {"project_id": "default", "title": f"Summary {mode}",
                        "model_id": "context-fixture", "reasoning_effort": "none", "permission_profile": "read-only",
                        "max_output_tokens": 1024}, status=201)
                    path = "/projects/default/sessions/" + session["id"]
                    if mode == "quality":
                        quality_path = path
                    prompt = "PIXEL_KEEP: dimensions32 palette8 output pixels.png. " + "history-note " * 1000
                    run, _ = call("POST", path + "/runs", {"prompt": prompt}, status=202)
                    assert wait(run)["state"] == "succeeded"
                    Model.mode = "quality" if mode == "no-retries" else mode
                    run, _ = call("POST", path + "/runs", {"prompt": "Continue the original task. " + prompt}, status=202)
                    expected_calls = limit + 1 if Model.mode == "quality" else 1
                    if mode == "wait":
                        deadline = time.monotonic() + 10
                        while not any(e["kind"] == "model_retry" and e.get("model_retry_after_ms") == 10000
                                      for e in session_events(port, "/api/v1" + path)):
                            assert time.monotonic() < deadline, Model.calls
                            time.sleep(.02)
                        cancelled_at = time.monotonic()
                        call("DELETE", "/runs/" + run["id"])
                        cancelled = wait(run)
                        cancel_ms = int((time.monotonic() - cancelled_at) * 1000)
                        assert cancelled["state"] == "cancelled", cancelled
                    else:
                        failed = wait(run)
                        assert failed["state"] == "failed" and not failed["turn_retry_at"], failed
                        assert failed["recovery_action"] == ("check_allowance" if mode == "quota" else "repair_context"), failed
                        # Neither the passage of time nor a cosmetic route edit
                        # may spend another summary request without a decision.
                        current, fields = call("GET", "/models/config")
                        current.pop("runtime_override", None)
                        next(p for p in current["providers"] if p["id"] == "context-fixture")["name"] += " repaired"
                        call("PUT", "/settings/models", {"schema_version": 1, "patch": current}, {"If-Match": fields["etag"]})
                        time.sleep(.2)
                    assert Model.calls == Counter(normal=1, summary=expected_calls), Model.calls
                    recovery, _ = call("GET", path + "/recovery")
                    assert recovery["resume_required"] and recovery["items"] == [], recovery
                    Model.mode = "valid"
                    resumed, _ = call("POST", path + "/resume", {"recovery_token": recovery["recovery_token"],
                        "decisions": [], "client_resume_id": "a" * 32}, status=202)
                    resumed = wait(resumed)
                    assert resumed["state"] == "succeeded" and resumed["resume"], resumed
                    assert Model.calls["summary"] == expected_calls + 1, Model.calls
                    recovery, _ = call("GET", path + "/recovery")
                    assert not recovery["resume_required"], recovery
                    followup, _ = call("POST", path + "/runs", {"prompt": "Continue; recall the original dimensions and filename."}, status=202)
                    assert wait(followup)["state"] == "succeeded"
                    events = session_events(port, "/api/v1" + path)
                    assert sum(e["kind"] == "agent_start" and e["user_message_sequence"] > 0 for e in events) == 3, events
                    assert sum(e["kind"] == "error" for e in events) == int(mode != "wait"), [(e["kind"],e.get("model_error_kind")) for e in events]
                    assert Model.calls["normal"] == 3 and all(r["has_marker"] for r in Model.requests), Model.requests
                    assert all(r["tools"] == Model.requests[0]["tools"] for r in Model.requests if r["kind"] == "summary"), Model.requests
                    record = {"mode": mode, "calls": dict(Model.calls), "initial_errors": int(mode != "wait"),
                        "retained_before_repair": True, "automatic_recovery": False,
                        "resume_and_followup": True}
                    if mode == "wait":
                        record["cancel_ms"] = cancel_ms
                        assert record["cancel_ms"] < 2000, record
                    records.append(record)
                for mode, limit, expected, success in (
                    ("once", 10, 2, True), ("persistent", 10, 4, False), ("persistent", 1, 2, False),
                    ("disabled", 0, 1, False),
                    ("insufficient_quota", 10, 1, False), ("permission_denied", 10, 1, False),
                    ("main-draft", 10, 1, False),
                ):
                    _, fields = call("GET", "/settings")
                    call("PATCH", "/settings/settings", {"schema_version": 1, "patch": {
                        "agent": {"recovery_retries": limit, "stream_retries": 2 if mode == "main-draft" else 0}}},
                        {"If-Match": fields["etag"]})
                    Model.mode, Model.calls = "valid", Counter()
                    session, _ = call("POST", "/sessions", {"project_id": "default", "title": f"Summary {mode}",
                        "model_id": "summary-stream", "reasoning_effort": "none", "permission_profile": "read-only",
                        "max_output_tokens": 1024}, status=201)
                    path = "/projects/default/sessions/" + session["id"]
                    run, _ = call("POST", path + "/runs", {"prompt": prompt}, status=202)
                    assert wait(run)["state"] == "succeeded"
                    Model.mode = mode
                    run, _ = call("POST", path + "/runs", {"prompt": "Continue. " + prompt}, status=202)
                    got = wait(run)
                    events = session_events(port, "/api/v1" + path)
                    delays = [e["model_retry_after_ms"] for e in events if e["kind"] == "model_retry"
                              and e.get("model_wait_kind") == "waiting_compaction" and e["model_retry_after_ms"]]
                    assert Model.calls == Counter(summary=expected, normal=2 if success or mode == "main-draft" else 1), (
                        mode, Model.calls, got["state"], delays)
                    assert got["state"] == ("succeeded" if success else "failed") and not got["turn_retry_at"], mode
                    expected_delays = [2000] if success else [1000, 2000, 4000][:expected - 1]
                    assert delays == expected_delays, (mode, delays)
                    if success:
                        assert "INCOMPLETE_PRIVATE_DRAFT" not in json.dumps(events)
                        done, = [e for e in events if e["kind"] == "compaction_done"]
                        assert done["context"]["summary_tokens"] > 0 and done["input_tokens"] == 300
                        assert done["context"]["active_tokens"] > done["context"]["tool_tokens"]
                    if mode in ("disabled", "persistent"):
                        failure = next(e for e in events if e["kind"] == "error")["model_failure"]
                        reason = "summary_disabled" if not limit else "summary_exhausted"
                        assert failure["retry"]["decision"] == failure["reason"] == reason == got["recovery_reason"], (
                            mode, failure.get("reason"), got.get("recovery_reason"))
                    records.append({"mode": mode, "limit": limit, "calls": dict(Model.calls), "delays": delays})
                result = {"passed": True, "cases": records}
                if args.record:
                    args.record.parent.mkdir(parents=True, exist_ok=True)
                    args.record.write_text(json.dumps(result, indent=2) + "\n")
                print(json.dumps(result, indent=2))
                if args.serve_ui:
                    stop = base / "stop"
                    print(json.dumps({"url": f"http://127.0.0.1:{port}/#{quality_path}",
                        "stop_file": str(stop)}), flush=True)
                    while not stop.exists():
                        assert process.poll() is None, "Packed summary failure fixture exited"
                        time.sleep(.2)
            except Exception:
                print((base / "native.log").read_text(errors="replace"))
                raise
            finally:
                if process is not None and process.poll() is None:
                    process.terminate()
                    process.wait(timeout=10)
                log.close()
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=3)


if __name__ == "__main__":
    main()

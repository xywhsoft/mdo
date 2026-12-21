from model_fixture import conversation_catalog
"""Retained summary recovery, cancellation and continuation on real packs.

Three serial cases use only a synthetic loopback model and disposable Home.
No production credentials, paid models, tools, stress or high-load tests.
"""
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

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        summary = body["messages"][0]["content"].startswith("Create a precise continuation summary")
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
        raw = json.dumps(value).encode()
        self.send_response(429 if failure else 200)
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
    parser.add_argument("--quality-timer", action="store_true",
                        help="Wait for a real recovery interval after an invalid summary with short retries off")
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
                    endpoints={"chat_completions": f"http://127.0.0.1:{server.server_port}/v1"},
                    credential={"secret_ref": "env:MDO_CONTEXT_FIXTURE_KEY"})
                model = json.loads(json.dumps(conversation_catalog()["items"][0]))
                model.update(id="context-fixture", name="Context fixture", provider="context-fixture", builtin=False,
                    free=False, editable=True, removable=True, protocols=["openai-chat-completions"],
                    default_protocol="openai-chat-completions")
                model["window"].update(context_tokens=16384, max_input_tokens=16384, max_output_tokens=1024,
                    output_reserve_tokens=1024, summary_tokens=1024)
                settings["providers"].append(provider)
                settings["items"].append(model)
                settings.pop("runtime_override", None)
                call("PUT", "/settings/models", {"schema_version": 1, "patch": settings}, {"If-Match": fields["etag"]})
                if args.quality_timer:
                    _, fields = call("GET", "/settings")
                    call("PATCH", "/settings/settings", {"schema_version": 1, "patch": {
                        "agent": {"recovery_retries": 0}}}, {"If-Match": fields["etag"]})
                for mode in (("quality",) if args.quality_timer else ("quality", "quota", "wait")):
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
                    Model.mode = mode
                    run, _ = call("POST", path + "/runs", {"prompt": "Continue the original task. " + prompt}, status=202)
                    expected_calls = 11 if mode == "quality" and not args.quality_timer else 1
                    deadline = time.monotonic() + 10
                    while Model.calls["summary"] < expected_calls:
                        assert time.monotonic() < deadline, Model.calls
                        time.sleep(.02)
                    if mode == "quality":
                        while not any(e["kind"] == "model_retry" and
                                      e.get("model_error_kind") == "waiting_compaction"
                                      for e in session_events(port, "/api/v1" + path)):
                            assert time.monotonic() < deadline, Model.calls
                            time.sleep(.02)
                    # Exhausted quality attempts and business blockers retain
                    # the original run, rather than publishing a final error.
                    time.sleep(.15)
                    retained, _ = call("GET", "/runs/" + run["id"])
                    assert not retained["terminal"], retained
                    events = session_events(port, "/api/v1" + path)
                    assert not any(e["kind"] == "error" for e in events), events
                    assert Model.calls == Counter(normal=1, summary=expected_calls), Model.calls
                    if mode == "quota":
                        assert any(e.get("model_wait_kind") == "waiting_quota_reset" and
                                   e.get("model_error_kind") == "daily_token_limit" for e in events), events
                    if mode == "wait":
                        cancelled_at = time.monotonic()
                        call("DELETE", "/runs/" + run["id"])
                        cancelled = wait(run)
                        cancel_ms = int((time.monotonic() - cancelled_at) * 1000)
                        assert cancelled["state"] == "cancelled", cancelled
                        recovery, _ = call("GET", path + "/recovery")
                        assert recovery["resume_required"] and recovery["items"] == [], recovery
                        Model.mode = "valid"
                        resumed, _ = call("POST", path + "/resume", {"recovery_token": recovery["recovery_token"],
                            "decisions": [], "client_resume_id": "a" * 32}, status=202)
                        resumed = wait(resumed)
                        assert resumed["state"] == "succeeded" and resumed["resume"], resumed
                    else:
                        Model.mode = "valid"
                        if args.quality_timer:
                            wait_event = next(e for e in events if e.get("model_error_kind") == "waiting_compaction")
                            delay = wait_event["model_retry_after_ms"] / 1000
                            assert delay > 0, wait_event
                            started = time.monotonic()
                            print("Waiting for the advertised summary retry interval", delay, flush=True)
                        elif mode == "quality":
                            current, fields = call("GET", "/models/config")
                            current.pop("runtime_override", None)
                            # A cosmetic revision must not spend another summary attempt.
                            next(p for p in current["providers"] if p["id"] == "context-fixture")["name"] += " repaired"
                            call("PUT", "/settings/models", {"schema_version": 1, "patch": current}, {"If-Match": fields["etag"]})
                            time.sleep(1.3)
                            assert Model.calls["summary"] == expected_calls, Model.calls
                            current, fields = call("GET", "/models/config")
                            current.pop("runtime_override", None)
                            route = next(p for p in current["providers"] if p["id"] == "context-fixture")
                            route["endpoints"]["chat_completions"] = f"http://127.0.0.1:{server.server_port}/repaired/v1"
                            call("PUT", "/settings/models", {"schema_version": 1, "patch": current}, {"If-Match": fields["etag"]})
                        resumed = wait(run, delay + 20 if args.quality_timer else 20)
                        if args.quality_timer:
                            assert time.monotonic() - started >= delay - 1
                            assert Model.calls["summary"] == 2, Model.calls
                        assert resumed["state"] == "succeeded" and not resumed["resume"], resumed
                    recovery, _ = call("GET", path + "/recovery")
                    assert not recovery["resume_required"], recovery
                    followup, _ = call("POST", path + "/runs", {"prompt": "Continue; recall the original dimensions and filename."}, status=202)
                    assert wait(followup)["state"] == "succeeded"
                    events = session_events(port, "/api/v1" + path)
                    assert sum(e["kind"] == "agent_start" and e["user_message_sequence"] > 0 for e in events) == 3, events
                    assert not any(e["kind"] == "error" for e in events), events
                    assert Model.calls["normal"] == 3 and all(r["has_marker"] for r in Model.requests), Model.requests
                    assert all(r["tools"] == 0 for r in Model.requests if r["kind"] == "summary"), Model.requests
                    record = {"mode": mode, "calls": dict(Model.calls), "final_errors": 0,
                        "retained_before_repair": True, "automatic_recovery": mode != "wait",
                        "resume_and_followup": True}
                    if mode == "wait":
                        record["cancel_ms"] = cancel_ms
                        assert record["cancel_ms"] < 2000, record
                    records.append(record)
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

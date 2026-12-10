"""Restart a real packaged service with a blocked model, queued input and an uncertain tool."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_packed_home_lease import ROOT, release_packed_copies, request, site, start, stop, wait_bootstrap
from test_packed_queue_start_recovery import configure_model


def wait(predicate, description, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(.05)
    raise AssertionError(description)


def continue_in_browser(browser: Path, base: Path, port: int, path: str):
    script = base / "continue.js"
    script.write_text("""
      addEventListener("DOMContentLoaded", () => {
        const check = setInterval(() => {
          const button = document.querySelector('[data-recovery-focus="continue"]');
          const send = document.querySelector("#send");
          if (!button || button.disabled || button.closest("[hidden]") ||
              send?.dataset.action !== "resume") return;
          clearInterval(check);
          const prompt = document.querySelector("#prompt");
          prompt.value = "Keep this unsent draft";
          prompt.dispatchEvent(new Event("input", { bubbles: true }));
          button.click();
          const result = document.createElement("pre");
          result.id = "result";
          result.textContent = JSON.stringify({ passed: prompt.value === "Keep this unsent draft" });
          document.body.append(result);
        }, 50);
      });
    """, encoding="utf-8")
    command = ["node", str(ROOT / "tests/queue_browser_driver.mjs"), str(browser),
        str(base / "chrome-profile"), f"http://127.0.0.1:{port}/#{path}", "1400",
        str(base / "recovery.png"), str(script), "desktop"]
    result = subprocess.run(command, capture_output=True, timeout=50)
    assert result.returncode == 0 and json.loads(result.stdout)["passed"], result.stderr.decode(errors="replace")


def check(packed: Path, browser: Path | None = None):
    gate = threading.Event()
    resume_gate = threading.Event()
    history = {}
    lock = threading.Lock()

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_args):
            pass

        def do_POST(self):
            data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = data["messages"]
            prompt = next(str(row.get("content")) for row in reversed(messages) if row["role"] == "user")
            with lock:
                seen = history.setdefault(prompt, [])
                seen.append(messages)
                count = len(seen)
            tool = None
            if prompt == "uncertain tool" and count == 1:
                tool = ("pending-exec", "exec", {"argv": [sys.executable, "-c", "print('fixture')"]})
            if prompt == "queued original" and count == 1:
                tool = ("saved-read", "read", {"path": "proof.txt"})
            if ((prompt in {"standalone original", "legacy original", "explicit stop"} and count == 1) or
                    (prompt == "queued original" and count == 2)):
                gate.wait(30)
            if prompt == "queued original" and count == 3:
                resume_gate.wait(30)
            message = {"role": "assistant", "content": "Continuation completed."}
            if tool:
                call_id, name, args = tool
                message.update(content="", tool_calls=[{"id": call_id, "type": "function",
                    "function": {"name": name, "arguments": json.dumps(args)}}])
            body = json.dumps({"id": "restart-fixture", "model": data["model"],
                "choices": [{"index": 0, "message": message, "finish_reason": "tool_calls" if tool else "stop"}],
                "usage": {"prompt_tokens": 50, "completion_tokens": 10}}).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Model) as peer, tempfile.TemporaryDirectory(
            prefix="restart-resume-", dir=ROOT / ".build") as raw:
        peer.daemon_threads = True
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        base = Path(raw)
        first_site, first_port = site(base, "before", packed)
        second_site, second_port = site(base, "after", packed)
        port = first_port
        home = base / "home"
        workspace = base / "workspace"
        workspace.mkdir()
        (workspace / "proof.txt").write_text("saved result", encoding="utf-8")
        env = dict(os.environ, USERPROFILE=str(base), USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="fixture-only")
        first = start(first_site, packed, home, env)
        second = None

        def call(method, path, body=None, expected=200):
            status, reply = request(port, method, "/api/v1" + path, body, timeout=15)
            assert status == expected, (method, path, status, reply)
            return reply["data"]

        def session(title):
            data = call("POST", "/sessions", {"project_id": "default", "title": title,
                "model_id": "queue-fixture", "protocol": "openai-chat-completions",
                "reasoning_effort": "none", "permission_profile": "balanced",
                "workspace_root": str(workspace)}, 201)
            return f'/projects/default/sessions/{data["id"]}'

        def enqueue(path, item_id, text):
            return call("POST", path + "/queue",
                {"id": item_id * 32, "text": text, "first": False, "managed": True}, 201)

        def run(path, prompt):
            return call("POST", path + "/runs", {"prompt": prompt}, 202)

        def calls(prompt):
            with lock:
                return len(history.get(prompt, []))

        def directory(path):
            return home / "sessions/default" / path.rsplit("/", 1)[-1]

        try:
            assert wait_bootstrap(first, port, first_site / "packed.log")[1]["data"]["ready"]
            configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1")
            queued, standalone, legacy, unsafe, stopped = [session(name) for name in
                ("Queued", "Standalone", "Old format", "Uncertain effect", "Explicit stop")]
            enqueue(queued, "a", "queued original")
            wait(lambda: calls("queued original") == 2, "The read result did not reach the first service")
            enqueue(queued, "b", "queued next")
            run(standalone, "standalone original")
            enqueue(legacy, "c", "legacy original")
            enqueue(legacy, "e", "legacy queued next")
            run(unsafe, "uncertain tool")
            enqueue(unsafe, "d", "after manual recovery")
            cancelled = run(stopped, "explicit stop")
            wait(lambda: calls("standalone original") and calls("legacy original") and calls("explicit stop"),
                "The startup fixture did not enter every model call")
            wait(lambda: call("GET", "/approvals")["items"], "The process approval was not pending")
            call("DELETE", "/runs/" + cancelled["id"])
            wait(lambda: call("GET", "/runs/" + cancelled["id"])["terminal"], "Stop did not settle")
            for path in (queued, standalone, unsafe):
                assert (directory(path) / "run-restart").read_text().startswith("rrun-")

            first.kill()
            first.wait(timeout=5)
            gate.set()
            # An earlier client already paused this queue after a restart.
            (directory(legacy) / "run-restart").unlink()
            old_queue = directory(legacy) / "queue.json"
            saved = json.loads(old_queue.read_bytes())
            saved.update(paused=True, error="queue_previous_run_unknown")
            old_queue.write_text(json.dumps(saved), encoding="utf-8")
            second = start(second_site, packed, home, env)
            port = second_port
            assert wait_bootstrap(second, port, second_site / "packed.log")[1]["data"]["ready"]

            # No web UI or recovery request is needed for automatic startup.
            wait(lambda: calls("queued original") == 3 and calls("standalone original") == 2
                and calls("legacy original") == 2, "The service did not automatically resume the interrupted work")
            assert not calls("queued next")
            assert calls("uncertain tool") == calls("explicit stop") == 1
            unsafe_queue = wait(lambda: q if (q := call("GET", unsafe + "/queue"))["paused"] else None,
                "The queue did not wait for tool recovery")
            assert unsafe_queue["error"] == "queue_previous_run_unknown"
            recovered = history["queued original"][2]
            read = [row for row in recovered if row.get("tool_call_id") == "saved-read"]
            assert len(read) == 1 and "saved result" in read[0]["content"]
            assert sum(row["role"] == "user" and row["content"] == "queued original" for row in recovered) == 1
            resume_gate.set()
            wait(lambda: calls("queued next") == 1, "The queue did not follow the resumed run")
            wait(lambda: calls("legacy queued next") == 1, "The old paused queue did not follow the resumed run")
            wait(lambda: all(row["terminal"] for row in call("GET", "/runs")["items"]), "Runs did not settle")
            assert not call("GET", queued + "/queue")["items"]
            recovery = call("GET", unsafe + "/recovery")
            assert recovery["resume_required"] and not recovery["automatic_resume"]
            assert [row["tool_call_id"] for row in recovery["items"]] == ["pending-exec"]
            assert not call("GET", stopped + "/recovery")["automatic_resume"]
            if browser:
                continue_in_browser(browser, base, port, unsafe)
                wait(lambda: calls("uncertain tool") == 2, "The recovery button did not resume the task")
            else:
                accepted = call("POST", unsafe + "/resume", {"recovery_token": recovery["recovery_token"],
                    "decisions": [{"tool_call_id": "pending-exec", "action": "record_uncertain"}]}, 202)
                wait(lambda: call("GET", "/runs/" + accepted["id"])["terminal"], "Manual resume did not settle")
            assert calls("uncertain tool") == 2 and calls("explicit stop") == 1
            wait(lambda: calls("after manual recovery") == 1, "The queue did not follow manual recovery")
        finally:
            gate.set()
            resume_gate.set()
            if second is not None:
                stop(second)
            stop(first)
            peer.shutdown()
            worker.join(timeout=3)
            release_packed_copies(first_site / packed.name, second_site / packed.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed", type=Path, required=True)
    parser.add_argument("--browser", type=Path, help="Also test the recovery control in Chromium")
    args = parser.parse_args()
    check(args.packed.resolve(), args.browser)
    print("Packed automatic startup recovery, queue ordering, saved result reuse, manual review and explicit Stop: PASS")

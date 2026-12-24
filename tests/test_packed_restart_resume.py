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
from test_packed_queue_start_recovery import configure_model, raw_request


def wait(predicate, description, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(.05)
    raise AssertionError(description)


def continue_in_browser(browser: Path, base: Path, port: int, path: str, *, start_new=False, stop_first=False, goal=False,
                        new_text="Start a new turn instead"):
    action = "stop-new-turn" if stop_first and start_new else "stop-resume" if stop_first else "new-turn" if start_new else "resume"
    if goal: action = "goal-" + action
    script = base / f"{action}.js"
    script.write_text("""
      addEventListener("DOMContentLoaded", () => {
        let stopped = !STOP_FIRST;
        let acknowledged = false;
        const originalFetch = window.fetch;
        window.fetch = async (url, options) => {
          const response = await originalFetch(url, options);
          if (IS_GOAL && options?.method === "PUT" && String(url).endsWith("/goal") &&
              JSON.parse(options.body).action === "resume" && response.ok) acknowledged = true;
          const route = START_NEW ? "/queue" : /\\/(resume|continue)$/.exec(String(url))?.[0];
          if (!IS_GOAL && options?.method === "POST" && route && String(url).endsWith(route) && response.ok)
            acknowledged = true;
          return response;
        };
        const check = setInterval(() => {
          const send = document.querySelector("#send");
          if (!stopped) {
            if (send?.dataset.action === "stop" && !send.disabled) {
              stopped = true;
              send.click();
            }
            return;
          }
          if (send?.dataset.action !== "resume" || send.disabled) return;
          clearInterval(check);
          const prompt = document.querySelector("#prompt");
          const triangle = send.querySelector('[data-icon="play"]');
          const triangleVisible = triangle && getComputedStyle(triangle).display !== "none";
          prompt.value = NEW_TEXT;
          prompt.dispatchEvent(new Event("input", { bubbles: true }));
          const arrow = send.querySelector('[data-icon="arrow-up"]');
          const sendNew = send.dataset.action === "send" && send.type === "submit" &&
            arrow && getComputedStyle(arrow).display !== "none";
          prompt.value = "";
          prompt.dispatchEvent(new Event("input", { bubbles: true }));
          const canResume = send.dataset.action === "resume" && send.type === "button";
          const noSeparateButton = !document.querySelector('[data-recovery-focus="continue"]');
          if (START_NEW) {
            prompt.value = NEW_TEXT;
            prompt.dispatchEvent(new Event("input", { bubbles: true }));
          }
          send.click();
          const result = document.createElement("pre");
          result.id = "result";
          document.body.append(result);
          const report = () => result.textContent = JSON.stringify({ passed: !!triangleVisible && sendNew && canResume && noSeparateButton });
          const ack = setInterval(() => {
            if (acknowledged) { clearInterval(ack); report(); }
          }, 25);
        }, 50);
      });
    """.replace("IS_GOAL", json.dumps(goal)).replace("START_NEW", json.dumps(start_new)).replace("STOP_FIRST", json.dumps(stop_first))
       .replace("NEW_TEXT", json.dumps(new_text)), encoding="utf-8")
    command = ["node", str(ROOT / "tests/queue_browser_driver.mjs"), str(browser),
        str(base / f"chrome-{action}"), f"http://127.0.0.1:{port}/#{path}", "1400",
        str(base / f"{action}.png"), str(script), "desktop"]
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
            if "Composer stopped goal fixture" in prompt:
                prompt = "Composer stopped goal fixture"
            with lock:
                seen = history.setdefault(prompt, [])
                seen.append(messages)
                count = len(seen)
            tool = None
            if prompt == "uncertain tool" and count == 1:
                tool = ("pending-exec", "exec", {"argv": [sys.executable, "-c", "print('fixture')"]})
            if prompt == "queued original" and count == 1:
                tool = ("saved-read", "read", {"path": "proof.txt"})
            if ((prompt in {"standalone original", "replace original", "legacy original", "explicit stop", "composer stop fixture",
                            "scheduled continue", "persisted continue", "abandon with held queue",
                            "Composer stopped goal fixture"} and count == 1) or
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
            if browser:
                live = session("Stop and continue using the composer")
                run(live, "composer stop fixture")
                wait(lambda: calls("composer stop fixture") == 1, "The live run did not start")
                continue_in_browser(browser, base, port, live, stop_first=True)
                wait(lambda: calls("composer stop fixture") == 2, "The triangle did not continue the stopped run")
                goal = session("Continue a stopped goal before its queued messages")
                endpoint = "/api/v1" + goal + "/goal"
                status, headers, _ = raw_request(port, "GET", endpoint)
                assert status == 200
                objective = "Composer stopped goal fixture"
                status, _, raw = raw_request(port, "PUT", endpoint, headers={
                    "Content-Type": "application/json", "If-Match": headers["etag"]},
                    body=json.dumps({"action": "create", "objective": objective, "token_budget": 60}).encode())
                assert status == 200, raw
                wait(lambda: calls(objective) == 1, "Goal did not start")
                enqueue(goal, "8", "Follow the resumed goal")
                continue_in_browser(browser, base, port, goal, goal=True, stop_first=True)
                wait(lambda: calls("Follow the resumed goal") == 1, "Queue did not follow the goal")
                assert calls(objective) == 2, calls(objective)
                assert call("GET", goal + "/goal")["status"] == "budget_limited"
                with_queue = session("Send new input ahead of held queue")
                run(with_queue, "abandon with held queue")
                wait(lambda: calls("abandon with held queue") == 1, "The replacement fixture did not start")
                enqueue(with_queue, "9", "follow held queue")
                continue_in_browser(browser, base, port, with_queue, start_new=True, stop_first=True,
                                    new_text="New turn ahead of queue")
                wait(lambda: calls("follow held queue") == 1, "The held queue did not follow the new turn")
                assert list(history).index("New turn ahead of queue") < list(history).index("follow held queue")
                assert calls("abandon with held queue") == 1
            queued, standalone, replacement, legacy, unsafe, stopped = [session(name) for name in
                ("Queued", "Standalone", "Replace interrupted turn", "Old format", "Uncertain effect", "Explicit stop")]
            enqueue(queued, "a", "queued original")
            wait(lambda: calls("queued original") == 2, "The read result did not reach the first service")
            # The second model request is gated. Counters must be visible
            # while it is still running, before xwork delivers a final result.
            def live_progress():
                rows = call("GET", "/runs")["items"]
                return next((row for row in rows if row["session_id"] == queued.split("/")[-1] and
                             not row["terminal"] and row["tool_calls"] == 1 and row["model_calls"] == 1), None)
            progress = wait(live_progress, "Live model/tool counters did not follow the completed read")
            current = call("GET", "/runs/" + progress["id"])
            assert not current["terminal"] and current["agent_turns"] == 1 and current["compactions"] == 0, current
            enqueue(queued, "b", "queued next")
            run(standalone, "standalone original")
            run(replacement, "replace original")
            enqueue(legacy, "c", "legacy original")
            enqueue(legacy, "e", "legacy queued next")
            run(unsafe, "uncertain tool")
            enqueue(unsafe, "d", "after uncertain recovery")
            cancelled = run(stopped, "explicit stop")
            enqueue(stopped, "f", "must stay queued after stop")
            wait(lambda: calls("standalone original") and calls("replace original") and
                calls("legacy original") and calls("explicit stop"),
                "The startup fixture did not enter every model call")
            busy, reply = request(port, "GET", "/api/v1" + standalone + "/recovery", timeout=5)
            assert busy == 409 and reply["error"]["code"] == "session_runtime_busy", reply
            wait(lambda: call("GET", "/approvals")["items"], "The process approval was not pending")
            call("DELETE", "/runs/" + cancelled["id"])
            def stopped_checkpoint():
                state = call("GET", "/runs/" + cancelled["id"])
                return state if state["terminal"] else None
            settled = wait(stopped_checkpoint, "Stop did not settle")
            assert settled["state"] == "cancelled" and settled["resume_required"] is True, settled

            old_pending = session("Saved queue without a desktop dispatcher")
            call("POST", old_pending + "/queue", {"id": "8" * 32, "text": "adopt old pending queue",
                 "first": False}, 201)
            assert not call("GET", old_pending + "/queue")["managed"]

            scheduled = session("Continue with held queue")
            interrupted = run(scheduled, "scheduled continue")
            wait(lambda: calls("scheduled continue") == 1, "The scheduled continuation fixture did not start")
            enqueue(scheduled, "1", "after scheduled continue")
            call("DELETE", "/runs/" + interrupted["id"])
            run_path = "/runs/" + interrupted["id"]
            wait(lambda: call("GET", run_path)["terminal"], "Stopped run did not release its runtime")
            # Reproduce a competing recovery inspection between the active
            # runtime check and the exclusive lock. No new prompt may pass it.
            with (directory(scheduled) / ".runtime.lock").open("r+b") as lock_file:
                if os.name == "nt":
                    import msvcrt
                    msvcrt.locking(lock_file.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.lockf(lock_file, fcntl.LOCK_EX | fcntl.LOCK_NB)
                accepted = call("POST", run_path + "/continue", expected=202)
                assert accepted["continue_pending"] and accepted["user_stopped"], accepted
                time.sleep(.55)
                pending = call("GET", run_path)
                assert pending["continue_pending"] and not pending["continue_blocked"], "Contention lost Continue"
                status, reply = request(port, "GET", "/api/v1" + scheduled + "/recovery")
                assert status == 409 and reply["error"]["code"] == "session_runtime_busy", reply
                assert calls("scheduled continue") == 1 and not calls("after scheduled continue")
            wait(lambda: calls("after scheduled continue") == 1, "The queue did not follow the stopped run's continuation")
            assert calls("scheduled continue") == 2

            persisted = session("Restore an accepted continuation")
            persisted_run = run(persisted, "persisted continue")
            wait(lambda: calls("persisted continue") == 1, "The persisted continuation fixture did not start")
            call("DELETE", "/runs/" + persisted_run["id"])
            marker = directory(persisted) / "run-restart"
            assert marker.read_text() == "s" + persisted_run["id"]
            for path in (queued, standalone, unsafe):
                assert (directory(path) / "run-restart").read_text().startswith("rrun-")

            first.kill()
            first.wait(timeout=5)
            gate.set()
            # Emulate restart after the accepted intent was saved and before
            # it was reserved by the dispatcher, using the same marker format.
            marker.write_text("c" + persisted_run["id"], encoding="utf-8")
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
            wait(lambda: calls("queued original") == 3 and calls("uncertain tool") == 2
                and calls("legacy original") == 2, "The service did not automatically resume the managed queues")
            assert not calls("queued next")
            assert calls("standalone original") == calls("explicit stop") == 1
            wait(lambda: calls("persisted continue") == 2, "The accepted continuation was lost across restart")
            wait(lambda: calls("adopt old pending queue") == 1, "The saved queue still needs a browser dispatcher")
            assert call("GET", old_pending + "/queue")["managed"]
            uncertain = [row["content"] for row in history["uncertain tool"][1]
                         if row.get("tool_call_id") == "pending-exec"]
            assert len(uncertain) == 1 and "not_retried" in uncertain[0]
            recovered = history["queued original"][2]
            read = [row for row in recovered if row.get("tool_call_id") == "saved-read"]
            assert len(read) == 1 and "saved result" in read[0]["content"]
            assert sum(row["role"] == "user" and row["content"] == "queued original" for row in recovered) == 1
            resume_gate.set()
            wait(lambda: calls("queued next") == 1, "The queue did not follow the resumed run")
            wait(lambda: calls("legacy queued next") == 1, "The old paused queue did not follow the resumed run")
            wait(lambda: all(row["terminal"] for row in call("GET", "/runs")["items"]), "Runs did not settle")
            assert not call("GET", queued + "/queue")["items"]
            recovery = call("GET", standalone + "/recovery")
            assert recovery["resume_required"] and not recovery["items"]
            stop_info = call("GET", stopped + "/recovery")
            assert not stop_info["service_interrupted"] and stop_info["user_stopped"]
            assert stop_info["resume_required"] and not stop_info["goal_owned"]
            if browser:
                continue_in_browser(browser, base, port, standalone)
                wait(lambda: calls("standalone original") == 2, "The composer button did not resume the task")
                continue_in_browser(browser, base, port, replacement, start_new=True)
                wait(lambda: calls("Start a new turn instead") == 1, "The composer did not send the new turn")
                assert calls("replace original") == 1
            else:
                accepted = call("POST", standalone + "/resume", {"recovery_token": recovery["recovery_token"],
                    "decisions": []}, 202)
                wait(lambda: call("GET", "/runs/" + accepted["id"])["terminal"], "Manual resume did not settle")
            assert calls("standalone original") == 2 and calls("explicit stop") == 1
            assert not calls("must stay queued after stop")
            wait(lambda: calls("after uncertain recovery") == 1, "The queue did not follow recovery")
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
    print("Packed startup recovery, preserved queue ordering, uncertain effect handling and composer resume: PASS")

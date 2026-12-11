"""Real packed Windows service CLI update through HTTP, with an isolated Home.

No SCM registration or elevation. Dedicated SCM restart additionally requires
an administrator test environment; this test covers the complete CLI path.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit
from manual_linux_products_qa import request
from test_api_runtime import free_port, request as raw_request
from test_packed_home_lease import request as session_request
from test_packed_queue_start_recovery import configure_model
from test_packed_restart_resume import wait

ROOT = Path(__file__).resolve().parents[1]


def run(host, package_root):
    if os.name != "nt":
        print("SKIP Windows packed server updater")
        return
    build = json.loads((ROOT / "app/release.json").read_text())["windows_server_build_id"]
    queries = []
    data = b""
    sha = ""
    calls = {}
    call_lock = threading.Lock()
    release = threading.Event()

    class Publisher(BaseHTTPRequestHandler):
        edition = "desktop"  # First response deliberately targets the wrong product.
        def log_message(self, *args):
            pass
        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            messages = payload["messages"]
            prompt = next(row["content"] for row in reversed(messages) if row["role"] == "user")
            with call_lock:
                requests = calls.setdefault(prompt, [])
                requests.append(messages)
                first = len(requests) == 1
            if first and prompt != "queued next":
                release.wait(60)
            message = {"role": "assistant", "content": "Task completed."}
            finish = "stop"
            if "Update fixture goal" in prompt and messages[-1]["role"] != "tool":
                message = {"role": "assistant", "content": None, "tool_calls": [{
                    "id": "goal-update", "type": "function", "function": {"name": "goal", "arguments": json.dumps({
                        "action": "update", "generation": 1, "evidence": "The goal resumed after installation.",
                        "result": "complete"})}}]}
                finish = "tool_calls"
            body = json.dumps({"id": "update-fixture", "model": payload["model"],
                "choices": [{"index": 0, "message": message, "finish_reason": finish}]}).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass
        def do_GET(self):
            if self.path.startswith("/update/version?"):
                queries.append(parse_qs(urlsplit(self.path).query))
                body = json.dumps(dict(platform="windows-x86_64", edition=self.edition,
                    build_id=build, sha256=sha, size=len(data), notes="Fixture", required=False,
                    url="/mdo/blob/" + sha)).encode()
            elif self.path == "/mdo/blob/" + sha:
                body = data
            elif self.path.startswith("/mdo/catalog"):
                body = b'{"revision":1,"notices":[],"toolpacks":[]}'
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    publisher = ThreadingHTTPServer(("127.0.0.1", 0), Publisher)
    threading.Thread(target=publisher.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory(prefix="server-update-", dir=ROOT / ".build") as raw:
        base = Path(raw)
        package = base / "package"
        shutil.copytree(package_root, package)
        unity = package / "generated/mdo_unity.c"
        text = unity.read_text(encoding="utf-8")
        assert f"MDO_BUILD_ID {build}u" in text and "#define MDO_UPDATE_PUBLIC_KEY_HEX" not in text
        defines=f'#define MDO_UPDATE_ORIGIN "http://127.0.0.1:{publisher.server_port}"\n'
        defines+='#define MDO_DISTRIBUTION_HOST "127.0.0.1"\n#define MDO_DISTRIBUTION_SECURE false\n'
        defines+=f'#define MDO_DISTRIBUTION_PORT {publisher.server_port}\n'
        unity.write_text(defines + text, encoding="utf-8")
        candidate = base / "candidate.exe"
        subprocess.run([str(host), "pack", str(package), "-o", str(candidate)], check=True)
        data = candidate.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        before_build = build - 8
        unity.write_text(defines + text.replace(f"MDO_BUILD_ID {build}u", f"MDO_BUILD_ID {before_build}u"), encoding="utf-8")
        installer = package / "update/install.ps1"
        parameter, script = installer.read_text(encoding="utf-8").split("\n", 1)
        assert parameter.startswith("param(")
        installer.write_text(parameter + "\n" +
            "if(Test-Path -LiteralPath (Join-Path (Split-Path -LiteralPath $Parameters) 'fixture-refuse')) { exit 1 }\n" +
            script, encoding="utf-8")
        target = base / "probe.exe"
        subprocess.run([str(host), "pack", str(package), "-o", str(target)], check=True)
        old = target.read_bytes()
        port = free_port()
        home = base / "mdo-home"
        log = (base / "run.log").open("wb")
        process = subprocess.Popen([str(target), "--port", str(port), "--", "--home", str(home)],
            cwd=base, env=dict(os.environ, MDO_QUEUE_FIXTURE_KEY="fixture-only"),
            stdout=log, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW)

        def poll(predicate, timeout=35):
            deadline = time.monotonic() + timeout
            last = None
            while time.monotonic() < deadline:
                try:
                    status, headers, body = request(port, "GET", "/api/v1/update")
                    last = body
                    if status == 200 and predicate(body["data"]):
                        return headers, body["data"]
                except (OSError, ValueError, KeyError):
                    pass
                time.sleep(.15)
            raise AssertionError((last, (base / "run.log").read_text(errors="replace")[-2000:]))

        def call(method, path, body=None, expected=200):
            status, reply = session_request(port, method, "/api/v1" + path, body, timeout=15)
            assert status == expected, (method, path, status, reply)
            return reply["data"]

        def create_session(title):
            session = call("POST", "/sessions", {"project_id": "default", "title": title,
                "model_id": "queue-fixture", "protocol": "openai-chat-completions",
                "reasoning_effort": "none", "permission_profile": "balanced"}, 201)
            return "/projects/default/sessions/" + session["id"]

        def start_task(prompt):
            path = create_session(prompt)
            return path, call("POST", path + "/runs", {"prompt": prompt}, 202)["id"]

        def seen(prompt):
            with call_lock:
                return len(calls.get(prompt, ()))

        def install():
            status, _, reply = request(port, "POST", "/api/v1/update/install", {}, token)
            if status == 409 and reply.get("error", {}).get("code") == "write_admission_busy":
                return False
            assert status == 202, (status, reply)
            return True

        try:
            poll(lambda s: s["enabled"] and not s["busy"] and s["status"] == "error")
            assert target.read_bytes() == old, "Wrong edition was accepted"
            Publisher.edition = "server"
            _, headers, _ = request(port, "GET", "/api/v1/bootstrap")
            token = next(v for k,v in headers.items() if k.lower() == "x-mdo-write-token")
            assert request(port, "POST", "/api/v1/update", {}, token)[0] == 200
            poll(lambda s: s["available"] and not s["busy"])
            assert queries[-1]["edition"] == ["server"] and queries[-1]["build_id"] == [str(before_build)]
            assert request(port, "POST", "/api/v1/update/download", {}, token)[0] == 200
            poll(lambda s: s["ready"] and not s["busy"])
            configure_model(port, f"http://127.0.0.1:{publisher.server_port}/v1")
            start_task("installer refusal")
            wait(lambda: seen("installer refusal") == 1, "Refusal fixture did not start")
            refusal = home / "data/update/fixture-refuse"
            refusal.touch()
            wait(install, "Installation could not acquire write admission", seconds=2)
            poll(lambda s: s["ready"] and not s["busy"] and "Cannot start installer" in s["message"])
            wait(lambda: seen("installer refusal") == 2, "An installer failure stranded the task")
            assert process.poll() is None and target.read_bytes() == old
            refusal.unlink()
            start_task("ordinary original")
            queued, _ = start_task("queued original")
            _, stopped = start_task("explicitly stopped")
            goal_path = create_session("Update fixture goal") + "/goal"
            status, headers, _ = raw_request(port, "GET", "/api/v1" + goal_path)
            assert status == 200
            status, _, reply = raw_request(port, "PUT", "/api/v1" + goal_path,
                headers={"If-Match": headers["etag"], "Content-Type": "application/json"},
                body=b'{"action":"create","objective":"Update fixture goal"}')
            assert status == 200, reply
            def goal_started():
                with call_lock:
                    return any("Update fixture goal" in prompt for prompt in calls)
            wait(lambda: all(seen(prompt) == 1 for prompt in ("ordinary original", "queued original", "explicitly stopped")),
                 "Model requests did not start before installation")
            wait(goal_started, "Goal did not start before installation")
            call("POST", queued + "/queue", {"id": "a" * 32, "text": "queued next", "managed": True, "first": False}, 201)
            call("DELETE", "/runs/" + stopped)
            wait(lambda: call("GET", "/runs/" + stopped)["terminal"], "Explicit stop did not settle")
            assert seen("queued next") == 0
            wait(install, "Installation could not acquire write admission", seconds=2)
            process.wait(timeout=35)
            result_path = home / "data/update/install-result.json"
            deadline = time.monotonic() + 35
            while not result_path.exists():
                assert time.monotonic() < deadline, "Installer did not finish"
                time.sleep(.15)
            result = json.loads(result_path.read_text())
            assert result["status"] == "success", result
            assert target.read_bytes() == data and (home / "data/update/old.exe").read_bytes() == old
            # Same nondefault port and Home after replacement prove native args survive.
            poll(lambda s: s["enabled"] and s["edition"] == "server")
            wait(lambda: seen("ordinary original") == seen("queued original") == seen("queued next") + 1 == 2,
                 "The installed service did not resume the ordinary conversation and queue")
            wait(lambda: call("GET", goal_path)["status"] == "complete", "Goal did not resume after installation")
            assert seen("explicitly stopped") == 1
            for prompt in ("ordinary original", "queued original"):
                messages = calls[prompt][1]
                assert sum(row["role"] == "user" and row["content"] == prompt for row in messages) == 1
            print("PASS packed Windows server: reject desktop manifest, download, replace, backup, restart, preserve port/Home")
            print("PASS installer refusal resumes work in the old process")
            print("PASS update suspends and resumes ordinary, queued and Goal turns, preserves ordering and explicit Stop")
        finally:
            release.set()
            if process.poll() is None:
                process.terminate()
                process.wait(10)
            # Only the restarted executable owned by this temporary fixture.
            script = "$target='" + str(target).replace("'", "''") + "'; Get-CimInstance Win32_Process | Where-Object {$_.ExecutablePath -eq $target} | ForEach-Object {Stop-Process -Id $_.ProcessId -Force}"
            subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script], check=True,
                creationflags=subprocess.CREATE_NO_WINDOW)
            log.close()
    publisher.shutdown()
    publisher.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/windows-server-glibc/xs.exe")
    parser.add_argument("--package", type=Path, default=ROOT / ".build/packages/windows-server-glibc")
    args = parser.parse_args()
    run(args.host.resolve(), args.package.resolve())

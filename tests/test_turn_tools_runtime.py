"""Drive real tool hooks through an offline chat-completions endpoint, without Git."""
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

from test_api_runtime import ROOT, free_port, request, wait_ready, write_site
from test_packed_queue_start_recovery import configure_model


def check(host, folder, stress):
    port = free_port()
    config = write_site(folder, port)
    workspace = folder / "plain"
    workspace.mkdir()
    original = workspace / "dirty.txt"
    original.write_bytes(b"unsaved baseline\n")
    other = workspace / "unrelated.txt"
    other.write_bytes(b"unrelated\n")
    calls, results = [], []

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            current = payload["messages"][-1]
            if current["role"] == "tool":
                results.append(current["content"])
            message = {"role": "assistant", "content": "Done."}
            if calls:
                name, arguments = calls.pop(0)
                message.update(content=None, tool_calls=[{
                    "id": f"call_{len(results)}", "type": "function",
                    "function": {"name": name, "arguments": json.dumps(arguments)},
                }])
            else:
                # A concurrent editor must not show up on a direct-only turn.
                other.write_bytes(f"concurrent {len(results)}\n".encode())
            data = json.dumps({"id": "turn-test", "object": "chat.completion",
                "choices": [{"index": 0, "message": message,
                             "finish_reason": "tool_calls" if "tool_calls" in message else "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    def api(method, path, body=None):
        status, _, response = request(port, method, "/api/v1" + path,
            headers={"Content-Type": "application/json"},
            body=json.dumps(body).encode() if body else None)
        assert 200 <= status < 300, (status, response[:800])
        return json.loads(response)["data"]

    home = folder / "home"
    peer = ThreadingHTTPServer(("127.0.0.1", 0), Model)
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    with (folder / "runtime.log").open("wb") as log:
        process = subprocess.Popen([str(host), str(config)], cwd=folder,
            env=dict(os.environ, MDO_HOME=str(home), USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="fixture",
                     PATH=str(folder)), stdout=log, stderr=log,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    try:
        wait_ready(port, process)
        configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1/chat/completions")
        api("POST", "/projects", dict(id="plain", name="Plain", workspace_root=str(workspace),
                                     default_model_id="queue-fixture"))
        sid = api("POST", "/sessions", dict(project_id="plain", title="Review", model_id="queue-fixture",
            reasoning_effort="none", permission_profile="full-access"))["id"]
        project = "plain"
        receipts = home / "workbench-baselines/plain/sessions" / sid / "turns"

        def run(*actions):
            seen = set(receipts.glob("*.json"))
            calls.extend(actions)
            api("POST", f"/projects/{project}/sessions/{sid}/queue",
                dict(id=f"{len(seen)+1:032x}", text="Test tools", first=False, managed=True))
            deadline = time.monotonic() + 25
            while time.monotonic() < deadline:
                paths = set(receipts.glob("*.json")) - seen
                if paths:
                    assert not calls, (calls, results)
                    return json.loads(paths.pop().read_text(encoding="utf-8"))
                time.sleep(.1)
            raise AssertionError((calls, results, (folder / "runtime.log").read_bytes()[-800:]))

        def write(path, content):
            return "write", dict(path=str(path), content=content, mode="overwrite")

        first = run(write("dirty.txt", "intermediate\n"),
                    ("edit", dict(path="dirty.txt", edits=[dict(old_text="intermediate", new_text="final")])),
                    write("added.txt", "new\n"))
        files = {f["path"]: f for f in first["files"]}
        assert set(files) == {"dirty.txt", "added.txt"}, (first, results)
        assert all(f["source"] == "tool" for f in files.values()), (files, results)
        assert files["dirty.txt"]["edits"] == 2 and all(f.get("patch") for f in files.values())
        assert first["additions"] == 2 and first["deletions"] == 1
        assert not run(write("added.txt", "changed\n"), write("added.txt", "new\n"))["files"]
        assert not run(("read", dict(path="added.txt")))["files"]
        script = ("from pathlib import Path; Path('added.txt').unlink(); "
                  "Path('binary.dat').write_bytes(bytes([0,1,2])); Path('dirty.txt').write_bytes(b'shell\\n')")
        mixed = run(write("dirty.txt", "before command\n"), ("exec", dict(argv=[sys.executable, "-c", script])))
        files = {f["path"]: f for f in mixed["files"]}
        assert files.get("binary.dat", {}).get("binary"), (files, results)
        assert files["added.txt"]["status"] == "D" and files["added.txt"]["source"] == "workspace"
        assert files["unrelated.txt"]["source"] == "workspace"
        assert files["dirty.txt"]["source"] == "workspace" and files["dirty.txt"]["mixed"]
        review = api("POST", "/application/call", dict(method="changes.list",
            params=dict(scope="turn", turn=mixed["turn"]), context=dict(project="plain", session=sid)))
        assert not review.get("undo_count") and all(not f.get("undoable") for f in review["files"])

        def diff(review):
            response = api("POST", "/application/call", dict(method="changes.diff",
                params=dict(scope="turn", turn=review["turn"], path="dirty.txt", revision=review["revision"]),
                context=dict(project="plain", session=sid)))
            return [row["text"] for row in response["rows"] if row["text"].startswith(("+", "-"))]

        final = "final" + ("\r" if os.name == "nt" else "")
        assert diff(first) == ["-unsaved baseline", "+" + final], (diff(first), results)
        assert diff(mixed) == ["-" + final, "+shell"], (diff(mixed), results)
        outside = folder / "outside.txt"
        external = run(write(outside, "external\n"))
        assert len(external["files"]) == 1 and external["files"][0]["external"], (external, results)
        assert external["files"][0]["path"].endswith("/outside.txt")
        assert str(outside) not in external["files"][0]["path"]
        def file_action(space, path, action="inspect", expected=200, **params):
            body = dict(method="files.action", context=dict(project=project, session=sid),
                        params=dict(space=space, path=str(path), action=action, **params))
            status, _, reply = request(port, "POST", "/api/v1/application/call",
                headers={"Content-Type": "application/json"}, body=json.dumps(body).encode())
            assert status == expected, (status, reply[:600])
            return json.loads(reply)["data" if status == 200 else "error"]

        alias = external["files"][0]["path"]
        assert Path(file_action("external", alias)["path"]) == outside
        file_action("external", alias + "x", expected=404)
        file_action("conversation", alias, expected=404)
        assert Path(file_action("conversation", "dirty.txt")["path"]) == workspace / "dirty.txt"
        assert Path(file_action("conversation", str(outside))["path"]) == outside
        assert not file_action("native", workspace / "missing.txt")["exists"]
        file_action("native", "https://example.invalid/test", expected=400 if os.name == "nt" else 404)
        dangerous = workspace / "试验 & empty.EXE"
        dangerous.write_bytes(b"")
        info = file_action("native", dangerous)
        assert info["exists"] and info["confirm_required"] and Path(info["path"]) == dangerous
        assert file_action("native", dangerous, "open", 409)["code"] == "file_open_confirmation"
        assert file_action("native", dangerous, "edit", 409, revision="old")["code"] == "file_reference_changed"
        dangerous.unlink()
        print("PASS file inspection, session-private aliases, executable confirmation and stale edit rejection")
        nested = workspace / "src"
        nested.mkdir()
        target = nested / "target.txt"
        target.write_bytes(b"baseline\n")
        if stress:
            # Fill the general inventory budget before reaching src/target.txt.
            for i in range(52):
                (workspace / f"cache-{i}.txt").write_bytes(b"line" * 262144)
            for i in range(2000):
                (nested / f"source-{i}.txt").write_bytes(b"small\n")
        started = time.monotonic()
        late = run(("exec", dict(argv=[sys.executable, "-c", "print(1)"])),
                   write(target, "edited\n"))
        changed = next(f for f in late["files"] if f["path"] == "src/target.txt")
        assert changed["stats_available"] and changed["deletions"] == 1, (changed, late["partial"])
        print(f"PASS direct edit after command in {time.monotonic()-started:.2f}s")
        if stress:
            replaced = run(("exec", dict(argv=[sys.executable, "-c",
                "from pathlib import Path; Path('src/target.txt').write_bytes(b'intermediate edit')"])),
                write(target, "last edit\n"))
            changed = next(f for f in replaced["files"] if f["path"] == "src/target.txt")
            assert changed["before_size"] == len("edited" + os.linesep) and changed["notice"] == "limit", changed
        sid = api("POST", "/sessions", dict(project_id="default", title="Default", model_id="queue-fixture",
            reasoning_effort="none", permission_profile="full-access"))["id"]
        project = "default"
        file_action("external", alias, expected=404)
        receipts = home / "workbench-baselines/default/sessions" / sid / "turns"
        default = run(write("empty.txt", ""))
        assert len(default["files"]) == 1 and default["files"][0]["path"] == "empty.txt", (default, results)
        assert default["files"][0]["stats_available"] and default["files"][0]["status"] == "A"
        project = "plain"
        sid = api("POST", "/sessions", dict(project_id=project, title="Restricted", model_id="queue-fixture",
            reasoning_effort="none", permission_profile="balanced"))["id"]
        assert file_action("conversation", "dirty.txt")["exists"]
        file_action("conversation", outside, expected=404)
        file_action("conversation", "../outside.txt", expected=404)
        file_action("conversation", r"\\server\share\file.txt", expected=400)
        file_action("conversation", "dirty.txt\n", expected=400)
        file_action("external", alias, expected=404)
        assert not (workspace / ".git").exists()
        print("PASS direct edit, repeat/revert, read only, command, mixed origins, binary, immutable review")
    finally:
        process.terminate()
        process.wait(timeout=10)
        peer.shutdown()
        peer.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    parser.add_argument("--stress", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT / ".build", prefix="turn-tools-") as raw:
        check(options.host.resolve(), Path(raw), options.stress)

"""Observe what the default role actually sends to a scripted loopback model."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import tempfile
import threading
import time
import uuid

from test_api_runtime import session_events
from test_interrupt_runtime import free_port, request, start_host, stop_host
from test_packed_compaction_recovery import CODING_SUMMARY
from test_packed_home_lease import release_packed_copies, site as packed_site, start, stop, wait_bootstrap
from test_responses_followup_runtime import setup_provider
from test_tool_failure_diagnostics_runtime import call, read

ROOT = Path(__file__).resolve().parents[1]
GLOBAL = "@memory-global/MEMORY.md"
PROJECT = "@memory-project/MEMORY.md"
TOPIC = "@memory-global/topic.md"
OTHER = "@memory-project/topic.md"
REUSED = "Memory unchanged"


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests += 1
        if "Create a precise continuation summary" in json.dumps(payload):
            self.server.summaries += 1
            self.respond("compact", [{"type": "message", "content": [
                {"type": "output_text", "text": CODING_SUMMARY}]}])
            return
        items = payload["input"]
        system = json.dumps([payload.get("instructions", "")] +
                            [m for m in items if m.get("role") in ("system", "developer")])
        results = [m["output"] for m in items if m.get("type") == "function_call_output"]
        seen = self.server.seen
        step = len(seen)
        seen.append((system, results))
        output = [{"type": "message", "content": [{"type": "output_text", "text": "Done"}]}]
        if step < len(self.server.steps):
            action = self.server.steps[step]
            if callable(action):
                action = action()
            name, args = action
            output = [call(name, args, f"{self.server.case}-{step}")]
        self.respond(f"{self.server.case}-{step}", output)

    def respond(self, label, output):
        data = json.dumps(dict(id=f"fixture-{label}", model=self.server.model,
                               status="completed", output=output,
                               usage=dict(input_tokens=40, output_tokens=20, total_tokens=60))).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def run(port, peer, work, case, steps, sid=None):
    peer.case, peer.steps, peer.seen = case, steps, []
    if not sid:
        status, body = request(port, "POST", "/api/v1/sessions", dict(
            project_id="default", title=case, agent_id="mdo.default", model_id=peer.model,
            workspace_root=str(work), permission_profile="full-access", max_output_tokens=1024,
            protocol="openai-responses"))
        assert status == 201, status
        sid = body["data"]["id"]
    path = f"projects/default/sessions/{sid}"
    status, body = request(port, "POST", "/api/v1/" + path + "/runs", {"prompt": case})
    assert status == 202, status
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        task = read(port, "runs/" + body["data"]["id"])
        if task["terminal"]:
            break
        time.sleep(.05)
    assert task["state"] == "succeeded", (case, task["state"])
    assert len(peer.seen) == len(steps) + 1, (case, len(peer.seen))
    for system, _ in peer.seen:
        assert system.count(GLOBAL) == system.count(PROJECT) == 1, case
        assert "Read the global index with" not in system and "Read the index and relevant" not in system
    return sid, peer.seen


def check(port, peer, work, glob, project):
    def get(path, **options):
        return "read", dict(path=path, **options)

    def replace_index():
        # Only the identity and/or change time can distinguish these equal-sized files.
        before = glob.stat()
        candidate = glob.with_suffix(".new")
        candidate.write_bytes(glob.read_bytes().replace(b"GLOBAL_ONE", b"GLOBAL_TWO"))
        os.utime(candidate, ns=(before.st_atime_ns, before.st_mtime_ns))
        candidate.replace(glob)
        return get("a.c")

    def replace_topic():
        (glob.parent / "topic.md").write_bytes(b"FACT_TWO")
        return get(TOPIC)

    steps = [
        get(GLOBAL), get(PROJECT), get("a.c"), get(GLOBAL), get(PROJECT), get("missing.c"),
        get(TOPIC), get(OTHER), get(TOPIC), get(TOPIC, refresh=True), replace_topic,
        replace_index, get(GLOBAL), get(PROJECT),
        ("write", dict(path=PROJECT, content="# Memory\n- [PROJECT_TWO](topic.md)\n")),
        get(PROJECT),
    ]
    sid, seen = run(port, peer, work, "indexes", steps)
    first = seen[0][0]
    assert first.count("[complete]") == 2 and TOPIC in first and OTHER in first
    for n, (system, _) in enumerate(seen):
        assert ("GLOBAL_ONE" in system) == (n < 12) and ("GLOBAL_TWO" in system) == (n >= 12), n
        assert ("PROJECT_ONE" in system) == (n < 15) and ("PROJECT_TWO" in system) == (n >= 15), n
    replies = seen[-1][1]
    assert len(replies) == len(steps)
    assert [i for i, text in enumerate(replies) if REUSED in text] == [3, 4, 8, 13]
    assert "not_found" in replies[5] and "Memory recovery:" not in replies[5]
    assert "FACT_ONE" in replies[6] and "LOCAL_ONE" in replies[7]
    assert "FACT_ONE" in replies[9] and "FACT_TWO" in replies[10]
    assert "GLOBAL_TWO" in replies[12] and "PROJECT_TWO" in replies[-1]
    events = session_events(port, f"/api/v1/projects/default/sessions/{sid}")
    done = [v for v in events if v.get("kind") == "tool_done"]
    assert len(done) == len(steps) and "GLOBAL_ONE" in done[3]["text"] and "FACT_ONE" in done[8]["text"]
    assert sum(not v["success"] for v in done) == 1

    # A new run on the same session retains only the current system indexes.
    _, again = run(port, peer, work, "next", [], sid)
    assert "GLOBAL_TWO" in again[0][0] and "PROJECT_TWO" in again[0][0]
    assert "GLOBAL_ONE" not in again[0][0] and "PROJECT_ONE" not in again[0][0]
    # Force real compaction after several subsequent turns. The old topic
    # result must disappear from the view, not from durable event history.
    for n in range(3):
        run(port, peer, work, f"history-{n}", [], sid)
    status, command = request(port, "POST", "/api/v1/command-invocations?project=default", dict(
        invocation_id="cmd-" + uuid.uuid4().hex, command_id="compact", session_id=sid))
    assert status == 202, status
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline:
        result = read(port, "command-invocations/" + command["data"]["id"])
        if result["terminal"]:
            break
        time.sleep(.05)
    assert result["state"] == "succeeded" and peer.summaries, (result["state"], peer.summaries)
    _, restored = run(port, peer, work, "restored", [get(OTHER)], sid)
    assert "LOCAL_ONE" not in json.dumps(restored[0][1])
    assert "LOCAL_ONE" in restored[1][1][-1] and REUSED not in restored[1][1][-1]
    assert "PROJECT_TWO" in restored[0][0] and "GLOBAL_TWO" in restored[0][0]
    glob.write_bytes(b"".join(f"LINE_{i:03d}\n".encode() for i in range(1, 121)))
    _, pages = run(port, peer, work, "partial", [get(GLOBAL, offset=900)])
    assert "LINE_100" in pages[0][0] and "LINE_101" not in pages[0][0]
    assert "[partial next_offset=900]" in pages[0][0] and "LINE_101" in pages[1][1][-1]
    glob.write_bytes(b"")
    project.write_bytes(b"# Memory\n\n")
    _, empty = run(port, peer, work, "empty", [])
    assert empty[0][0].count("[empty]") == 2 and "next_offset=" not in empty[0][0]
    print(f"PASS memory recall: {peer.requests} loopback requests, 4 reused reads, explicit refresh, "
          "external replacement, tool write, history, compaction, pagination and empty indexes")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    runtime = parser.add_mutually_exclusive_group(required=True)
    runtime.add_argument("--host", type=Path)
    runtime.add_argument("--packed", type=Path)
    args = parser.parse_args()
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".build", prefix="memory-recall-") as tmp:
        base = Path(tmp)
        site, work, home = base / "site", base / "work", base / "home"
        work.mkdir()
        (work / "a.c").write_bytes(b"int a;")
        glob = home / "memory/global/MEMORY.md"
        project = home / "memory/projects/default/MEMORY.md"
        for file, marker, topic in [(glob, "GLOBAL_ONE", b"FACT_ONE"), (project, "PROJECT_ONE", b"LOCAL_ONE")]:
            file.parent.mkdir(parents=True)
            file.write_bytes(f"# Memory\n- [{marker}](topic.md)\n".encode())
            (file.parent / "topic.md").write_bytes(topic)
        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
            peer.requests = peer.summaries = 0
            threading.Thread(target=peer.serve_forever, daemon=True).start()
            env = dict(os.environ, USERPROFILE=str(base), HOME=str(base), USE_WEBVIEW="0")
            process = None
            try:
                if args.packed:
                    site, port = packed_site(base, "site", args.packed.resolve())
                    process = start(site, args.packed, home, env)
                    _, bootstrap = wait_bootstrap(process, port, site / "packed.log")
                    assert bootstrap["data"]["ready"]
                    setup_provider(port, peer.server_port)
                    peer.model = "fixture-followup"
                else:
                    shutil.copytree(ROOT / "app", site)
                    port, config = free_port(), site / "xs.json"
                    config.write_text(json.dumps({"services": [{"enabled": True, "class": "http",
                        "name": "probe", "ip": "127.0.0.1", "port": port, "host_default": {"enabled": True,
                        "name": "mdo", "path": "web", "devlang": "c", "devfile": "generated/mdo_unity.c"}}]}),
                        encoding="utf-8")
                    env.update(MDO_ORNITH_RESPONSES_URL=f"http://127.0.0.1:{peer.server_port}/v1",
                               MDO_ORNITH_API_KEY="offline-fixture")
                    process = start_host(args.host.resolve(), config, home, env, base / "xs.log", port)
                    peer.model = "ornith-1.5-35b"
                check(port, peer, work, glob, project)
            finally:
                if args.packed and process:
                    stop(process)
                    release_packed_copies(site / args.packed.name)
                else:
                    stop_host(process)
                peer.shutdown()


if __name__ == "__main__":
    main()

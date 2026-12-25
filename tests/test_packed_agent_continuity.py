"""Compare a clean mdo pack and the canonical xwork probe on the same loopback task."""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import json
import os
from pathlib import Path
import re
import tempfile
import threading
import time
import uuid

from mcp_template_fixture import template
from model_fixture import conversation_catalog
from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap, release_packed_copies
from test_responses_followup_runtime import api, terminal

PROTOCOL = dict(responses="openai-responses", chat="openai-chat-completions", messages="anthropic-messages")
PROMPT = "Inspect the seed and run the isolated test."
SUMMARY = """## Goal
Finish the isolated build check. Inspect the captured standard output by range.
## Constraints & Preferences
Preserve the original seed, never run the build again and use the immutable stream.
## Progress
The original file was read, a command exited with code 7 and fourteen history pages were reviewed.
## Key Decisions
The working copy has changed. It no longer contains the original evidence.
## Next Steps
Recheck byte offset 65536, then consult the build assistant for an independent check.
## Critical Context
COMPACTED_BUILD_FIXTURE. The original command reported diagnostic. Captured output is at {path}.
"""


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        probe = self.server.probe
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path == "/mcp":
                reply = probe.rpc(request)
            elif probe.held is None and len(probe.requests) == 1:
                probe.held = request
                probe.waiting.set()
                assert probe.exited.wait(20)
                return
            else:
                reply = probe.answer(request)
            data = json.dumps(reply).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except Exception as error:
            probe.failure = error
            self.send_error(400)

    def do_DELETE(self):
        self.send_response(204)
        self.end_headers()


class Probe:
    def __init__(self, fixture, protocol, root):
        self.fx, self.protocol = fixture, protocol
        self.script = fixture.Scenario(protocol, root)
        self.requests = self.script.requests
        self.failure = self.held = None
        self.waiting, self.exited = threading.Event(), threading.Event()
        self.children, self.reports = [], []
        self.parent_done = threading.Event()
        self.summaries = self.executions = self.revoked = 0
        self.connection = self.wire = None

    def rpc(self, request):
        method = request["method"]
        result = {}
        if method == "initialize":
            result = dict(protocolVersion="2025-11-25", serverInfo=dict(name="suite", version="1"),
                          capabilities=dict(tools={}))
        elif method == "tools/list":
            result = dict(tools=[dict(name="inspect", description="Get local build evidence",
                                      inputSchema=dict(type="object", properties={}))])
        elif method == "tools/call":
            assert request["params"]["name"] == "inspect"
            self.executions += 1
            result = dict(content=[dict(type="text", text="MCP_VERIFIED_17")])
        return dict(jsonrpc="2.0", id=request.get("id"), result=result)

    def answer(self, request):
        phase = self.script.phase
        if phase == "summary":
            self.summaries += 1
            assert "original-seed" in json.dumps(request)
            return self.fx.response(self.protocol, 50, text=SUMMARY.format(path=self.script.locator))
        if phase == "extensions":
            return self.extensions(request)
        if phase == "disabled":
            self.revoked += 1
            assert self.wire not in json.dumps(request["tools"])
            calls = [("denied", self.wire, {})] if self.revoked == 1 else []
            if not calls:
                assert "status: error" in self.fx.payloads(self.protocol, request)["denied"]
            return self.fx.response(self.protocol, 70 + self.revoked, calls)
        self.requests.append(request)
        return self.script.answer(request)

    def extensions(self, request):
        raw = json.dumps(request)
        visible = self.fx.payloads(self.protocol, request)
        calls = []
        if "You are the general-purpose assistant working on a task delegated" in raw:
            self.children.append(request)
            assert "CHILD_INSPECT" in raw and "PARENT_ONLY" not in raw and "MCP_VERIFIED_17" not in raw
            assert self.parent_done.wait(8)
            if len(self.children) == 1:
                calls = [("child-verify", "read", dict(path="seed.txt"))]
            else:
                assert len(self.children) == 2 and "modified-seed" in visible["child-verify"]
            return self.fx.response(self.protocol, 80 + len(self.children), calls, text="CHILD_CONFIRMED")
        self.reports.append(request)
        n = len(self.reports)
        if n == 1:
            assert self.connection in raw
            calls = [("guide", "skill", dict(name="probe-skill", arguments="alpha"))]
        elif n == 2:
            assert "Inspect build alpha" in visible["guide"], visible["guide"][:350]
            calls = [("load-build", "load", dict(server=self.connection, tool="inspect"))]
        elif n == 3:
            result = visible["load-build"]
            name = re.search(r"loaded=([\w-]+)", result)
            assert name, result[:350]
            self.wire = name[1]
            assert self.wire in json.dumps(request["tools"])
            calls = [("build", self.wire, {})]
        elif n == 4:
            assert "MCP_VERIFIED_17" in visible["build"], visible["build"][:350]
            calls = [("delegate", "agent", dict(name="subagent.general", prompt="CHILD_INSPECT",
                                                 background=True))]
        elif n == 5:
            assert "task_id" in visible["delegate"], visible["delegate"][:350]
            self.parent_done.set()
        else:
            assert n == 6 and raw.count("CHILD_CONFIRMED") == 1 and "state=succeeded" in raw, raw[-450:]
        return self.fx.response(self.protocol, 60 + n, calls)


def install(port, server):
    endpoint = f"http://127.0.0.1:{server.server_port}/mcp"
    recipe = template("suite")
    recipe["inputs"] = [dict(id="endpoint", type="text", label="Endpoint", description="Local fixture",
                             required=True, secret=False, default=endpoint)]
    recipe["variants"][0]["config"]["transport"]["endpoint"] = dict(input="endpoint")
    instructions = "---\nname: probe-skill\ndescription: Inspect the build\narguments: [target]\n---\nInspect build $target"
    for kind, alias, ref, entry, content in [
        ("skills", "probe-skill", "skill:qa.probe", "SKILL.md", instructions),
        ("mcp", "suite", "mcp:qa.suite", "mcp.json", json.dumps(recipe)),
    ]:
        url = f"/api/v1/extensions/{kind}/{alias}"
        manifest = dict(kind=kind, id=ref, name=alias, alias=alias, entry=entry, platforms=["any"])
        api(port, "PUT", url, dict(manifest=manifest, trust_code=True, expected_revision="",
                                   edits=[dict(path=entry, text=content)]))
        row, _ = api(port, "GET", url)
        if not row["effective_enabled"]:
            api(port, "POST", url+"/enabled", dict(enabled=True, expected_revision=row["revision"]))
    end = time.monotonic() + 12
    while time.monotonic() < end:
        row, _ = api(port, "GET", url)
        if row["state"] == "ready":
            connections, _ = api(port, "GET", "/api/v1/mcp/connections")
            assert len(connections) == 1, type(connections)
            return connections[0]["id"]
        time.sleep(.1)
    raise AssertionError((row["state"], row["error_code"]))


def compact(port, sid):
    job, _ = api(port, "POST", "/api/v1/command-invocations?project=default",
                 dict(invocation_id="cmd-"+uuid.uuid4().hex, command_id="compact", session_id=sid))
    deadline = time.monotonic() + 16
    while time.monotonic() < deadline:
        result, _ = api(port, "GET", "/api/v1/command-invocations/"+job["id"])
        if result["terminal"]:
            assert result["state"] == "succeeded", result
            return
        time.sleep(.05)
    raise AssertionError("compact command did not finish")


def seed(home, endpoint, profile, fx):
    (home/"config").mkdir(parents=True)
    fx.init_workspace(home/"workspace")
    catalog = conversation_catalog()
    catalog["providers"][0]["endpoints"] = dict(chat_completions=endpoint+"/chat/completions",
        responses=endpoint+"/responses", anthropic_messages=endpoint+"/messages")
    model = catalog["items"][0]
    model["wire_model"] = "fixture-local"
    model["capabilities"].append("reasoning-replay")
    model["default_protocol"] = profile
    model["window"].update(context_tokens=131072, max_input_tokens=130000,
                           max_output_tokens=8192, output_reserve_tokens=2048)
    (home/"config/models.json").write_text(json.dumps(dict(schema_version=1, patch=catalog)), encoding="utf8")
    return model["id"]


def invocations(request, locator):
    calls = []
    for item in request.get("input", request.get("messages")):
        if item.get("type") == "function_call":
            calls.append((item["call_id"], item["name"], json.loads(item["arguments"])))
        for call in item.get("tool_calls", []):
            tool = call["function"]
            calls.append((call["id"], tool["name"], json.loads(tool["arguments"])))
        if isinstance(item.get("content"), list):
            calls.extend((part["id"], part["name"], part["input"]) for part in item["content"]
                         if part.get("type") == "tool_use")
    normalized = []
    for cid, name, args in calls:
        if cid == "range-a":
            assert args["path"] == locator
            args = dict(args, path="<captured stdout>")
        normalized.append((cid, name, args))
    return normalized


def capture(results):
    text = results["exec-first"]
    obj = json.loads(text[text.index("{"):])
    assert obj["exit_code"] == 7 and "diagnostic" in text
    assert len(text.encode()) <= 6144
    return obj["stdout"]["path"]


def compare(fx, protocol, native, packed):
    """Compare model-visible task data. Product instructions and catalogs differ."""
    key = "input" if protocol == "responses" else "messages"
    assert len(packed) == 18
    fx.assert_prefix(protocol, packed)
    for pos, (expected, actual) in enumerate(zip(native, packed)):
        assert json.dumps(actual[key]).count(PROMPT) == 1
        left, right = [fx.payloads(protocol, q) for q in (expected, actual)]
        assert list(left) == list(right), (pos, list(left), list(right))
        if not pos:
            continue
        fx.check_native(protocol, actual)
        original, product = capture(left), capture(right)
        calls = invocations(expected, original)
        assert calls == invocations(actual, product)
        assert [cid for cid, _, _ in calls] == list(right)
        assert fx.MARK not in left["exec-first"] and fx.MARK not in right["exec-first"]
        for cid in left:
            # Process IDs, timings and paths belong to each execution.
            if cid == "range-a":
                assert original in left[cid] and product in right[cid]
                assert left[cid].replace(original, "<stdout>") == right[cid].replace(product, "<stdout>")
            elif cid != "exec-first":
                assert left[cid] == right[cid], (pos, cid)


def exercise(packed, base, server, probe, native):
    directory, port = site(base, "app", packed)
    home = base/"home"
    profile = PROTOCOL[probe.protocol]
    model = seed(home, f"http://127.0.0.1:{server.server_port}/v1", profile, probe.fx)
    env = dict(os.environ, USE_WEBVIEW="0", USERPROFILE=str(base), HOME=str(base),
               MDO_ORNITH_API_KEY="local-only")
    process = None

    def launch():
        nonlocal process
        process = start(directory, packed, home, env)
        assert wait_bootstrap(process, port, directory/"packed.log")[1]["data"]["ready"]

    def run(phase, prompt):
        probe.script.phase = phase
        task, _ = api(port, "POST", path+"/runs", dict(prompt=prompt))
        finish(task)

    def finish(task):
        result = terminal(port, task)
        if probe.failure:
            raise probe.failure
        assert result["state"] == "succeeded", (probe.protocol, len(probe.requests), result)

    try:
        launch()
        _, headers = api(port, "GET", "/api/v1/settings")
        api(port, "PATCH", "/api/v1/settings/settings", dict(schema_version=1, patch=dict(agent=dict(
            process_preview_kib=6, process_turn_kib=32, recovery_retries=0))), headers["etag"])
        session, _ = api(port, "POST", "/api/v1/sessions", dict(project_id="default",
            agent_id="mdo.default", model_id=model, protocol=profile, permission_profile="full-access",
            reasoning_effort="medium", max_output_tokens=2048))
        path = "/api/v1/projects/default/sessions/" + session["id"]
        storage = home/"sessions/default"/session["id"]
        task, _ = api(port, "POST", path+"/runs", dict(prompt=PROMPT))
        if not probe.waiting.wait(12):
            raise AssertionError((probe.failure, terminal(port, task)))
        stop(process)
        probe.exited.set()
        before = probe.fx.payloads(probe.protocol, probe.held)
        for tool in ("read", "exec"):
            (base/(tool+".before")).write_bytes(before[tool+"-first"].encode())
        workspace = home/"workspace"
        (workspace/"seed.txt").write_bytes(b"modified-seed\n")
        (workspace/"trace.txt").write_bytes(b"changed\n")
        probe.script.phase = "resume"
        launch()
        recovery, _ = api(port, "GET", path+"/recovery")
        assert not recovery["items"], recovery
        resumed, _ = api(port, "POST", path+"/resume",
                         dict(recovery_token=recovery["recovery_token"], decisions=[]))
        finish(resumed)
        assert probe.held == probe.requests[1], "resume changed the actual request"
        run("extend", "extend")
        compare(probe.fx, probe.protocol, native, probe.requests)
        for n in range(3):
            run("extend", f"Confirm history {n}.")
        probe.script.phase = "summary"
        compact(port, session["id"])
        assert probe.summaries == 1
        stop(process)
        launch()
        run("again", "again")
        assert "COMPACTED_BUILD_FIXTURE" in json.dumps(probe.requests[-1])
        assert probe.fx.SEALED not in json.dumps(probe.requests[-1])
        probe.connection = install(port, server)
        run("extensions", "PARENT_ONLY. Verify the build with the Skill and the independent assistant.")
        assert (len(probe.reports), len(probe.children), probe.executions) == (6, 2, 1)
        url = "/api/v1/extensions/mcp/suite"
        row, _ = api(port, "GET", url)
        api(port, "POST", url+"/enabled", dict(enabled=False, expected_revision=row["revision"]))
        stop(process)
        launch()
        run("disabled", "Check the retired tool.")
        assert probe.executions == 1 and probe.revoked == 2
        assert (workspace/"once.txt").read_text().strip() == "x"
        assert (storage/"artifacts"/probe.script.locator.removeprefix("@results/")).read_bytes() == probe.fx.TRACE
        assert b"sealed-fixture-" not in (storage/"ui-events.jsonl").read_bytes()
        print("PASS packed", probe.protocol, "restart, original, range, compaction, Skill, MCP,"
              " independent child and revocation", flush=True)
    finally:
        probe.exited.set()
        if process:
            stop(process)
        release_packed_copies(directory/packed.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed", required=True, type=Path)
    parser.add_argument("--xrt", type=Path, default=ROOT.parent/"xrt")
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--protocol", choices=PROTOCOL)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location("continuity", args.xrt/"extlibs/xwork/tests/continuity.py")
    fixture = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fixture)
    exe = args.exe or args.xrt/"out/gcc/native/xwork"/("test_xwork.exe" if os.name == "nt" else "test_xwork")
    for protocol in ([args.protocol] if args.protocol else PROTOCOL):
        sample = fixture.exercise(exe.resolve(), protocol)
        with tempfile.TemporaryDirectory(prefix="packed-continuity-") as tmp:
            with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
                server.probe = Probe(fixture, protocol, Path(tmp))
                threading.Thread(target=server.serve_forever, daemon=True).start()
                try:
                    exercise(args.packed.resolve(), Path(tmp), server, server.probe, sample)
                finally:
                    server.shutdown()

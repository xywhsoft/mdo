"""Exercise session goals against a native host and an isolated model fixture."""
import argparse
import json
import os
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_api_runtime import ROOT, free_port, request, wait_ready, write_site
from test_packed_queue_start_recovery import configure_model


def wait_for(probe, description):
    deadline = time.monotonic() + 18
    while time.monotonic() < deadline:
        if result := probe():
            return result
        time.sleep(0.05)
    raise AssertionError(description)


def check(host):
    calls = []
    wire_models = []
    goal_actions = {}
    goal_schemas = []
    natural_prompt = "开启一项长期任务，"
    invalid_creates = {
        "invalid result": ({"result": "complete"}, "Use goal.update with evidence"),
        "invalid field": ({"evidence": "Not recorded yet"}, "goal.create does not accept field 'evidence'"),
        "invalid criteria": ({"criteria": 17}, "goal.create criteria must be text"),
    }
    retry_attempts = 0
    requested_continue = False
    release = threading.Event()
    release.set()
    allow_forbidden_fixture = threading.Event()

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            nonlocal retry_attempts, requested_continue
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            current = payload["messages"][-1]
            content = current.get("content", "")
            forbidden_fixture = any(message["role"] == "user" and
                "403 recovery goal fixture" in str(message.get("content", ""))
                for message in payload["messages"])
            arguments = None
            goal_tool = next((tool["function"] for tool in payload.get("tools", [])
                              if tool["type"] == "function" and tool["function"]["name"] == "goal"), None)
            if current["role"] == "user":
                if goal_tool:
                    goal_actions[content] = goal_tool["parameters"]["properties"]["action"]
                if content.startswith(natural_prompt) and goal_tool:
                    arguments = dict(action="create", objective="Natural goal fixture",
                                     criteria="Fixture acceptance criteria", next_step="Run the first fixture",
                                     result="progress")
                    case = invalid_creates.get(content.removeprefix(natural_prompt))
                    if case:
                        arguments.update(case[0])
                elif content == "ordinary fixture":
                    arguments = dict(action="create", objective="Must not start")
                elif "same proof fixture" in content and goal_tool:
                    n = sum("same proof fixture" in text for text, _ in calls)
                    arguments = dict(action="update", generation=1, result="progress",
                                     evidence="Checked " + " " * n + "one item.\n")
                elif "finish fixture" in content and goal_tool:
                    arguments = dict(action="update", generation=1,
                                     evidence="Fixture test exited with code 0.", result="complete")
                elif forbidden_fixture and goal_tool:
                    arguments = dict(action="get")
            goal_schemas.append(goal_tool)
            calls.append((content, bool(goal_tool)))
            wire_models.append(payload["model"])
            release.wait(20)
            if content == "继续" and not requested_continue:
                requested_continue = True
                data = b'{"error":{"code":"minute_request_limit","message":"Request quota reached"}}'
                self.send_response(429)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.send_header("Retry-After", "1")
                self.end_headers()
                self.wfile.write(data)
                return
            if forbidden_fixture and current["role"] == "tool" and not allow_forbidden_fixture.is_set():
                data = b'{"error":{"code":"invalid_api_key","message":"Fixture HTTP 403"}}'
                if any("with stop" in str(m.get("content")) for m in payload["messages"]):
                    data = b'{"error":{"code":"server_error","message":"temporary outage"}}'
                    self.send_response(503)
                    self.send_header("Retry-After", "10")
                else:
                    self.send_response(403)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return
            if current["role"] == "user" and "temporary model error fixture" in content:
                retry_attempts += 1
                if retry_attempts == 1:
                    data = b'{"error":{"message":"temporary fixture error"}}'
                    self.send_response(503)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Retry-After", "1")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
            message = {"role": "assistant", "content": "Fixture reply."}
            safe_read = current["role"] == "user" and "safe read restart fixture" in content
            pending_exec = current["role"] == "user" and "pending exec fixture" in content
            if arguments or safe_read or pending_exec:
                message.update(content=None, tool_calls=[{
                    "id": f"call_{len(calls)}", "type": "function",
                    "function": {"name": "exec" if pending_exec else "read" if safe_read else "goal",
                                 "arguments": json.dumps({"argv": ["python", "-c", "print(42)"]} if pending_exec
                                                         else {"path": "fixture.txt"} if safe_read else arguments)},
                }])
            data = json.dumps({"id": "goal-fixture", "object": "chat.completion",
                "choices": [{"index": 0, "message": message,
                             "finish_reason": "tool_calls" if "tool_calls" in message else "stop"}],
                "usage": {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}}).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            except OSError:
                pass

    peer = ThreadingHTTPServer(("127.0.0.1", 0), Model)
    thread = threading.Thread(target=peer.serve_forever, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="goal-runtime-", dir=ROOT / ".build") as raw:
            folder = Path(raw)
            port = free_port()
            config = write_site(folder, port)
            # Inject a conflict into a private copy of the read-only admission
            # view. A product hook cannot change the actual provider payload.
            program = folder / "src/agents/program.inc.c"
            source = program.read_text(encoding="utf-8")
            marker = "    if (Owner->GoalRequired && !Capable)"
            assert source.count(marker) == 1
            program.write_text(source.replace(marker, """
    xwork_model_view copy = *Request;
    if (Request->iMessageCount) {
        cstr text = Request->pMessages[Request->iMessageCount - 1u].sContent;
        if (text && strstr(text, "choice conflict fixture")) {
            static bool blocked = false;
            if (!blocked) copy.eToolChoice = XLLM_TOOL_CHOICE_NONE;
            blocked = true;
            Request = &copy;
        }
    }
""" + marker), encoding="utf-8")
            # First completed round: a failed read, then a lagging snapshot.
            # Completion, usage and model request counts below must not change.
            goal_source = folder / "src/api/goal.inc.c"
            source = goal_source.read_text(encoding="utf-8")
            marker = "uint64 Cursor = Goal->EventAnchor;"
            assert source.count(marker) == 1
            goal_source.write_text(source.replace(marker, """static unsigned reads;
    if (++reads == 1u) return false;
    if (reads == 2u) { *Done = *Success = false; *Tokens = 0u; return true; }
    """ + marker), encoding="utf-8")
            # Fail one read *after* an automatic goal reservation. The next
            # attempt must reuse the same recovery, including pending calls.
            marker = "    if (!Read) goto unavailable;"
            source = goal_source.read_text(encoding="utf-8")
            assert source.count(marker) == 1
            goal_source.write_text(source.replace(marker, """
    static bool injected = false;
    if (Continuation && !UserPrompt && !injected && getenv("MDO_GOAL_FAIL_INSTALL_ONCE")) {
        injected = true;
        (void)MdoHomeAtomicWrite("goal-install-retried", "1", 1u, false);
        Read = false;
    }
""" + marker), encoding="utf-8")
            unity = folder / "generated/mdo_unity.c"
            unity.write_text("#define MDO_RECOVERY_WAIT_MS 150u\n" + unity.read_text(encoding="utf-8"),
                             encoding="utf-8")
            router = folder / "src/api/router.c"
            routes = router.read_text(encoding="utf-8")
            table = "static const MdoApiRoute g_MdoApiRoutes[] = {"
            assert routes.count(table) == 1
            router.write_text(routes.replace(table, """static bool GoalFixtureShutdown(MdoApiContext* Context)
{
    bool Ok = MdoApiReplySuccessTake(Context, 200u, xrtValueObject(), NULL);
    xsAppRequestStop();
    return Ok;
}
""" + table + """
    {"/api/v1/goal-fixture-shutdown", XHTTP_METHOD_GET, "GET", GoalFixtureShutdown, false},
"""), encoding="utf-8")
            bridge = folder / "src/sessions/events.c"
            source = bridge.read_text(encoding="utf-8")
            injection = """    if (Event->eKind == XWORK_EVENT_TOOL_START && Event->sToolName &&
            !strcmp(Event->sToolName, "read") && getenv("MDO_GOAL_PROBE_HOLD_READ")) {
        (void)MdoHomeAtomicWrite("goal-probe-read-started", "1", 1u, false);
        (void)xrtSleep(30000u);
    }
    if (Event->eKind == XWORK_EVENT_TOOL_START && Event->sToolName && !strcmp(Event->sToolName, "exec")) {
        (void)MdoHomeAtomicWrite("goal-probe-exec-started", "1", 1u, false);
        (void)xrtSleep(2200u);
    }
"""
            assert source.count("    UserEvent = *Event;") == 1
            bridge.write_text(source.replace("    UserEvent = *Event;", injection + "    UserEvent = *Event;"),
                              encoding="utf-8")
            env = dict(os.environ, MDO_HOME=str(folder / "home"), USE_WEBVIEW="0",
                       MDO_QUEUE_FIXTURE_KEY="fixture")

            def call(method, path, body=None, status=200, etag=None):
                headers = {"Content-Type": "application/json"}
                if etag:
                    headers["If-Match"] = etag
                code, response, raw = request(port, method, "/api/v1" + path, headers=headers,
                    body=json.dumps(body).encode() if body is not None else None)
                assert code == status, (method, path, code, raw)
                return json.loads(raw), response

            def session(title):
                response, _ = call("POST", "/sessions", {
                    "project_id": "default", "title": title, "model_id": "queue-fixture",
                    "reasoning_effort": "none", "permission_profile": "balanced",
                }, 201)
                return f'/projects/default/sessions/{response["data"]["id"]}'

            def create(path, objective, **options):
                _, headers = call("GET", path + "/goal")
                call("PUT", path + "/goal", {"action": "create", "objective": objective, **options},
                     etag=headers["etag"])

            def resume(path):
                _, headers = call("GET", path + "/goal")
                call("PUT", path + "/goal", {"action": "resume"}, etag=headers["etag"])

            def state(path, expected):
                goal = call("GET", path + "/goal")[0]["data"]
                return goal if goal["status"] == expected and not goal["round_pending"] else None

            def tool_result(path):
                events = call("GET", path + "/events")[0]["data"]["items"]
                return next((event for event in events
                             if event["kind"] == "tool_done" and event["tool_name"] == "goal"), None)

            def restart(previous, log):
                if previous:
                    previous.kill()
                    previous.wait(timeout=15)
                process = subprocess.Popen([str(host), str(config)], cwd=folder, env=env,
                    stdout=log, stderr=log, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                try:
                    wait_ready(port, process)
                except BaseException as error:
                    process.terminate()
                    process.wait(timeout=15)
                    error.add_note((folder / "xs.log").read_text(encoding="utf-8", errors="replace")[-8000:])
                    raise
                return process

            with (folder / "xs.log").open("wb") as log:
                process = restart(None, log)
                try:
                    configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1/chat/completions")
                    raw, headers = call("GET", "/models/config")
                    model_config = raw["data"]
                    second = dict(next(item for item in model_config["items"] if item["id"] == "queue-fixture"))
                    second.update(id="fixture-second", wire_model="fixture-second")
                    model_config["items"].append(second)
                    model_config.pop("runtime_override", None)
                    model_config.pop("verification", None)
                    call("PUT", "/settings/models", {"schema_version": 1, "patch": model_config},
                         etag=headers["etag"])

                    before = len(calls)
                    release.clear()
                    complete = session("Completion")
                    create(complete, "finish fixture", criteria="Fixture test passes")
                    wait_for(lambda: len(calls) > before, "Original model did not start")
                    run = next(item for item in call("GET", "/runs")[0]["data"]["items"]
                               if item["goal_continuation"] and not item["terminal"])
                    executing = call("GET", complete + "/goal")[0]["data"]
                    assert executing["execution_state"] == "running" and executing["running"], executing
                    call("PUT", "/runs/" + run["id"] + "/model", {
                        "model_id": "fixture-second", "reasoning_effort": "none",
                        "permission_profile": "balanced",
                    })
                    release.set()
                    finished = wait_for(lambda: state(complete, "complete"), "Goal never completed")
                    assert finished["tokens"] == 30 and finished["rounds"] == 1, finished
                    assert wire_models[before:] == ["fixture", "fixture-second"], wire_models
                    result = call("GET", "/runs/" + run["id"])[0]["data"]
                    assert result["state"] == "succeeded" and result["model_id"] == "fixture-second", result
                    events = call("GET", complete + "/events")[0]["data"]["items"]
                    markers = [item for item in events if item.get("goal_continuation")]
                    assert len(markers) == 1 and markers[0]["text"] == "", markers

                    capped = session("Within-round budget")
                    before = len(calls)
                    create(capped, "finish fixture", token_budget=1)
                    result = wait_for(lambda: state(capped, "budget_limited"),
                                      "Goal did not stop before the next model call")
                    assert result["tokens"] == 15 and len(calls) == before + 1, result

                    stalled = session("Repeated evidence")
                    create(stalled, "same proof fixture")
                    state_stalled = wait_for(lambda: state(stalled, "blocked"), "Reformatted proof refreshed progress")
                    assert state_stalled["idle_rounds"] == 3 and state_stalled["rounds"] == 4, state_stalled
                    assert any("last round before automatic pause" in text and "same proof fixture" in text
                               for text, _ in calls)

                    natural = session("Natural language")
                    # A retained cancelled draft (even after queue resume)
                    # must neither run nor prevent subsequent goal rounds.
                    old = "d" * 32
                    call("POST", natural + "/queue", {"id": old, "text": "discarded draft",
                         "first": False, "managed": True, "stage": True}, 201)
                    call("POST", natural + "/queue/" + old + "/cancel")
                    queue = call("GET", natural + "/queue")[0]["data"]
                    call("POST", natural + "/queue/actions", {"id": "e" * 32, "kind": "resume",
                         "item": "", "before": "", "revision": queue["revision"], "draft_revision": 0})
                    prompt = natural_prompt + "完成测试"
                    call("POST", natural + "/runs", {"prompt": prompt}, 202)
                    started = wait_for(lambda: tool_result(natural), "Natural goal did not call its tool")
                    assert started["success"], started
                    blocked = wait_for(lambda: state(natural, "blocked"), "Idle turns did not stop")
                    assert blocked["objective"] == "Natural goal fixture" and blocked["reason"] == "no_progress"
                    retained = call("GET", natural + "/queue/" + old)[0]["data"]
                    assert retained["retained_input"] and not retained["executed"]
                    assert not any(text == "discarded draft" for text, _ in calls)
                    resume(natural)
                    again = wait_for(lambda: state(natural, "blocked"), "Cancelled draft blocked goal resume")
                    assert again["rounds"] > blocked["rounds"]
                    assert blocked["criteria"] == "Fixture acceptance criteria", blocked
                    assert blocked["next_step"] == "Run the first fixture" and blocked["evidence"] == "", blocked
                    assert "create: objective" in goal_actions[prompt]["description"], goal_actions[prompt]
                    continuation_actions = next(action for content, action in goal_actions.items()
                                                if "finish fixture" in content)
                    assert continuation_actions == goal_actions[prompt], continuation_actions

                    for case, (_, message) in invalid_creates.items():
                        invalid = session(case)
                        call("POST", invalid + "/runs", {"prompt": natural_prompt + case}, 202)
                        rejected = wait_for(lambda: tool_result(invalid), f"Missing goal rejection for {case}")
                        assert not rejected["success"] and message in rejected["text"], rejected
                        absent = state(invalid, "none")
                        assert absent and absent["generation"] == 0, absent

                    ordinary = session("Ordinary message cannot create a goal")
                    call("POST", ordinary + "/runs", {"prompt": "ordinary fixture"}, 202)
                    denied = wait_for(lambda: tool_result(ordinary), "Ordinary goal.create was not checked")
                    assert not denied["success"] and "explicit" in denied["text"], denied
                    assert state(ordinary, "none")["tokens"] == 0
                    audit = [e["model_usage"] for e in call("GET", ordinary + "/events")[0]["data"]["items"]
                             if e.get("model_usage")]
                    assert audit and audit[0]["goal_present"] and not audit[0]["goal_bound"], audit
                    assert len(audit[0]["tool_fingerprint"]) == len(audit[0]["system_fingerprint"]) == 16
                    assert all(schema == goal_schemas[0] for schema in goal_schemas) and goal_schemas[0]

                    staged = session("Wait for a staged input")
                    before = len(calls)
                    call("POST", staged + "/queue", {"id": "b" * 32, "text": "Staged only",
                         "first": False, "stage": True, "managed": True}, 201)
                    create(staged, "staged fixture", token_budget=15)
                    _, headers = call("GET", staged + "/goal")
                    call("PUT", staged + "/goal", {"action": "pause"}, etag=headers["etag"])
                    resume(staged)
                    held = state(staged, "active")
                    assert held and held["execution_state"] == "waiting_queue" and not held["resume_pending"], held
                    call("POST", staged + "/queue/" + "b" * 32 + "/cancel")
                    wait_for(lambda: state(staged, "budget_limited"), "Cancelled staged input stalled the goal")
                    assert len(calls) == before + 1 and calls[before][0].startswith("Continue the active goal")

                    follow = session("Goal follows an ordinary user message")
                    before = len(calls)
                    release.clear()
                    call("POST", follow + "/runs", {"prompt": "继续"}, 202)
                    wait_for(lambda: len(calls) > before, "Ordinary turn did not start")
                    create(follow, "follow fixture", token_budget=15)
                    _, headers = call("GET", follow + "/goal")
                    call("PUT", follow + "/goal", {"action": "pause"}, etag=headers["etag"])
                    resume(follow)
                    held = state(follow, "active")
                    assert held and held["execution_state"] == "waiting_turn", held
                    assert not held["running"] and not held["reason"] and not held["resume_pending"], held
                    release.set()
                    wait_for(lambda: call("GET", follow + "/goal")[0]["data"]["execution_state"]
                             == "waiting_request_limit", "Minute limit wait was hidden by resume_requested")
                    followed = wait_for(lambda: state(follow, "budget_limited"), "No automatic handoff")
                    assert followed["rounds"] == 1 and followed["tokens"] == 15, followed
                    assert len(calls) == before + 3 and [c[0] for c in calls[before:before+2]] == ["继续"] * 2, calls[before:]
                    assert calls[before + 2][0].startswith("Continue the active goal")
                    events = call("GET", follow + "/events")[0]["data"]["items"]
                    assert sum(e.get("text") == "继续" for e in events) == 1
                    assert sum(bool(e.get("goal_continuation")) for e in events) == 1

                    priority = session("Queue priority")
                    before = len(calls)
                    release.clear()
                    create(priority, "priority fixture", token_budget=30)
                    wait_for(lambda: len(calls) > before, "First goal turn not submitted")
                    call("POST", priority + "/queue", {
                        "id": "a" * 32, "text": "Process this user message first",
                        "first": False, "managed": True,
                    }, 201)
                    release.set()
                    wait_for(lambda: state(priority, "budget_limited"), "Goal did not honor its budget")
                    assert [text.startswith("Continue the active goal") for text, _ in calls[before:]] == [True, False, True]

                    transient = session("Transient recovery")
                    create(transient, "temporary model error fixture", token_budget=15)
                    recovered = wait_for(lambda: state(transient, "budget_limited"), "Network retry did not recover the goal")
                    assert retry_attempts == 2 and recovered["rounds"] == 1, recovered

                    denied = [session(f"403 recovery {index}") for index in range(3)]
                    for index, path in enumerate(denied):
                        create(path, f"403 recovery goal fixture {index}", token_budget=30)
                    for path in denied:
                        waiting = wait_for(lambda: state(path, "waiting"), "Goal did not stop on a rejected key")
                        assert waiting["tokens"] == 15, waiting
                        info = call("GET", path + "/recovery")[0]["data"]
                        assert info["resume_required"] and not info["turn_retry_at"], info
                        assert info["recovery_action"] == "check_account", info
                        assert not any(event["kind"] == "model_retry"
                                       for event in call("GET", path + "/events")[0]["data"]["items"])
                    allow_forbidden_fixture.set()
                    for path in denied:
                        resume(path)
                        recovered = wait_for(lambda: state(path, "budget_limited"),
                                             "Goal did not recover after the provider accepted its request")
                        assert recovered["rounds"] == 1 and recovered["tokens"] == 30, recovered
                        events = call("GET", path + "/events")[0]["data"]["items"]
                        tools = [event for event in events if event["kind"] == "tool_done"]
                        assert len(tools) == 1 and tools[0]["tool_name"] == "goal" and tools[0]["success"], tools

                    conflict = session("Goal tool choice conflict")
                    before = len(calls)
                    create(conflict, "choice conflict fixture", token_budget=15)
                    blocked = wait_for(lambda: state(conflict, "waiting"), "Goal did not report the tool conflict")
                    assert blocked["reason"] == "tool_conflict" and len(calls) == before, blocked
                    resume(conflict)
                    fixed = wait_for(lambda: state(conflict, "budget_limited"), "Goal did not resume after tool repair")
                    assert len(calls) == before + 1 and calls[-1][1] and fixed["tokens"] == 15, fixed

                    generic = session("Generic resume retains goal ownership")
                    before = len(calls)
                    release.clear()
                    create(generic, "generic continuation fixture", token_budget=15)
                    wait_for(lambda: len(calls) > before, "generic goal did not start")
                    job = next(item for item in call("GET", "/runs")[0]["data"]["items"]
                               if item["session_id"] == generic.split("/")[-1] and not item["terminal"])
                    call("DELETE", "/runs/" + job["id"])
                    release.set()
                    wait_for(lambda: state(generic, "paused"), "generic goal did not stop")
                    info = call("GET", generic + "/recovery")[0]["data"]
                    assert info["goal_owned"] and info["resume_required"] and not info["items"]
                    call("POST", generic + "/resume", {"recovery_token": info["recovery_token"],
                         "decisions": []}, 202)
                    wait_for(lambda: len(calls) >= before + 2, "generic resume did not send")
                    assert calls[before + 1][1], "generic resume lost the goal tool"
                    wait_for(lambda: state(generic, "budget_limited"), "generic resume escaped goal accounting")
                    resumed = [e["model_usage"] for e in call("GET", generic + "/events")[0]["data"]["items"]
                               if e.get("model_usage")]
                    assert resumed and resumed[-1]["goal_present"] and resumed[-1]["goal_bound"], resumed
                    assert resumed[-1]["tool_fingerprint"] == audit[0]["tool_fingerprint"], resumed

                    stopped = session("Explicit stop")
                    before = len(calls)
                    release.clear()
                    create(stopped, "stop fixture", token_budget=15)
                    wait_for(lambda: len(calls) > before, "Stop fixture never started")
                    runs = call("GET", "/runs")[0]["data"]["items"]
                    run = next(item for item in runs if item["goal_continuation"] and not item["terminal"])
                    pending_text = "Send after resuming the stopped goal"
                    call("POST", stopped + "/queue", {"id": "7" * 32, "text": pending_text,
                         "managed": True, "first": False}, status=201)
                    _, headers = call("GET", stopped + "/goal")
                    call("PUT", stopped + "/goal", {"action": "pause"}, etag=headers["etag"])
                    call("DELETE", "/runs/" + run["id"])
                    release.set()
                    wait_for(lambda: state(stopped, "paused"), "Stop did not pause the goal")
                    wait_for(lambda: call("GET", stopped + "/queue")[0]["data"]["paused"],
                             "Stop released the next queued message")
                    assert len(calls) == before + 1, calls[before:]

                    info = call("GET", stopped + "/recovery")[0]["data"]
                    assert info["user_stopped"] and info["goal_owned"] and info["resume_required"], info
                    # A previous client could save the stop without the goal's run reference.
                    # The held queue and the latest goal turn still name the same run.
                    goal_file = folder / "home/sessions/default" / stopped.rsplit("/", 1)[-1] / "goal.json"
                    stored = json.loads(goal_file.read_text(encoding="utf-8"))
                    assert stored["interrupted_run"] == run["id"]
                    stored["interrupted_run"] = ""
                    goal_file.write_text(json.dumps(stored), encoding="utf-8")
                    queue_file = goal_file.parent / "queue.json"
                    held = json.loads(queue_file.read_text(encoding="utf-8"))
                    assert held["last_run_id"] == run["id"]
                    wrong = run["id"][:-1] + ("0" if run["id"][-1] != "0" else "1")
                    queue_file.write_text(json.dumps({**held, "last_run_id": wrong}), encoding="utf-8")
                    resume(stopped)
                    review = wait_for(lambda: state(stopped, "waiting"), "Mismatched predecessor was accepted")
                    assert review["reason"] == "review_run" and len(calls) == before + 1
                    assert call("GET", stopped + "/queue")[0]["data"]["paused"]
                    queue_file.write_text(json.dumps(held), encoding="utf-8")
                    resume(stopped)
                    wait_for(lambda: state(stopped, "budget_limited"), "Goal did not continue the stopped model request")
                    wait_for(lambda: any(text == pending_text for text, _ in calls[before:]),
                             "Queue did not follow the resumed goal")
                    assert calls[before:] == [calls[before], calls[before], (pending_text, True)], calls[before:]

                    stopped_forbidden = session("Stop during 503 recovery")
                    allow_forbidden_fixture.clear()
                    call("POST", stopped_forbidden + "/runs",
                         {"prompt": natural_prompt + "403 recovery goal fixture with stop"}, 202)
                    wait_for(lambda: any(event.get("model_http_status") == 503 and event.get("model_retry_after_ms") == 10000
                                         for event in call("GET", stopped_forbidden + "/events")[0]["data"]["items"]),
                             "Goal did not reach the 503 wait before stop")
                    session_id = stopped_forbidden.rsplit("/", 1)[-1]
                    run = next(item for item in call("GET", "/runs")[0]["data"]["items"]
                               if item["session_id"] == session_id and not item["terminal"])
                    assert not run["goal_continuation"]
                    call("DELETE", "/runs/" + run["id"])
                    paused = wait_for(lambda: state(stopped_forbidden, "paused"), "503 goal did not pause")
                    assert paused["tokens"] == 15, paused
                    info = call("GET", stopped_forbidden + "/recovery")[0]["data"]
                    assert info["user_stopped"] and info["goal_owned"] and info["resume_required"], info
                    _, headers = call("GET", stopped_forbidden + "/goal")
                    call("PUT", stopped_forbidden + "/goal",
                         {"action": "edit", "objective": paused["objective"], "token_budget": 30}, etag=headers["etag"])
                    allow_forbidden_fixture.set()
                    # Older builds saved the pause without its interrupted-run reference.
                    goal_file = folder / "home/sessions/default" / session_id / "goal.json"
                    stored = json.loads(goal_file.read_text(encoding="utf-8"))
                    assert stored["interrupted_run"] == run["id"], stored
                    stored["interrupted_run"] = ""
                    goal_file.write_text(json.dumps(stored), encoding="utf-8")
                    before = len(calls)
                    process = restart(process, log)
                    time.sleep(0.5)
                    assert state(stopped_forbidden, "paused") and len(calls) == before
                    resume(stopped_forbidden)
                    recovered = wait_for(lambda: state(stopped_forbidden, "budget_limited"),
                                         "Continuing a stopped 503 goal did not resume its turn")
                    assert recovered["tokens"] == 30 and len(calls) == before + 1, recovered
                    events = call("GET", stopped_forbidden + "/events")[0]["data"]["items"]
                    tools = [event for event in events if event["kind"] == "tool_done"]
                    assert len(tools) == 1 and tools[0]["tool_name"] == "goal" and tools[0]["success"], tools

                    interrupted = session("Interrupted goal")
                    before = len(calls)
                    release.clear()
                    create(interrupted, "restart fixture", token_budget=15)
                    wait_for(lambda: len(calls) > before, "Restart fixture never started")
                    process.kill()
                    process.wait(timeout=15)
                    goal_file = folder / "home/sessions/default" / interrupted.rsplit("/", 1)[-1] / "goal.json"
                    stored = json.loads(goal_file.read_text(encoding="utf-8"))
                    assert stored["run"] and stored["status"] == "active", stored
                    # The durable conversation has a host-run binding, but the
                    # Goal document was saved without it by an earlier version.
                    stored.update(run="", running=False, agent_run=0, anchor=0, epoch="")
                    goal_file.write_text(json.dumps(stored), encoding="utf-8")
                    process = restart(None, log)
                    release.set()
                    wait_for(lambda: state(interrupted, "budget_limited"), "Goal did not resume its interrupted model call")
                    assert state(stopped, "budget_limited") and state(complete, "complete")
                    time.sleep(0.6)
                    assert len(calls) == before + 2, calls[before:]

                    graceful = session("Goal interrupted by clean shutdown")
                    before = len(calls)
                    release.clear()
                    create(graceful, "graceful restart fixture", token_budget=15)
                    wait_for(lambda: len(calls) > before, "Graceful restart fixture never started")
                    call("POST", graceful + "/queue",
                         {"id": "f" * 32, "text": "Queued after goal", "first": False, "managed": True}, 201)
                    call("GET", "/goal-fixture-shutdown")
                    process.wait(timeout=15)
                    marker = folder / "home/sessions/default" / graceful.rsplit("/", 1)[-1] / "run-restart"
                    assert marker.read_text().startswith("hrun-"), marker
                    process = restart(None, log)
                    release.set()
                    wait_for(lambda: state(graceful, "budget_limited"), "Goal did not resume after clean shutdown")
                    wait_for(lambda: len(calls) == before + 3, "Queued input did not follow the restored Goal")
                    assert calls[before] == calls[before + 1] and calls[before + 1][1], calls[before:]
                    assert calls[before + 2][0] == "Queued after goal", calls[before:]

                    uncertain = session("Generic resume of interrupted exec")
                    before = len(calls)
                    create(uncertain, "pending exec fixture", token_budget=30)
                    wait_for(lambda: (folder / "home/goal-probe-exec-started").is_file(),
                             "Pending exec never reached the execution boundary")
                    run = next(item for item in call("GET", "/runs")[0]["data"]["items"]
                               if item["session_id"] == uncertain.split("/")[-1] and not item["terminal"])
                    call("DELETE", "/runs/" + run["id"])
                    wait_for(lambda: state(uncertain, "paused"), "Interrupted exec did not settle")
                    process = restart(process, log)
                    recovery = call("GET", uncertain + "/recovery")[0]["data"]
                    assert recovery["goal_owned"] and len(recovery["items"]) == 1, recovery
                    pending = recovery["items"][0]
                    assert pending["tool"] == "exec", pending
                    call("POST", uncertain + "/resume", {
                        "recovery_token": recovery["recovery_token"],
                        "decisions": [{"tool_call_id": pending["tool_call_id"], "execution_id": pending["execution_id"], "action": "record_uncertain"}],
                    }, 202)
                    charged = wait_for(lambda: state(uncertain, "budget_limited"), "Lost resumed tool budget")
                    assert len(calls) == before + 2 and charged["tokens"] == 30, charged
                    trace = call("GET", uncertain + "/events")[0]["data"]["items"]
                    assert sum(e["kind"] == "tool_start" and e["tool_name"] == "exec" for e in trace) == 1
                    assert all(e["model_usage"]["goal_bound"] for e in trace if e.get("model_usage"))

                    safe = session("Safe tool recovery after restart")
                    env["MDO_GOAL_PROBE_HOLD_READ"] = "1"
                    process = restart(process, log)
                    before = len(calls)
                    create(safe, "safe read restart fixture", token_budget=30)
                    wait_for(lambda: (folder / "home/goal-probe-read-started").is_file(),
                             "Safe read was not interrupted")
                    env.pop("MDO_GOAL_PROBE_HOLD_READ")
                    env["MDO_GOAL_FAIL_INSTALL_ONCE"] = "1"
                    process = restart(process, log)
                    recovered = wait_for(lambda: state(safe, "budget_limited"),
                                         "Safe read did not automatically recover")
                    assert (folder / "home/goal-install-retried").is_file()
                    assert len(calls) == before + 2 and recovered["tokens"] == 30, (recovered, calls[before:])
                finally:
                    release.set()
                    allow_forbidden_fixture.set()
                    if process.poll() is None:
                        process.terminate()
                    process.wait(timeout=15)
    finally:
        peer.shutdown()
        peer.server_close()
        thread.join(timeout=2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    check(parser.parse_args().host.resolve())
    print("PASS: goal creation, completion, queue priority, budget, stop/continue, parallel 403 recovery and safe crash recovery")

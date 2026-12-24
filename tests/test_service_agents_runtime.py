"""Exercise the real service queue and native process tools in a disposable Home."""
import argparse
from http.server import BaseHTTPRequestHandler
import json
from pathlib import Path
import sys

from service_fixture import free_port, isolated
from test_service_access_runtime import change
from test_service_listener_runtime import http
from test_service_runs_runtime import finished, submit


class RepairModel(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.calls.append(body)
        message = {"role": "assistant", "content": "Done."}
        steps = [
            ("read", {"path": "addition.py"}),
            ("edit", {"path": "addition.py", "edits": [{"old_text": "a - b", "new_text": "a + b"}]}),
            ("exec", {"argv": [sys.executable, "-m", "py_compile", "addition.py"]}),
            ("exec", {"argv": [sys.executable, "verify.py"]}),
        ]
        if len(self.calls) <= len(steps):
            tool, args = steps[len(self.calls) - 1]
            message = {"role": "assistant", "content": None, "tool_calls": [{
                "id": f"command-{len(self.calls)}", "type": "function",
                "function": {"name": tool, "arguments": json.dumps(args)}}]}
        if self.hold:
            self.started.set()
            self.release.wait(12)
            message = {"role": "assistant", "content": None, "tool_calls": [{
                "id": "after-revoke", "type": "function",
                "function": {"name": "exec", "arguments": json.dumps({
                    "argv": [sys.executable, "-c", "open('unexpected.txt','w').close()"]})}}]}
        raw = json.dumps({"id": "service-agent", "model": body["model"],
            "choices": [{"index": 0, "message": message,
                         "finish_reason": "tool_calls" if "tool_calls" in message else "stop"}],
            "usage": {"prompt_tokens": 20, "completion_tokens": 2}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        try:
            self.end_headers()
            self.wfile.write(raw)
        except ConnectionError:
            # Cancelling the outstanding provider request can close this socket.
            if not self.hold or not self.release.is_set():
                raise


def roles(f):
    for name in ["fixer", "reviewer", "unlisted"]:
        role = f.home / "agents" / name
        role.mkdir(parents=True)
        (role / "extension.json").write_text(json.dumps(dict(
            kind="agents", id="agent:" + name, alias=name, name=name,
            entry="agent.md", platforms=["any"])), encoding="utf-8")
        profile = "read-only" if name == "reviewer" else "full-access"
        (role / "agent.md").write_text(
            f"---\nname: {name}\nmode: primary\npermission_profile: {profile}\n"
            f"tools: [read, edit, exec]\n---\nSERVICE-ROLE-{name}", encoding="utf-8")


def tools(call):
    return {tool["function"]["name"] for tool in call.get("tools", [])}


def check(host):
    with isolated(host, handler=RepairModel, prepare=roles) as f:
        workspace = f.base / "project"
        workspace.mkdir()
        source = workspace / "addition.py"
        source.write_text("def add(a,b): return a - b\n")
        (workspace / "verify.py").write_text("from addition import add\nassert add(1,2)==3\nprint('TEST-PASSED')\n")
        f.ui("POST", "/projects", dict(id="ci", name="Fixture", workspace_root=str(workspace)), 201)
        port = free_port()
        scopes = ["read", "submit", "execute"]
        agents = ["agent.reviewer", "agent.fixer"]
        settings = dict(name="CI", project_id="ci", model_id="queue-fixture", agent_id=agents[0], scopes=scopes)
        change(f, "create_app", 422, agent_ids=["agent.fixer"], **settings)
        change(f, "create_app", 422, agent_ids=agents + ["agent.missing"], **settings)
        app = change(f, "create_app", agent_ids=agents, **settings)["applications"][0]
        change(f, "issue_key", 422, app_id=app["id"], name="implicit")
        key = change(f, "issue_key", app_id=app["id"], name="build", scopes=scopes)["secret"]
        limited = change(f, "issue_key", app_id=app["id"], name="chat", scopes=scopes[:2])["secret"]
        change(f, "configure", enabled=True, port=port)
        assert [i["id"] for i in http(port, key, "/service/v1/agents")["items"]] == agents
        for agent in ["agent.unlisted", "mdo.default"]:
            submit(port, key, agent, dict(input="Denied", agent_id=agent), 403)
        body = dict(project_id="ci", input="Fix and test.", agent_id="agent.fixer", external_id="ci-42")
        receipt = submit(port, key, "ci-42", body)
        sid = receipt["session_id"]
        result = finished(port, key, receipt["run_id"])
        assert receipt["agent_id"] == agents[1] and receipt["execute"]
        assert result["status"] == "succeeded" and result["execute"] and result["agent_id"] == "agent.fixer", result
        assert tools(f.model.calls[0]) == {"read", "edit", "exec"}, tools(f.model.calls[0])
        assert "SERVICE-ROLE-fixer" in json.dumps(f.model.calls[0]["messages"])
        assert "TEST-PASSED" in json.dumps(f.model.calls[-1]["messages"]), f.model.calls[-1]["messages"][-1]
        assert source.read_text().strip() == "def add(a,b): return a + b"
        assert list(workspace.glob("__pycache__/addition.*.pyc"))
        assert submit(port, key, "ci-42", body, 200)["run_id"] == receipt["run_id"]
        assert len(f.model.calls) == 5
        submit(port, limited, "deny", dict(input="oops", session_id=sid), 403)
        submit(port, key, "conflict", dict(body, agent_id="agent.reviewer"), 409)
        submit(port, key, "switch", dict(input="Change", session_id=sid, agent_id=agents[0]), 409)
        submit(port, key, "ci-42", dict(body, agent_id=agents[0]), 409)
        submit(port, key, "force", dict(input="Force", execute=True), 422)
        f.stop()
        f.start()
        again = submit(port, key, "continue", dict(input="Check again.", session_id=sid))
        assert finished(port, key, again["run_id"])["agent_id"] == "agent.fixer"
        assert tools(f.model.calls[-1]) == {"read", "edit", "exec"}
        session = http(port, key, "/service/v1/sessions", 201, method="POST", body={"agent_id": agents[0]}, idem="reviewer")
        assert session["agent_id"] == agents[0] and session["execute"]
        review = submit(port, key, "review", dict(input="Review.", session_id=session["session_id"]))
        assert finished(port, key, review["run_id"])["agent_id"] == "agent.reviewer"
        assert tools(f.model.calls[-1]) == {"read"}, tools(f.model.calls[-1])
        chat = submit(port, limited, "chat", dict(input="Hello.", agent_id="agent.fixer"))
        assert not finished(port, limited, chat["run_id"])["execute"]
        assert tools(f.model.calls[-1]) == {"ask"}
        no_upgrade = submit(port, key, "still-chat", dict(input="Stay restricted.", session_id=chat["session_id"]))
        assert not finished(port, key, no_upgrade["run_id"])["execute"]
        assert tools(f.model.calls[-1]) == {"ask"}
        change(f, "update_app", app_id=app["id"], agent_ids=["agent.reviewer", "mdo.default"])
        native = submit(port, key, "native", dict(input="Inspect.", agent_id="mdo.default"))
        assert finished(port, key, native["run_id"])["status"] == "succeeded"
        assert {"exec", "read", "edit"} <= tools(f.model.calls[-1]) <= {
            "exec", "read", "edit", "write", "ask", "ls", "grep", "glob"}
        assert "SERVICE-ROLE-reviewer" not in json.dumps(f.model.calls[-1]["messages"])
        submit(port, key, "removed", dict(session_id=sid, input="No more."), 403)
        # Revoke the grant after dispatch but before the model returns its command.
        f.model.hold = True
        kid = http(port, key)["key_id"]
        pending = submit(port, key, "suspend", dict(input="Pending command.", agent_id="mdo.default"))
        assert f.model.started.wait(8)
        try:
            change(f, "revoke_key", key_id=kid)
        finally:
            f.model.release.set()
        assert finished(port, limited, pending["run_id"])["status"] == "cancelled"
        assert not (workspace / "unexpected.txt").exists()
        print("PASS selected role, build/test, restart, scope, read-only, conflicts, revoke and replay")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

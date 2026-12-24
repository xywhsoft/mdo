"""Expose scoped mdo Service actions over the repository's MCP stdio profile."""
import json
import os
import re
import sys

from mdo_service import Client, ServiceError

PROTOCOL = "2025-11-25"
LIMIT = 1024 * 1024
TEXT = {"type": "string", "minLength": 1}
ID = dict(TEXT, pattern="^[a-f0-9]{32}$")
KEY = dict(TEXT, pattern="^[!-~]{1,128}$", description="Stable business operation ID. Reuse on retry.")
PAGE = {"cursor": TEXT, "limit": {"type": "integer", "minimum": 1, "maximum": 50}}


def operation(scopes, description, required="", **properties):
    schema = {"type": "object", "properties": properties, "required": required.split(), "additionalProperties": False}
    return scopes.split(), {"description": description, "inputSchema": schema,
                            "annotations": {"readOnlyHint": "key" not in properties}}


TOOLS = {
    "agents": operation("read", "List authorized main Agent IDs."),
    "submit": operation("submit", "Select agent_id for a new turn or continue by session_id. Authorized Agents may execute tools. Save the run_id.",
                        "text key", text=TEXT, key=KEY, session_id=ID, external_id=TEXT, agent_id=TEXT, project_id=TEXT,
                        expected_revision=dict(TEXT, pattern="^[a-f0-9]{64}$"),
                        response_format=dict(TEXT, enum=["text", "json_object"]),
                        wait_ms={"type": "integer", "minimum": 0, "maximum": 10000}),
    "session": operation("read", "Read a session and its history_revision.", "session_id", session_id=ID),
    "sessions": operation("read", "List accessible sessions.", external_id=TEXT, **PAGE),
    "messages": operation("read", "Page through visible conversation turns.", "session_id", session_id=ID,
                          cursor=TEXT, limit={"type": "integer", "minimum": 1, "maximum": 4}),
    "run": operation("read", "Read a run, usage and result.", "run_id", run_id=ID),
    "runs": operation("read", "List accessible runs.", session_id=ID, status=TEXT, **PAGE),
    "questions": operation("read", "List open business questions.", "run_id", run_id=ID),
    "answer": operation("answer", "Answer a pending business question. Cannot grant tool approval.",
                        "run_id question_id answer key", run_id=ID, key=KEY, answer=TEXT,
                        question_id={"type": "integer", "minimum": 1}),
    "cancel": operation("cancel", "Request cancellation of this exact run.", "run_id key", run_id=ID, key=KEY),
    "artifact": operation("read files", "Read the next UTF-8 result page by byte offset.",
                          "artifact_id", artifact_id=ID, offset={"type": "integer", "minimum": 0}),
}


def validate(schema, args):
    fields = schema["properties"]
    if not isinstance(args, dict) or args.keys() - fields.keys() or set(schema["required"]) - args.keys():
        return False
    for name, value in args.items():
        rule = fields[name]
        if rule["type"] == "integer":
            if type(value) is not int or not rule.get("minimum", 0) <= value <= rule.get("maximum", 2**53 - 1):
                return False
        elif not isinstance(value, str) or not value or ("enum" in rule and value not in rule["enum"]) or (
                "pattern" in rule and not re.fullmatch(rule["pattern"], value)):
            return False
    return True


def tool_result(data, failed=False):
    return {"content": [{"type": "text", "text": json.dumps(data, ensure_ascii=False)}],
            "structuredContent": data, "isError": failed}


class Adapter:
    def __init__(self, client):
        self.client = client
        self.initialized = False
        self.allowed = {}

    def dispatch(self, method, params):
        if method == "initialize":
            self.initialized = False
            self.allowed = {}
            return {"protocolVersion": PROTOCOL, "capabilities": {"tools": {}},
                    "serverInfo": {"name": "mdo-service", "version": "1.0.0"}}
        if method == "notifications/initialized":
            self.initialized = True
            return {}
        if method == "ping":
            return {}
        if not self.initialized:
            raise ValueError
        if method == "tools/list":
            granted = self.client.identity()["scopes"]
            self.allowed = {"mdo_" + name: tool for name, (scopes, tool) in TOOLS.items()
                            if set(scopes).issubset(granted)}
            return {"tools": [dict(name=name, **tool) for name, tool in self.allowed.items()]}
        if method == "tools/call":
            name = params.get("name")
            args = params.get("arguments", {})
            if not isinstance(name, str) or name not in self.allowed or not validate(self.allowed[name]["inputSchema"], args):
                raise ValueError
            # Names must be members of the local static table. The service
            # reauthenticates the key and target on each operation.
            try:
                return tool_result(getattr(self.client, name[4:])(**args))
            except ServiceError as e:
                return tool_result(dict(code=e.code, status=e.status, request_id=e.request_id,
                                        retryable=e.retryable, may_have_executed=e.may_have_executed), True)
        raise LookupError


def handle(adapter, raw):
    reply = {"jsonrpc": "2.0", "id": None}
    try:
        request = json.loads(raw)
        if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or not isinstance(request.get("method"), str):
            raise ValueError
        if "id" not in request:
            if request["method"] == "notifications/initialized":
                adapter.dispatch(request["method"], {})
            return None
        if type(request["id"]) not in (str, int) or not isinstance(request.get("params", {}), dict):
            raise ValueError
        reply["id"] = request["id"]
        reply["result"] = adapter.dispatch(request["method"], request.get("params", {}))
    except (json.JSONDecodeError, UnicodeDecodeError, RecursionError):
        reply["error"] = {"code": -32700, "message": "Parse error"}
    except (TypeError, ValueError):
        reply["error"] = {"code": -32602, "message": "Invalid request or arguments"}
    except LookupError:
        reply["error"] = {"code": -32601, "message": "Method not found"}
    except (ServiceError, OSError):
        reply["error"] = {"code": -32603, "message": "Service unavailable"}
    return reply


def main():
    client = Client(os.environ.pop("MDO_SERVICE_KEY", ""),
                    os.environ.get("MDO_SERVICE_URL", "http://127.0.0.1:5391/service/v1"),
                    ca_file=os.environ.get("MDO_SERVICE_CA") or None)
    adapter = Adapter(client)
    while raw := sys.stdin.buffer.readline(LIMIT+1):
        if len(raw) > LIMIT:
            while raw and not raw.endswith(b"\n"):
                raw = sys.stdin.buffer.readline(LIMIT+1)
            raw = b""
        reply = handle(adapter, raw)
        if reply is not None:
            print(json.dumps(reply, separators=(",", ":")), flush=True)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError):
        sys.exit("Invalid service configuration or closed stdio stream")

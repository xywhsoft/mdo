"""Measure real read round trips on a disposable packed Home with a loopback peer."""
import argparse
import json
import os
import re
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_packed_home_lease import ROOT, request, site, start, stop, wait_bootstrap
from test_packed_queue_start_recovery import configure_model


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def response(number, paths):
    items = []
    for index, path in enumerate(paths):
        ident = f"{number}_{index}"
        items.append(dict(type="function_call", id="fc_"+ident, call_id="call_"+ident,
                          name="read", arguments=compact({"path": path}), status="completed"))
    if not items:
        items.append(dict(type="message", role="assistant", id="msg_"+str(number),
                          content=[dict(type="output_text", text="OK", annotations=[])], status="completed"))
    return dict(id=f"resp_{number}", object="response", model="fixture", status="completed",
                output=items, usage=dict(input_tokens=5000, output_tokens=5, total_tokens=5005,
                                        input_tokens_details=dict(cached_tokens=4000)))


def stream(obj):
    events = [("response.created", {"response": dict(obj, status="in_progress", output=[])})]
    for index, item in enumerate(obj["output"]):
        call = item["type"] == "function_call"
        initial = dict(item, status="in_progress", **({"arguments": ""} if call else {"content": []}))
        events.append(("response.output_item.added", dict(item=initial, output_index=index)))
        if call:
            for key in ("delta", "done"):
                arg = {"delta" if key == "delta" else "arguments": item["arguments"]}
                events.append(("response.function_call_arguments."+key,
                               dict(item_id=item["id"], output_index=index, **arg)))
        else:
            events.append(("response.output_text.delta", dict(item_id=item["id"], output_index=index,
                                                             delta="OK", content_index=0)))
        events.append(("response.output_item.done", dict(item=item, output_index=index)))
    events.append(("response.completed", {"response": obj}))
    return "".join(f"event: {k}\ndata: {compact(dict(v, type=k, sequence_number=i))}\n\n"
                   for i, (k, v) in enumerate(events, 1)).encode()


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append(body)
        n = len(self.server.calls)
        if self.server.before_response:
            self.server.before_response(n)
        obj = response(n, self.server.batches[n-1] if n <= len(self.server.batches) else [])
        obj["model"] = body["model"]
        if getattr(self.server, "usage_script", None):
            usage = self.server.usage_script[n - 1]
            if usage is None:
                del obj["usage"]
            else:
                obj["usage"] = usage
        data = stream(obj) if body.get("stream") else compact(obj).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if body.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def input_estimate(encoder, call):
    # Same category boundaries as the baseline. No transport envelopes,
    # generated output, cost adjustments or synthetic peer usage counters.
    def tokens(value):
        return len(encoder.encode_ordinary(value if isinstance(value, str) else compact(value)))

    result = dict(system=tokens(call.get("instructions") or ""), user=0,
                  tools=tokens(call["tools"]), calls=0, results=0, other=0)
    for item in call["input"]:
        role = item.get("role") or item.get("type")
        if role in ("developer", "system", "user"):
            content = item["content"]
            if isinstance(content, list):
                content = "".join(part.get("text", "") for part in content)
            result["user" if role == "user" else "system"] += tokens(content)
        elif role == "function_call":
            result["calls"] += tokens(item["name"]) + tokens(item["arguments"])
        elif role == "function_call_output":
            result["results"] += tokens(item["output"])
        else:
            result["other"] += tokens(item)
    result["total"] = sum(result.values())
    return result


def submit(server, port, prompt, batches, before_response=None):
    server.calls = []
    server.batches = batches
    server.before_response = before_response
    status, session = request(port, "POST", "/api/v1/sessions", dict(
        project_id="tester", title="Read fixture", agent_id="mdo.default", model_id="queue-fixture",
        protocol="openai-responses", reasoning_effort="none", max_output_tokens=1024))
    assert status == 201, status
    sid = session["data"]["id"]
    status, run = request(port, "POST", f"/api/v1/projects/tester/sessions/{sid}/runs",
                          dict(prompt=prompt, timeout_ms=30000), timeout=20)
    assert status == 202, status
    until = time.monotonic()+60
    while time.monotonic() < until:
        _, state = request(port, "GET", "/api/v1/runs/"+run["data"]["id"])
        if state["data"]["terminal"]:
            break
        time.sleep(.1)
    assert state["data"]["terminal"], state["data"]["state"]
    calls = server.calls
    assert len(calls) == len(server.batches)+1, len(calls)
    assert state["data"]["state"] == "succeeded", state["data"]["state"]
    return sid, calls


def run_case(server, port, home, project, files, width):
    names = list(files)
    for name, content in files.items():
        (project/name).write_bytes(content.encode())
    prompt = ("依次读完以下文件，读到末尾才看下一个，最后只回答 OK。" if width == 1 else
              "批量读完以下独立文件，最后只回答 OK。") + " ".join(names)
    sid, calls = submit(server, port, prompt, [names[i:i+width] for i in range(0, len(names), width)])
    assert all(d.get("instructions") == calls[0].get("instructions") for d in calls)
    assert all(d["tools"] == calls[0]["tools"] for d in calls)
    assert all(d["input"][:len(prev["input"])] == prev["input"] for prev, d in zip(calls, calls[1:]))
    assert "up to 4 read calls" in next(x["description"] for x in calls[0]["tools"] if x["name"] == "read")
    results = [m for m in calls[-1]["input"] if m["type"] == "function_call_output"]
    assert len(results) == len(names)
    for entry, name in zip(results, names):
        body = entry["output"]
        assert "eof=true" in body, body[-100:]
        lines = [m.group(1) for line in body.splitlines() if (m := re.match(r"^\d+: (.*)$", line))]
        assert lines == files[name].splitlines(), name
    journal = next(home.glob(f"sessions/*/{sid}/ui-events.jsonl"))
    done = [v for line in journal.read_bytes().splitlines() if (v := json.loads(line))["kind"] == 4]
    assert len(done) == len(calls)
    assert all(v["model_usage"]["cached_input_tokens"] == 4000 for v in done)
    assert done[-1]["model_usage"]["results_estimate"] > 0
    status, view = request(port, "GET", f"/api/v1/projects/tester/sessions/{sid}/conversation?limit=4")
    assert status == 200, status
    visible = [v for v in json.loads(view["data"]["items_json"]) if v["kind"] == "model_done"]
    assert visible, "no model usage in the chat projection"
    latest = visible[-1]["model_usage"]
    assert latest["cached_input_tokens"] == 4000 and latest["non_cached_input_tokens"] == 1000
    assert latest["results_estimate"] == done[-1]["model_usage"]["results_estimate"]
    assert all(latest[key + "_estimate"] > 0 for key in ("system", "user", "assistant", "tools"))
    print(names[0],len(files[names[0]].splitlines()),"lines; width",width,"requests",len(calls),
          "serialized input bytes",sum(len(compact(q["input"]).encode()) for q in calls))
    if server.encoder:
        rows = [input_estimate(server.encoder, call) for call in calls]
        print("o200k_base initial", rows[0], "cumulative", sum(row["total"] for row in rows),
              "last", rows[-1]["total"])
    return calls


def check_usage_presence(peer, port, home, project):
    (project / "presence.txt").write_text("usage fixture", encoding="utf-8")
    peer.usage_script = [
        dict(input_tokens=50, output_tokens=3, input_tokens_details=dict(cached_tokens=0),
             output_tokens_details=dict(reasoning_tokens=0)),
        dict(input_tokens=60, output_tokens=0),
        None,
    ]
    try:
        sid, _ = submit(peer, port, "Report three observations.", [["presence.txt"]] * 2)
    finally:
        peer.usage_script = None
    journal = next(home.glob(f"sessions/*/{sid}/ui-events.jsonl"))
    records = [v for line in journal.read_bytes().splitlines() if (v := json.loads(line))["kind"] == 4]
    assert len(records) == 3 and all(e["schema_version"] == 16 for e in records)
    status, view = request(port, "GET", f"/api/v1/projects/tester/sessions/{sid}/events")
    assert status == 200, status
    calls = [v for v in view["data"]["items"] if v["kind"] == "model_done"]
    assert len(calls) == 3
    for rows in (records, calls):
        zero, missing, unknown = (e["model_usage"] for e in rows)
        assert zero["cached_input_tokens"] == zero["reasoning_tokens"] == 0 and zero["reported"] == 43
        assert missing["reported"] == 3 and unknown["reported"] == 0
        assert all("cached_input_tokens" not in row and "non_cached_input_tokens" not in row and
                   "reasoning_tokens" not in row for row in (missing, unknown))
    assert calls[0]["model_usage"]["non_cached_input_tokens"] == 50
    assert calls[0]["total_tokens"] == 53 and calls[1]["output_tokens"] == 0
    assert all(field not in calls[2] for field in ("input_tokens", "output_tokens", "total_tokens"))
    print("Reported zero, absent cache, derived total and absent usage: PASS")


def check_repeated_reads(peer, port, project):
    source = project/"source.txt"
    original = "".join(f"原始内容 {i:03d}\n" for i in range(1, 81))
    source.write_bytes(original.encode())

    def replace_between_reads(n):
        if n == 3:
            source.write_bytes(original.replace("原始内容 030", "更新内容 030").encode())

    _, calls = submit(peer, port, "读三次 source.txt，核对外部变更。", [[source.name]] * 3,
                      replace_between_reads)
    results = [item["output"] for item in calls[-1]["input"] if item["type"] == "function_call_output"]
    assert len(results) == 3
    assert "30: 原始内容 030" in results[0] and "80: 原始内容 080" in results[0]
    assert "Unchanged since full read call call_1_0" in results[1]
    assert "30: 更新内容 030" in results[2] and "80: 原始内容 080" not in results[2]
    assert all(len(chunk) < len(results[0]) // 2 for chunk in results[1:])
    print("Repeated reads, unchanged reference and externally modified line: PASS")


def exercise(packed, base, peer):
    path, port = site(base, "local", packed)
    home = base/"mdo-home"
    project = base/"sample"
    project.mkdir()
    process = start(path, packed, home, dict(os.environ, USERPROFILE=str(base), USE_WEBVIEW="0",
                                             MDO_QUEUE_FIXTURE_KEY="loopback-only"))
    try:
        assert wait_bootstrap(process, port, path/"packed.log")[1]["data"]["ready"]
        configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1", "openai-responses", parallel=True)
        assert request(port, "POST", "/api/v1/projects",
                       dict(id="tester",name="sample",workspace_root=str(project)))[0] == 201
        for count in (40,100):
            files = {f"part{i}.py": "".join(f"def record_{i:02d}_{j:04d}(value: int) -> int:\n"
                     f"    return value * {j} + {i}\n\n" for j in range(1,count+1)) for i in range(1,7)}
            for width in (1,4):
                run_case(peer,port,home,project,files,width)
        chat = ROOT/"app/web/js/features/chat"
        modules = ("composer-add-menu","composer-agent","composer-files","conversation-history",
                   "conversation-page","extension-commands")
        files = {f"part{i}.js": (chat/(name+".js")).read_text(encoding="utf-8")
                 for i,name in enumerate(modules,1)}
        for width in (1, 4):
            run_case(peer,port,home,project,files,width)
        check_repeated_reads(peer, port, project)
        check_usage_presence(peer, port, home, project)
    finally:
        stop(process)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed",type=Path,required=True)
    parser.add_argument("--estimate", action="store_true", help="Count input using locally cached tiktoken o200k_base")
    args=parser.parse_args()
    encoder=None
    if args.estimate:
        import tiktoken
        encoder=tiktoken.get_encoding("o200k_base")
    with tempfile.TemporaryDirectory(prefix="mdo-tokens-") as temp:
        with ThreadingHTTPServer(("127.0.0.1",0),Peer) as peer:
            peer.encoder=encoder
            thread=threading.Thread(target=peer.serve_forever,daemon=True)
            thread.start()
            try:
                exercise(args.packed.resolve(),Path(temp),peer)
            finally:
                peer.shutdown()
                thread.join(3)
    print("Packed token economy: PASS")


if __name__=="__main__":
    main()

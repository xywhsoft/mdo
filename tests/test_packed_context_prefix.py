"""Compare every Responses input with its predecessor on a disposable packed server.

The loopback peer reports synthetic usage to keep the same active window. Never
interpret these counters as measured cache hits. Reports contain no model data.
"""
import argparse
import hashlib
import json
import os
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

import model_fixture
import test_packed_token_economy as fixture
from test_packed_home_lease import ROOT, request, site, start, stop, wait_bootstrap


def response(number, paths):
    data = fixture.response(number, paths)
    if paths:
        data["output"].insert(0, dict(type="reasoning", id=f"rs_{number}",
                                     summary=[], encrypted_content=f"opaque-{number}"))
    return data


def stream(data):
    if data["output"][0]["type"] != "reasoning":
        return fixture.stream(data)
    events = [("response.created", dict(response=dict(data, status="in_progress", output=[])))]
    for index, item in enumerate(data["output"]):
        initial = dict(item, arguments="", status="in_progress") if index else item
        events.append(("response.output_item.added", dict(output_index=index, item=initial)))
        if index:
            for kind, field in (("delta", "delta"), ("done", "arguments")):
                events.append(("response.function_call_arguments." + kind,
                               dict(output_index=index, item_id=item["id"], **{field: item["arguments"]})))
        events.append(("response.output_item.done", dict(output_index=index, item=item)))
    events.append(("response.completed", dict(response=data)))
    return "".join(f"event: {name}\ndata: {fixture.compact(dict(value, type=name, sequence_number=i))}\n\n"
                   for i, (name, value) in enumerate(events, 1)).encode()


class Peer(fixture.Peer):
    def do_POST(self):
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append(data)
        n = len(self.server.calls)
        paths = self.server.batches[n-1] if n <= len(self.server.batches) else []
        result = dict(response(n, paths), model=data["model"])
        body = stream(result) if data.get("stream") else fixture.compact(result).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream" if data.get("stream") else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def catalog():
    result = original_catalog()
    result["items"][0]["window"].update(context_tokens=500000, max_input_tokens=499999,
                                        max_output_tokens=32768, output_reserve_tokens=32768)
    return result


original_catalog = model_fixture.model_catalog


def submit_request(port, method, route, body=None, **kwargs):
    if route == "/api/v1/sessions" and body:
        body["max_output_tokens"] = 32768
    return request(port, method, route, body, **kwargs)


def generate_files(project):
    batches = [[f"src{k}_{j}.txt" for j in range(4)] for k in range(51)]
    for k, batch in enumerate(batches):
        for name in batch:
            if k < 38:
                (project/name).write_bytes("".join(
                    f'def line_{i:04d}(): return "{name} {"a"*44}"\n' for i in range(84)).encode())
            else:
                (project/name).write_bytes((project/batches[0][0]).read_bytes() + name.encode())
    return batches


def exercise(port, peer, batches, checkpoint):
    with patch.object(fixture, "request", submit_request):
        sid, calls = fixture.submit(peer, port, "Read the test fixtures in order and finish when instructed.",
                                    batches[:38])
    assert len(calls) == 39
    checkpoint(sid)
    peer.batches = batches[:38] + [[]] + batches[38:]
    status, run = request(port, "POST", f"/api/v1/projects/tester/sessions/{sid}/runs",
                          dict(prompt="Continue reading other fixtures.", timeout_ms=30000), timeout=20)
    assert status == 202, status
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        _, state = request(port, "GET", "/api/v1/runs/" + run["data"]["id"])
        if state["data"]["terminal"]:
            break
        time.sleep(.1)
    assert state["data"]["state"] == "succeeded", state["data"]["state"]
    assert len(calls) == 53, len(calls)
    return calls


def validate(calls):
    changes = []
    total = 0
    for i, call in enumerate(calls, 1):
        assert {k: v for k, v in call.items() if k != "input"} == {
            k: v for k, v in calls[0].items() if k != "input"}, i
        items = call["input"]
        assert [v["encrypted_content"] for v in items if v.get("type") == "reasoning"] == [
            f"opaque-{n}" for n in range(1, i) if n != 39], i
        outputs = [v["call_id"] for v in items if v.get("type") == "function_call_output"]
        if i > 1 and i != 40:
            delivered = [v["output"] for v in items if v.get("type") == "function_call_output"][-4:]
            assert len(delivered) == 4 and all("status: success" in s and "def line_0000()" in s
                                               for s in delivered), i
        assert outputs == [f"call_{n}_{j}" for n in range(1, i) if n != 39 for j in range(4)], i
        total += len(fixture.compact(items).encode())
        previous = calls[i-2]["input"] if i > 1 else []
        assert len(items) >= len(previous)
        changed = [j for j, old in enumerate(previous) if old != items[j]]
        if changed:
            j = changed[0]
            changes.append(dict(request=i, first=j, kind=items[j].get("type", items[j].get("role")), count=len(changed)))
    return dict(requests=len(calls), restart_after=39, input_bytes=total, changes=changes)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--packed", type=Path, default=ROOT/"mdo.exe")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    packed = args.packed.resolve()
    with tempfile.TemporaryDirectory(prefix="agent-prefix-") as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        root = Path(tmp)
        path, port = site(root, "local", packed)
        home, project = root/"mdo-home", root/"sample"
        project.mkdir()
        env = dict(os.environ, USERPROFILE=str(root), USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="loopback-only")
        proc = start(path, packed, home, env)

        def restart(sid):
            nonlocal proc
            stop(proc)
            assert (home/"sessions"/"tester"/sid/"ui-events.jsonl").is_file()
            proc = start(path, packed, home, env)
            assert wait_bootstrap(proc, port, path/"packed.log")[1]["data"]["ready"]
        try:
            wait_bootstrap(proc, port, path/"packed.log")
            with patch.object(model_fixture, "model_catalog", catalog):
                fixture.configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1",
                                        "openai-responses", parallel=True)
            assert request(port, "POST", "/api/v1/projects",
                           dict(id="tester", name="sample", workspace_root=str(project)))[0] == 201
            batches = generate_files(project)
            start_time = time.monotonic()
            calls = exercise(port, peer, batches, restart)
            seconds = round(time.monotonic() - start_time, 3)
            result = validate(calls)
            result.update(seconds=seconds, size=packed.stat().st_size,
                          sha256=hashlib.sha256(packed.read_bytes()).hexdigest())
            if args.report:
                args.report.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
            print(json.dumps(result))
            assert not result["changes"], result["changes"][0]
        finally:
            stop(proc)
            peer.shutdown()


if __name__ == "__main__":
    main()

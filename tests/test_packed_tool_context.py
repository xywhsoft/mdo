"""Install the example in a disposable packed Home, run a local model and read the original."""
import argparse
import base64
import sys

from test_packed_file_uploads import restore_backup, session_api
import json
from test_api_runtime import request as raw_request
import os
from pathlib import Path
import re
import shutil
import tempfile
import time
import threading
from http.server import ThreadingHTTPServer

import test_packed_token_economy as replay
from test_packed_home_lease import ROOT, request, site, start, stop, wait_bootstrap


def process_originals(port, peer, home, respond):
    call, wait = session_api(port)
    data = {"stdout": b"O"*131072+b"end-out", "stderr": b"E"*65536+b"end-err"}
    script = ("import sys;sys.stdout.buffer.write(b'O'*131072+b'end-out');"
              "sys.stderr.buffer.write(b'E'*65536+b'end-err');sys.exit(7)")

    def response(n, paths):
        obj = respond(n, paths)
        if n == 1:
            obj["output"][0].update(name="exec", arguments=replay.compact({
                "argv": [sys.executable, "-I", "-c", script], "timeout_ms": 10000,
                "max_output_bytes": 4096}))
        return obj

    replay.response = response
    peer.calls, peer.batches, peer.before_response = [], [["exec"]], None
    session, _ = call("POST", "/sessions", dict(project_id="tester", title="Process capture",
        agent_id="mdo.default", model_id="queue-fixture", protocol="openai-responses",
        reasoning_effort="none", permission_profile="full-access", max_output_tokens=1024), 201)
    prefix = "/projects/tester/sessions/" + session["id"]
    run, _ = call("POST", prefix + "/runs", dict(prompt="Collect two logs", timeout_ms=30000), 202)
    result = wait("/runs/" + run["id"], lambda r: r["terminal"])
    assert result["state"] == "succeeded" and len(peer.calls) == 2, result["state"]
    row = next(item["output"] for item in peer.calls[1]["input"] if item["type"] == "function_call_output")
    assert "exit_code" in row and "@results/process/" in row, row[:350]
    payload = json.loads(row[row.index("{"):])
    assert payload["exit_code"] == 7
    expected = {"artifacts/"+payload[name]["path"].removeprefix("@results/"): value
                for name, value in data.items()}
    _, headers = call("GET", prefix)
    branch, _ = call("POST", prefix + "/fork", dict(title="Verified logs"), 201, {"If-Match": headers["etag"]})
    code, _, archive = raw_request(port, "GET", "/api/v1"+prefix+"/backup")
    assert code == 200, (code, archive[:320])
    streams = {item["path"]: base64.b64decode(item["data"]) for item in json.loads(archive)["files"]
               if item["path"].startswith("artifacts/process/")}
    assert streams == expected, list(streams)
    restored = restore_backup(port, "tester", archive)
    for sid in (branch["id"], restored):
        directory = home/"sessions/tester"/sid
        for path, value in expected.items():
            assert (directory/path).read_bytes() == value
        assert not (directory/"artifacts/completed").exists()
        assert not any((directory/"artifacts/process").rglob("*.json"))
        assert raw_request(port,"GET",f"/api/v1/projects/tester/sessions/{sid}/backup")[0] == 200
    print("Packed process originals: fork, backup, restore, re-export and receipt isolation: PASS")


def background_originals(port, peer, home, respond):
    call, wait = session_api(port)
    expected = {}
    ids = []

    def response(n, paths):
        obj = respond(n, paths)
        if n == 1:
            for index, item in enumerate(obj["output"]):
                script = ("import sys;sys.stdout.buffer.write(b'O'*8192+b'out-%d');"
                          "sys.stderr.buffer.write(b'E'*4096+b'err-%d')" % (index, index))
                item.update(name="spawn", arguments=replay.compact({"argv": [sys.executable, "-I", "-c", script]}))
        elif n == 2:
            rows = [i["output"] for i in peer.calls[1]["input"] if i["type"] == "function_call_output"]
            for index, row in enumerate(rows):
                data = json.loads(row[row.index("{"):])
                ids.append(data["task_id"])
                for name, value in (("stdout", b"O"*8192+b"out-"), ("stderr", b"E"*4096+b"err-")):
                    key = "artifacts/" + data[name]["path"].removeprefix("@results/")
                    expected[key] = value + str(index).encode()
            obj["output"][0].update(name="wait", arguments=replay.compact(
                {"task_ids": ids, "mode": "all", "timeout_ms": 10000}))
        return obj

    replay.response = response
    peer.calls, peer.batches, peer.before_response = [], [["a", "b"], ["wait"]], None
    session, _ = call("POST", "/sessions", dict(project_id="tester", title="Background logs",
        agent_id="mdo.default", model_id="queue-fixture", protocol="openai-responses",
        reasoning_effort="none", permission_profile="full-access", max_output_tokens=1024), 201)
    prefix = "/projects/tester/sessions/" + session["id"]
    run, _ = call("POST", prefix + "/runs", dict(prompt="Wait for both processes", timeout_ms=30000), 202)
    result = wait("/runs/" + run["id"], lambda r: r["terminal"])
    assert result["state"] == "succeeded" and len(peer.calls) == 3 and len(set(ids)) == 2, result
    rows = [item["output"] for item in peer.calls[-1]["input"] if item["type"] == "function_call_output"]
    final = json.loads(rows[-1][rows[-1].index("{"):])
    assert final["ready"] and [t["task_id"] for t in final["tasks"]] == ids and all(
        t["finished"] and t["exit_code"] == 0 for t in final["tasks"]), final
    _, headers = call("GET", prefix)
    branch, _ = call("POST", prefix + "/fork", dict(title="Background logs copy"), 201, {"If-Match": headers["etag"]})
    code, _, archive = raw_request(port, "GET", "/api/v1"+prefix+"/backup")
    assert code == 200, (code, archive[:350])
    files = {f["path"]: base64.b64decode(f["data"]) for f in json.loads(archive)["files"]}
    entries = [e for e in json.loads(files["snapshot.json"])["entries"] if e["role"] == 3]
    assert all("result_ref" not in entry for entry in entries[:2])
    assert len(entries) == 3 and len(entries[-1]["result_ref"]["assets"]) == 4
    assert {k: v for k, v in files.items() if k.startswith("artifacts/process/")} == expected
    restored = restore_backup(port, "tester", archive)
    for sid in (branch["id"], restored):
        directory = home/"sessions/tester"/sid
        assert all((directory/key).read_bytes() == value for key, value in expected.items())
        assert not (directory/"artifacts/completed").exists()
        assert raw_request(port,"GET",f"/api/v1/projects/tester/sessions/{sid}/backup")[0] == 200
    print("Packed background logs: mutable launch, terminal wait, four original streams, fork and restore PASS")


def exercise(packed, base, peer):
    path, port = site(base, "local", packed)
    home = base/"mdo-home"
    project = base/"sample"
    project.mkdir()
    shutil.copytree(ROOT/"examples/tools/context-report", home/"tools/context-report")
    env = dict(os.environ, USERPROFILE=str(base), USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="loopback-only")
    process = start(path, packed, home, env)
    respond = replay.response
    try:
        assert wait_bootstrap(process, port, path/"packed.log")[1]["data"]["ready"]
        status, result = request(port, "GET", "/api/v1/modules")
        assert status == 200 and any(t["id"] == "context_report" for t in result["data"]["tools"]), str(result)[-600:]
        replay.configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1", "openai-responses", parallel=True)
        assert request(port, "POST", "/api/v1/projects",
                       dict(id="tester", name="sample", workspace_root=str(project)))[0] == 201

        def response(number, paths):
            output = respond(number, paths)
            if number <= 5:
                output["output"][0].update(name="context_report", arguments="{}")
            if number in (6, 7):
                output["output"][0]["arguments"] = replay.compact({
                    "path": paths[0], "start_line": 1 if number == 6 else 41,
                    "max_lines": 40, "max_bytes": 8192})
            return output

        def read_original(n):
            if n == 6:
                rows = [x["output"] for x in peer.calls[-1]["input"] if x["type"] == "function_call_output"]
                match = re.search(r"@results/[\w./-]+", rows[0])
                peer.batches[5] = peer.batches[6] = [match.group(0) if match else "unavailable.txt"]

        replay.response = response
        sid, calls = replay.submit(peer, port, "Run reports and inspect the original", [["sample"] for _ in range(7)], read_original)
        rows = [x["output"] for x in calls[-1]["input"] if x["type"] == "function_call_output"]
        assert len(rows) == 7, rows
        originals = []
        for idx, row in enumerate(rows[:5]):
            assert '"passed":80' in row and "@results/" in row and "Case 080" not in row, row[:300]
            locator = re.search(r"@results/([\w./-]+)", row).group(1)
            originals.append("artifacts/" + locator)
            raw = (home / "sessions/tester" / sid / originals[-1]).read_text(encoding="utf-8")
            assert len(raw) > 12288 and "Case 001: PASS" in raw and "Case 080: PASS" in raw
            first = [x["output"] for x in calls[idx+1]["input"] if x["type"] == "function_call_output"]
            assert first[-1] == row, "a later call rewrote an earlier tool result"
        assert all(later["input"][:len(before["input"])] == before["input"]
                   for before, later in zip(calls, calls[1:]))
        assert re.findall(r"Case (\d+): PASS", rows[-2] + rows[-1]) == [f"{n:03d}" for n in range(1, 81)], [s[:190] for s in rows[-2:]]
        assert not (home/"sessions/tester"/sid/"tool-context").exists()
        api = f"/api/v1/projects/tester/sessions/{sid}"
        status, _, raw = raw_request(port, "GET", api+"/backup")
        assert status == 200, (status,raw[:300])
        files = [v["path"] for v in json.loads(raw)["files"]]
        assert set(originals) <= set(files), files
        assert not any(p.startswith(("tool-context/", "artifacts/completed/")) for p in files)
        _, headers, _ = raw_request(port, "GET", api)
        fork = dict(title="Earlier reports", through_sequence=6, client_session_id="c"*32)
        status, _, raw = raw_request(port, "POST", api+"/fork", body=json.dumps(fork).encode(),
            headers={"Content-Type":"application/json","If-Match":headers["etag"]})
        assert status == 201, (status,raw[:300])
        branch = home/"sessions/tester"/json.loads(raw)["data"]["id"]
        copied = [name for name in originals if (branch/name).is_file()]
        assert copied == originals[:2], (copied, originals)
        for item in copied:
            assert (branch/item).read_bytes() == (home/"sessions/tester"/sid/item).read_bytes()
        events = [json.loads(line) for line in (branch/"ui-events.jsonl").read_text(encoding="utf8").splitlines()]
        assert [e["artifact_path"] for e in events if e["artifact_path"]] == copied, events[-1]
        assert not any(e["tool_call_id"] == "call_3_0" for e in events)
        assert raw_request(port, "GET", f"/api/v1/projects/tester/sessions/{branch.name}/backup")[0] == 200
        # Corruption late in the copy must roll back all earlier files, including directories.
        damaged = home/"sessions/tester"/sid/originals[1]
        saved = damaged.read_bytes()
        damaged.write_bytes(b"!" + saved[1:])
        try:
            failed = dict(fork, client_session_id="d"*32)
            status, _, raw = raw_request(port, "POST", api+"/fork", body=json.dumps(failed).encode(),
                headers={"Content-Type":"application/json","If-Match":headers["etag"]})
            assert status >= 400, (status, raw[:190])
            assert not (branch.parent/failed["client_session_id"]).exists()
            assert raw_request(port, "GET", api+"/backup")[0] >= 400
        finally:
            damaged.write_bytes(saved)
        assert not (branch/"artifacts/completed").exists()
        # Reopen the actual packed Home and let the next request rebuild its cache.
        stop(process)
        replay.response = respond
        peer.before_response = None
        peer.calls, peer.batches = [], []
        process = start(path, packed, home, env)
        assert wait_bootstrap(process, port, path/"packed.log")[1]["data"]["ready"]
        status, run = request(port,"POST",api+"/runs",dict(prompt="Report the outcome",timeout_ms=30000))
        assert status == 202, status
        until = time.monotonic()+30
        while time.monotonic() < until:
            _, state = request(port,"GET","/api/v1/runs/"+run["data"]["id"])
            if state["data"]["terminal"]:
                break
            time.sleep(.1)
        assert state["data"]["state"] == "succeeded"
        assert len(peer.calls) == 1
        first = next(x["output"] for x in peer.calls[0]["input"] if x["type"]=="function_call_output")
        assert first == rows[0]
        assert not (home/"sessions/tester"/sid/"tool-context").exists()
        print("Packed tool preview and read-back: PASS", len(rows[0]), "chars, 80 lines verified")
        process_originals(port, peer, home, respond)
        background_originals(port, peer, home, respond)
    finally:
        replay.response = respond
        stop(process)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packed", type=Path, required=True)
    packed = parser.parse_args().packed.resolve()
    with tempfile.TemporaryDirectory(dir=ROOT/".build", prefix="packed-context-") as temp:
        with ThreadingHTTPServer(("127.0.0.1", 0), replay.Peer) as peer:
            thread = threading.Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                exercise(packed, Path(temp), peer)
            finally:
                peer.shutdown()
                thread.join()


if __name__ == "__main__":
    main()

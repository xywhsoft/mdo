"""Install the example in a disposable packed Home, run a local model and read the original."""
import argparse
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
            if number == 6:
                output["output"][0]["arguments"] = replay.compact({"path":paths[0], "max_bytes":8192, "max_lines":100})
            return output

        def read_original(n):
            if n == 6:
                rows = [x["output"] for x in peer.calls[-1]["input"] if x["type"] == "function_call_output"]
                match = re.search(r"Full result: read (@results/[\w./-]+)", rows[0])
                peer.batches[5] = [match.group(1) if match else "unavailable.txt"]

        replay.response = response
        sid, calls = replay.submit(peer, port, "Run reports and inspect the original", [["sample"] for _ in range(6)], read_original)
        rows = [x["output"] for x in calls[-1]["input"] if x["type"] == "function_call_output"]
        assert len(rows) == 6 and '"passed":80' in rows[0] and "@results/" in rows[0], [v[:140] for v in rows]
        earlier = [x["output"] for x in calls[-2]["input"] if x["type"] == "function_call_output"]
        assert all("Case 080: PASS" in r for r in earlier[1:5]), [v[:120] for v in earlier]
        assert all("Case 080: PASS" in r for r in rows[2:5])
        assert "Case 001: PASS" in rows[-1] and "Case 080: PASS" in rows[-1], rows[-1][:200]
        assert len(list((home/"sessions/tester"/sid/"tool-context").glob("*.json"))) == 5
        api = f"/api/v1/projects/tester/sessions/{sid}"
        status, _, raw = raw_request(port, "GET", api+"/backup")
        assert status == 200, (status,raw[:300])
        files = [v["path"] for v in json.loads(raw)["files"]]
        assert sum(p.startswith("tool-context/") for p in files) == 5
        assert sum("-history-" in p for p in files) == 1
        _, headers, _ = raw_request(port, "GET", api)
        fork = dict(title="Earlier reports", through_sequence=6, client_session_id="c"*32)
        status, _, raw = raw_request(port, "POST", api+"/fork", body=json.dumps(fork).encode(),
            headers={"Content-Type":"application/json","If-Match":headers["etag"]})
        assert status == 201, (status,raw[:300])
        branch = home/"sessions/tester"/json.loads(raw)["data"]["id"]
        copied = list((branch/"tool-context").glob("*.json"))
        assert len(copied) == 2, len(copied)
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
        assert "Full result: read @results/" in first and "Case 080" not in first
        assert len(list((home/"sessions/tester"/sid/"tool-context").glob("*.json"))) == 5
        print("Packed Tool Context: PASS", len(earlier[1]), "->", len(rows[0]), "chars, read-back verified")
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

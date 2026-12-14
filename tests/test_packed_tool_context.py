"""Install the example in a disposable packed Home, run a local model and read the original."""
import argparse
import os
from pathlib import Path
import re
import shutil
import tempfile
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

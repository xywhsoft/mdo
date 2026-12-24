"""Questions must be scoped, single-use and distinct across restarts."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler
import json
from pathlib import Path

from service_fixture import isolated, until
from test_api_runtime import request
from test_service_submission_runtime import two_workers


class AskingModel(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        type(self).calls.append(body)
        ask = len(self.calls) % 2 == 1
        message = {"role": "assistant", "content": "Done."}
        if ask:
            message = {"role": "assistant", "content": None, "tool_calls": [{
                "id": "ask-call-" + str(len(self.calls)), "type": "function",
                "function": {"name": "ask", "arguments": json.dumps({
                    "question": "Which route?", "options": ["A", "B"]})}}]}
        raw = json.dumps({"id": "ask-test", "model": body["model"],
            "choices": [{"index": 0, "message": message,
                         "finish_reason": "tool_calls" if ask else "stop"}],
            "usage": {"prompt_tokens": 20, "completion_tokens": 2}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def check(host):
    with isolated(host, handler=AskingModel, prepare=two_workers) as f:
        session = f.session()
        path = "/projects/default/sessions/" + session
        other = "/projects/default/sessions/" + f.session()
        old = None
        for i in range(2):
            run = f.ui("POST", path + "/runs", {"prompt": f"ask once {i}"}, 202)["id"]
            question = until(lambda: f.ui("GET", path + "/asks")["items"])[0]
            listing = f.ui("GET", "/runs")["items"]
            assert [r["id"] for r in listing if r.get("attention") == "question"] == [run]
            qid = str(question["id"])
            assert 0 < question["id"] < 2**53
            assert 0 < question["expires_at"] - question["created_at"] <= 4 * 3600 * 10**6
            assert f.ui("PUT", other + "/asks/" + qid, {"answer": "A"}, 404)["code"] == "ask_not_found"
            if old:
                assert old != qid
                assert f.ui("PUT", path + "/asks/" + old, {"answer": "stale"}, 404)["code"] == "ask_not_found"

            def submit(answer):
                method = "PUT"
                target = path + "/asks/" + qid
                body = {"answer": answer}
                if answer == "B":
                    method = "POST"
                    target = "/application/call"
                    body = {"method": "product.projects.by_project.sessions.by_session.asks.by_ask.put",
                            "params": {"path": {"project": "default", "session": session, "ask": qid},
                                       "body": body}}
                status, _, raw = request(f.port, method, "/api/v1" + target,
                    body=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
                return status, json.loads(raw).get("error", {}).get("code")

            with ThreadPoolExecutor(max_workers=2) as pool:
                results = list(pool.map(submit, ["A", "B"]))
            assert sorted(results) == [(200, None), (409, "decision_conflict")], results
            assert f.finished(run)["state"] == "succeeded"
            assert not f.ui("GET", path + "/asks")["items"]
            assert all(not r.get("attention") for r in f.ui("GET", "/runs")["items"])
            old = qid
            if not i:
                f.stop()
                f.start()
        assert len(f.model.calls) == 4
        print("Racing SDK/UI answers, expiry, wrong session and pre-restart ID isolation PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

"""Freeze UI, SDK, native queue and durable evidence before moving dispatch."""
import argparse
import json
from pathlib import Path

from service_fixture import isolated, until
from test_api_runtime import session_events


def check(host):
    with isolated(host) as f:
        create = {"project_id": "default", "title": "Service QA", "agent_id": "mdo.default",
                  "model_id": "queue-fixture", "protocol": "openai-chat-completions",
                  "reasoning_effort": "none", "client_session_id": "9" * 32}
        new = f.sdk("session.create", {"body": create})
        assert new["status"] == 201 and new["transport"] == "native"
        session = new["data"]["id"]
        assert session == create["client_session_id"]
        assert f.ui("POST", "/sessions", create)["id"] == session
        replay = f.sdk("session.create", {"body": create})
        assert replay["status"] == 200 and replay["revision"] == new["revision"]
        assert new["revision"].startswith('"mdo-session-' + session)
        assert f.sdk("session.create", {"body": {**create, "title": "different"}}, 409)[
            "code"] == "session_create_conflict"
        path = "/projects/default/sessions/" + session
        ids = dict(project="default", session=session)
        for body, expected, code in (
            ({"prompt": ""}, 422, "run_start_invalid"),
            ({"prompt": "hello", "timeout_ms": -1}, 422, "run_start_invalid"),
            ({"prompt": "hello", "unknown": True}, 422, "run_start_invalid"),
            ({"prompt": "hello", "queue_item_id": "e"*32}, 409, "queue_run_conflict"),
        ):
            assert f.ui("POST", path + "/runs", body, expected)["code"] == code
            assert f.sdk("run.start", dict(path=ids, body=body), expected)["code"] == code
        assert f.ui("POST", path + "/runs", {"prompt": "no token"}, 428,
                    read_write_token=False)["code"] == "write_token_required"
        assert not f.model.calls

        # One physical turn, two competing callers and one native follow-up.
        f.model.hold = True
        first = f.ui("POST", path + "/runs", {"prompt": "ui-turn-1"}, 202)
        assert f.model.started.wait(5)
        assert f.sdk("run.start", dict(path=ids, body={"prompt": "busy"}), 409)["code"] == "session_busy"
        queued = path + "/queue"
        item = "7"*32
        f.ui("POST", queued, {"id": item, "text": "queue-turn-2", "managed": True, "first": False}, 201)
        f.model.release.set()
        assert f.finished(first["id"])["state"] == "succeeded"
        until(lambda: not f.ui("GET", queued)["items"])
        receipt = f.ui("GET", queued + "/" + item)
        assert f.finished(receipt["run_id"])["state"] == "succeeded"
        duplicate = dict(path=ids, body={"prompt": "queue-turn-2", "queue_item_id": item})
        assert f.sdk("run.start", duplicate, 409)["code"] == "queue_run_started"

        third = f.sdk("run.start", dict(path=ids, body={"prompt": "sdk-turn-3"}))
        assert third["transport"] == "native" and third["status"] == 202
        run = third["data"]["id"]
        result = f.finished(run)
        assert result["final_text"] == "Done." and result["model_calls"] == 1
        assert f.sdk("run.get", {"path": {"run": run}})["data"] == result
        history = f.ui("GET", path + "/conversation")
        assert f.sdk("session.history", {"path": ids})["data"]["items_hash"] == history["items_hash"]
        # A stale delta request returns a new base. A positional scan or
        # raw event cursor on the wrong journal must instead be rejected.
        reset = f.ui("GET", path + "/conversation?after=1&epoch=" + "0" * 64)
        assert not reset["delta"] and reset["epoch"] == history["epoch"]
        for endpoint in ("/conversation", "/events"):
            wrong_epoch = endpoint + "?epoch=" + "0" * 64
            if endpoint == "/conversation":
                wrong_epoch += "&scan_before=0"
            assert f.ui("GET", path + wrong_epoch, expected=409)["code"] == "conversation_changed"
            assert f.ui("GET", path + endpoint + "?limit=0", expected=400)["code"] == "invalid_query"
        items = json.loads(history["items_json"])
        for text in ("ui-turn-1", "queue-turn-2", "sdk-turn-3"):
            assert text in str(items), text
        assert len(f.model.calls) == 3
        events = session_events(f.port, "/api/v1" + path)
        assert events
        f.stop()
        f.start()
        assert f.ui("GET", queued + "/" + item)["run_id"] == receipt["run_id"]
        assert json.loads(f.ui("GET", path + "/conversation")["items_json"]) == items
        assert session_events(f.port, "/api/v1" + path) == events
        assert len(f.model.calls) == 3
        print("UI, SDK and native queue: three starts, one per intent, restart replay PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

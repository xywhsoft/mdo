"""Replay one pending submission over UI and SDK, then check durable consumption."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path

from service_fixture import isolated, until
from test_api_runtime import request


def two_workers(f):
    config = json.loads(f.config.read_text(encoding="utf-8"))
    config.setdefault("engine", {})["workers"] = 2
    f.config.write_text(json.dumps(config), encoding="utf-8")


def check(host):
    with isolated(host, prepare=two_workers) as f:
        session = f.session()
        path = "/projects/default/sessions/" + session
        queue = path + "/queue"
        f.model.hold = True
        initial = f.ui("POST", path + "/runs", {"prompt": "hold the worker"}, 202)
        assert f.model.started.wait(5)
        key = "a" * 32
        body = {"id": key, "text": "one follow-up", "first": False, "managed": True}
        sdk_name = "product.projects.by_project.sessions.by_session.queue.post"
        params = {"path": {"project": "default", "session": session}, "body": body}

        def send(i):
            if i % 2:
                result = f.sdk(sdk_name, params)
                status, data = result["status"], result["data"]
            else:
                status, _, raw = request(f.port, "POST", "/api/v1" + queue,
                    body=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
                assert status in (200, 201), status
                data = json.loads(raw)["data"]
            assert [item["id"] for item in data["items"]] == [key]
            return status

        with ThreadPoolExecutor(max_workers=8) as pool:
            statuses = list(pool.map(send, range(100)))
        assert statuses.count(201) == 1 and statuses.count(200) == 99
        read = f.sdk(sdk_name[:-4] + "get", {"path": params["path"]})
        assert read["data"] == f.ui("GET", queue)
        assert f.ui("POST", queue, {**body, "text": "different"}, 409)["code"] == "queue_id_conflict"
        assert len(f.model.calls) == 1
        f.model.release.set()
        assert f.finished(initial["id"])["state"] == "succeeded"
        until(lambda: not f.ui("GET", queue)["items"])
        receipt = f.ui("GET", queue + "/" + key)
        assert f.finished(receipt["run_id"])["state"] == "succeeded"
        # A lost acknowledgement can cause a stop to arrive after its
        # successor has entered the queue. Never stop or pause that successor.
        later = {**body, "id": "b" * 32, "text": "held", "stage": True, "hold_for_edit": True}
        f.ui("POST", queue, later, 201)
        before = f.ui("GET", queue)
        late = f.ui("POST", queue + "/" + key + "/cancel")
        assert late["phase"] == "completed" and not late["cancel_requested"], late
        assert f.ui("GET", queue) == before
        f.ui("POST", queue + "/" + later["id"] + "/cancel")
        f.stop()
        f.start()
        assert f.ui("POST", queue, body, 409)["code"] == "queue_item_consumed"
        assert f.sdk(sdk_name, params, 409)["code"] == "queue_item_consumed"
        assert f.ui("GET", queue + "/" + key)["run_id"] == receipt["run_id"]
        assert len(f.model.calls) == 2
        print("100 concurrent UI/SDK submissions, one queue admission and one follow-up PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

"""Conservative batched pending cleanup, lower limits and cancellation evidence."""
import argparse
import json
from pathlib import Path

from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import cancel, finished, submit, task


def cancelling(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        change(f, "update_app", app_id=app["id"], max_pending=1)
        change(f, "configure", enabled=True, port=port)
        f.model.hold = True
        running = submit(port, key, "start", dict(input="one"))
        assert f.model.started.wait(5)
        sid, run = running["session_id"], running["run_id"]
        # Freeze the interval between publishing the fence and stopping the runner.
        path = f.home / "sessions/default" / sid / "queue-cancellations" / (run + ".json")
        path.parent.mkdir(exist_ok=True)
        path.write_text(json.dumps(dict(schema_version=1, id=run, after_event_id=0)), encoding="utf8")
        assert task(port, key, run)["status"] == "cancelling"
        body = dict(input="two", session_id=sid)
        assert submit(port, key, "next", body, 429)["error"]["code"] == "application_busy"
        assert [r["run_id"] for r in change(f, "pending", app_id=app["id"])["items"]] == [run]
        cancel(port, key, run)
        f.model.release.set()
        assert finished(port, key, run)["status"] == "cancelled"
        assert submit(port, key, "next", dict(body, wait_ms=8000), 200)["status"] == "succeeded"
        assert len(f.model.calls) == 2
        print("PASS live cancellation holds capacity until terminal")


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        aid = app["id"]
        change(f, "configure", enabled=True, port=port)
        first = submit(port, key, "first", dict(input="first", wait_ms=8000), 200)
        sid = first["session_id"]
        index = f.home / "service/apps" / aid / "pending.json"

        def enqueue(i, expected=202):
            return submit(port, key, f"next-{i}", dict(input=str(i), session_id=sid), expected)

        f.model.hold = True
        ids = [enqueue(1)["run_id"]]
        assert f.model.started.wait(5)
        ids.extend(enqueue(i)["run_id"] for i in range(2, 32))
        cancel(port, key, ids[-1])
        assert finished(port, key, ids[-1])["status"] == "cancelled"
        assert json.loads(index.read_bytes())["items"] == [first["run_id"], *ids]
        assert {row["run_id"] for row in change(f, "pending", app_id=aid)["items"]} == set(ids[:-1])
        last = enqueue(32)["run_id"]
        assert json.loads(index.read_bytes()) == dict(total=33, items=[*ids[:-1], last])
        change(f, "update_app", app_id=aid, max_pending=31)
        assert enqueue(33, 429)["error"]["code"] == "application_busy"
        assert enqueue(1)["run_id"] == ids[0]
        cancel(port, key, last)
        assert finished(port, key, last)["status"] == "cancelled"
        path = f.home / "sessions/default" / sid / "queue-cancellations" / (last + ".json")
        valid = path.read_bytes()
        prior = index.read_bytes()
        for invalid in (b"{", valid.replace(last.encode(), ids[0].encode())):
            path.write_bytes(invalid)
            assert task(port, key, last, 503)["error"]["code"] == "queue_unavailable"
            assert enqueue(33, 429)["error"]["code"] == "application_busy"
            assert index.read_bytes() == prior
        path.write_bytes(valid)
        replacement = enqueue(33)["run_id"]
        assert json.loads(index.read_bytes()) == dict(total=34, items=[*ids[:-1], replacement])
        assert len(f.model.calls) == 2
        f.model.release.set()
        assert finished(port, key, replacement)["status"] == "succeeded"
        assert len(f.model.calls) == 32
        assert not change(f, "pending", app_id=aid)["items"]
        print("PASS batch sweep, full recheck, damaged fences, stable index and final drain")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    host = parser.parse_args().host
    cancelling(host)
    check(host)

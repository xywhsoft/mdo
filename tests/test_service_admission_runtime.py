"""Full app admission must not create sessions or use up a shared excerpt."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path

from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import cancel, finished, http, submit


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        aid = app["id"]
        change(f, "update_app", app_id=aid, max_pending=2)
        change(f, "configure", enabled=True, port=port)
        local = f.session()
        version = change(f, "bindings", app_id=aid)["consent_revision"]
        shared = change(f, "share", app_id=aid, session_id=local, mode="control", confirm=True,
                        consent_revision=version, context="selected passage")["session_id"]
        f.model.hold = True
        original = dict(input="one", external_id="original")
        first = submit(port, key, "first", original)
        assert f.model.started.wait(5)
        second = submit(port, key, "second", dict(input="two", session_id=first["session_id"]))
        directory = f.home / "service/apps" / aid

        def inventory():
            return ((directory / "sessions.json").read_bytes(),
                    (directory / "pending.json").read_bytes(),
                    set((directory / "intents/submit").glob("*.json")),
                    set((f.home / "sessions/default").glob("*/meta.json")),
                    set((f.home / "workbench-baselines/default/sessions").glob("*.json")))

        before = inventory()
        bodies = [dict(input="busy", external_id=f"overflow-{i}") for i in range(6)]
        bodies += [dict(input="anonymous"), dict(input="shared", session_id=shared)]

        def reject(i):
            error = submit(port, key, f"busy-{i}", bodies[i], 429)["error"]
            assert error["code"] == "application_busy" and error["retryable"]
            assert not error["may_have_executed"]

        with ThreadPoolExecutor(4) as pool:
            list(pool.map(reject, range(len(bodies))))
        assert inventory() == before
        assert submit(port, key, "first", original)["run_id"] == first["run_id"]
        submit(port, key, "first", dict(original, input="changed"), 409)
        # A separate explicit session creation needs no execution slot.
        http(port, key, "/service/v1/sessions", 201, method="POST", body={}, idem="explicit")
        cancel(port, key, second["run_id"])
        assert finished(port, key, second["run_id"])["status"] == "cancelled"
        replacement = submit(port, key, "replacement", dict(input="accepted", session_id=shared))
        reject(0)
        f.model.release.set()
        for job in (first, replacement):
            assert finished(port, key, job["run_id"])["status"] == "succeeded"
        assert len(f.model.calls) == 2 and "selected passage" in json.dumps(f.model.calls[-1])
        f.stop()
        f.start()
        assert submit(port, key, "first", original, 200)["run_id"] == first["run_id"]
        accepted = submit(port, key, "busy-0", bodies[0])
        assert finished(port, key, accepted["run_id"])["status"] == "succeeded"
        assert submit(port, key, "busy-0", bodies[0], 200)["run_id"] == accepted["run_id"]
        assert len(f.model.calls) == 3
        assert json.loads((directory / "pending.json").read_bytes())["total"] == 4
        assert not change(f, "pending", app_id=aid)["items"]
        print("PASS busy admission, replay, cancellation, shared excerpt and restart")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

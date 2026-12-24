"""Measure how a single real terminal run lookup scales with dormant app bindings."""
import argparse
import json
from pathlib import Path

from bench_service_concurrency import measure
from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import submit, task


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        change(f, "update_app", app_id=app["id"], requests_per_minute=6000)
        change(f, "configure", enabled=True, port=port)
        body = dict(input="fixture", external_id="live", wait_ms=8000)
        run = submit(port, key, "main", body, 200)
        assert run["status"] == "succeeded"
        path = f.home / "service/apps" / app["id"] / "sessions.json"
        original = json.loads(path.read_bytes())
        entry, = original["items"]

        def read(_):
            view = task(port, key, run["run_id"])
            assert view["session_id"] == run["session_id"] and view["status"] == "succeeded"

        for total in (1, 128, 1024, 4096, 8192):
            f.stop()
            # Simulate retained bindings only. No fabricated sessions are opened.
            rows = [entry] + [dict(entry, session_id=f"5e7a1ce0{i:024x}", external_id=f"old-{i}")
                              for i in range(1, total)]
            path.write_text(json.dumps(dict(original, items=rows), separators=(",", ":")), encoding="utf8")
            f.start()
            print(json.dumps(dict(bindings=total, size_bytes=path.stat().st_size)), flush=True)
            for _ in range(4):
                read(0)
            for clients in (1, 8):
                measure("read_completed", clients, 48, read)
        # An optimized read must still observe a changed ownership grant.
        revision = change(f, "bindings", app_id=app["id"])["consent_revision"]
        change(f, "takeover", app_id=app["id"], consent_revision=revision, session_id=run["session_id"])
        assert task(port, key, run["run_id"], 409)["error"]["code"] == "session_taken_over"
        assert len(f.model.calls) == 1
        print(json.dumps(dict(takeover_observed=True)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    check(parser.parse_args().host)

"""Rejected service bindings must not persist intents, reservations or orphan sessions."""
import argparse
import json
from pathlib import Path

from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import http, submit


def fixture(document, limit, free=96):
    live, = document["items"]
    rows = [live]
    def encode():
        return json.dumps(dict(document, items=rows), separators=(",", ":")).encode()

    if limit == "count":
        rows.extend(dict(live, session_id=f"5e7a1ce0{i:024x}", external_id=f"old-{i}")
                    for i in range(1, 8192))
    else:
        # All excerpts stay within 16 KiB. Leave room for a bare reservation
        # but too little for a completed binding with its creation metadata.
        target = 4 * 1024 * 1024 - free
        rows.extend(dict(live, session_id=f"5e7a1ce0{i:024x}", mode="continue", context="")
                    for i in range(1, 257))
        remaining = target - len(encode())
        for row in rows[1:]:
            row["context"] = "x" * min(remaining, 16384)
            remaining -= len(row["context"])
        assert len(encode()) == target
    return encode()


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, _, key = provision(f)
        change(f, "configure", enabled=True, port=port)
        local = f.session()
        body = dict(input="original", wait_ms=8000)
        run = submit(port, key, "original", body, 200)
        assert run["status"] == "succeeded"
        root = f.home / "service/apps" / app["id"]
        bindings = root / "sessions.json"
        original = json.loads(bindings.read_bytes())

        def state():
            return (bindings.read_bytes(), set((root / "intents").glob("*/*.json")),
                    set((f.home / "sessions/default").glob("*/meta.json")),
                    set((f.home / "workbench-baselines/default/sessions").glob("*.json")))

        for limit in ("count", "bytes"):
            f.stop()
            bindings.write_bytes(fixture(original, limit))
            f.start()
            before = state()
            assert submit(port, key, "original", body, 200)["run_id"] == run["run_id"]
            assert http(port, key, "/service/v1/sessions/" + run["session_id"])["status"] == "active"
            errors = [
                submit(port, key, limit, dict(input="new"), 409),
                http(port, key, "/service/v1/sessions", 409, method="POST", body={}, idem=limit),
            ]
            assert all(e["error"]["code"] == "session_limit" for e in errors)
            revision = change(f, "bindings", app_id=app["id"])["consent_revision"]
            error = change(f, "share", 409, app_id=app["id"], session_id=local, mode="continue",
                           consent_revision=revision, confirm=True, context="selected")
            assert error["code"] == "session_limit"
            assert state() == before, limit
            assert len(f.model.calls) == 1
            print("PASS binding limit", limit, "and replay without partial publish")

        # The same raw length can require twice the space on disk.
        f.stop()
        bindings.write_bytes(fixture(original, "bytes", free=24 * 1024))
        f.start()
        before = state()
        revision = change(f, "bindings", app_id=app["id"])["consent_revision"]
        fields = dict(app_id=app["id"], session_id=local, mode="continue",
                      consent_revision=revision, confirm=True)
        error = change(f, "share", 409, context='"' * 14336, **fields)
        assert error["code"] == "session_limit" and state() == before
        shared = change(f, "share", context="x" * 14336, **fields)
        assert shared["session_id"] != local
        change(f, "unshare", app_id=app["id"], session_id=shared["session_id"],
               consent_revision=shared["consent_revision"])
        assert len(f.model.calls) == 1 and bindings.stat().st_size <= 4 * 1024 * 1024
        print("PASS escaped size, near-limit share and revocation")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

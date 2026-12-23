"""Private control-plane tests. No real keys, accounts or external requests."""
import argparse
import hashlib
from pathlib import Path

from service_fixture import isolated

ADMIN = "/connector/service"


def change(f, action, expected=200, **fields):
    revision = f.ui("GET", ADMIN)["revision"]
    return f.ui("POST", ADMIN, {"action": action, "revision": revision, **fields}, expected)


def provision(f, name="Test", scopes=None):
    app = change(f, "create_app", name=name, model_id="queue-fixture",
                 scopes=scopes or ["read", "submit", "cancel", "answer"])["applications"][-1]
    result = change(f, "issue_key", app_id=app["id"], name="test")
    return app, result["keys"][-1]["id"], result["secret"]


def check(host):
    with isolated(host) as f:
        path = f.home / "service/private/access.json"
        state = f.ui("GET", ADMIN)
        assert state["enabled"] is False and state["port"] == 5391
        assert not state["applications"] and not path.exists()
        f.ui("POST", ADMIN, {"action": "create_app"}, 428, read_write_token=False)
        f.ui("GET", ADMIN + "?key=forbidden", expected=403)
        app, kid, key = provision(f)
        assert len(key) == 101 and key.startswith("mdo_" + kid + "_")
        digest = hashlib.sha256(key.encode()).hexdigest()
        assert digest in path.read_text() and key not in path.read_text()
        assert "secret" not in f.ui("GET", ADMIN)
        assert digest not in str(f.ui("GET", ADMIN))
        f.ui("POST", ADMIN, {"action": "revoke_key", "key_id": kid, "revision": 1}, 409)
        change(f, "issue_key", 422, app_id=app["id"], name="escalation", scopes=["files"])
        change(f, "issue_key", 422, app_id=app["id"], name="expired", expires_at=1)
        change(f, "create_app", 422, name="wrong", model_id="queue-fixture", scopes=["admin"])
        updated = change(f, "update_app", app_id=app["id"], max_active=1)
        assert updated["applications"][0]["max_active"] == 1
        rotated = change(f, "rotate_key", key_id=kid)
        assert rotated["keys"][0]["revoked"] and not rotated["keys"][0]["active"]
        assert rotated["secret"] != key and len(rotated["secret"]) == 101
        assert rotated["keys"][1]["app_id"] == app["id"]
        change(f, "revoke_key", key_id=rotated["keys"][1]["id"])
        f.stop()
        f.start()
        after = f.ui("GET", ADMIN)
        assert len(after["keys"]) == 2 and all(k["revoked"] for k in after["keys"])
        assert "secret" not in after and all("digest" not in k for k in after["keys"])
        f.stop()
        path.write_bytes(b"{incomplete")
        f.start()
        f.ui("GET", ADMIN, expected=503)
        assert f.session() and path.read_bytes() == b"{incomplete"
        print("Local-only settings, scoped one-time keys, rotation, revoke and corrupt-store isolation PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

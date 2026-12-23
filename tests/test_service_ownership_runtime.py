"""Owner switch and same-name project replacement never delegate existing keys."""
import argparse
from pathlib import Path

from service_fixture import free_port, isolated
from test_project_purge_http_runtime import send
from test_service_access_runtime import ADMIN, change
from test_service_runs_runtime import http, submit, task


def simulate_switch(f):
    path = f.base / "src/account/session.c"
    source = path.read_text(encoding="utf-8")
    marker = "uint64 MdoAccountMemberIdentity(void)\n{"
    assert source.count(marker) == 1
    # Only the disposable host can switch to these fake, offline identities.
    path.write_text(source.replace(marker, marker + '''
    xfileinfo Stat;
    bool Other=false;
    if (MdoHomeExternalStat("fixture-switch",&Other,&Stat)) return Other ? 22u : 11u;
'''), encoding="utf-8")


def check(host):
    with isolated(host, prepare=simulate_switch) as f:
        port = free_port()
        project = "service-owned"
        path = "/projects/" + project

        def grant():
            app = change(f, "create_app", name="Support", project_id=project,
                         model_id="queue-fixture", scopes=["read", "submit"])["applications"][-1]
            return change(f, "issue_key", app_id=app["id"], name="test")["secret"]

        f.ui("POST", "/projects", dict(id=project, name="Original"), 201)
        key = grant()
        change(f, "configure", enabled=True, port=port)
        body = dict(external_id="shared-name", input="old", wait_ms=5000)
        first = submit(port, key, "message", body, 200)
        assert first["status"] == "succeeded"
        marker = f.home / "fixture-switch"
        marker.touch()
        view = f.ui("GET", ADMIN)
        assert not view["keys"] and not view["applications"]
        http(port, key, expected=401)
        other = grant()
        task(port, other, first["run_id"], 404)
        marker.unlink()
        http(port, other, expected=401)
        assert task(port, key, first["run_id"])["status"] == "succeeded"
        f.stop()
        f.start()
        previous = f.ui("GET", path)
        send(f, "POST", "/api/v1" + path + "/purge",
             {"purge_request_id": "c" * 32, "created_at": previous["created_at"]},
             headers={"If-Match": f'"mdo-project-{project}-{previous["revision"]}"'})
        f.ui("POST", "/projects", dict(id=project, name="Replacement"), 201)
        assert f.ui("GET", path)["created_at"] != previous["created_at"]
        http(port, key, expected=404)
        submit(port, key, "message", body, 404)
        task(port, key, first["run_id"], 404)
        fresh = grant()
        reply = submit(port, fresh, "message", body, 200)
        assert reply["session_id"] != first["session_id"] and len(f.model.calls) == 2
        print("PASS offline owner change, project purge and recreation, old keys and retries isolated")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

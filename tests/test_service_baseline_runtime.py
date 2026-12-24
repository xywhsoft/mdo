"""Only a local, conversation-only grant may skip Git capture for new sessions."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys

from service_fixture import ROOT, free_port, isolated, until
from test_service_access_runtime import ADMIN, change, provision
from test_service_crash_runtime import inject
from test_service_runs_runtime import http, submit
from test_service_sessions_runtime import SESSIONS


def check(host):
    with isolated(host, prepare=inject) as f:
        repo = f.home / "workspace"
        repo.mkdir(exist_ok=True)
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}
        subprocess.run(["git", "init", "--quiet", "--template="], cwd=repo, check=True, env=env)
        (repo / "file.txt").write_text("start", encoding="utf8")
        port = free_port()
        app, _, key = provision(f)
        field = "capture_git_baseline"
        assert app[field] is True
        change(f, "configure", enabled=True, port=port)
        access = f.home / "service/private/access.json"
        f.stop()
        legacy = json.loads(access.read_bytes())
        del legacy["applications"][0][field]
        access.write_text(json.dumps(legacy), encoding="utf8")
        f.start()
        assert f.ui("GET", ADMIN)["applications"][0][field] is True
        assert field not in http(port, key)

        def update(expected=200, **fields):
            return change(f, "update_app", expected, app_id=app["id"], **fields)

        def create(name, expected=201, caller=key, **extra):
            return http(port, caller, SESSIONS, expected, method="POST",
                        body=dict(external_id=name, **extra), idem=name)

        def receipt(sid, capture):
            path = f.home / "workbench-baselines/default/sessions" / (sid + ".json")
            if capture:
                record = json.loads(path.read_bytes())
                assert record["available"] and record["tree"]
                return record
            assert not path.exists()

        initial = create("legacy")["session_id"]
        before = receipt(initial, True)
        update(422, capture_git_baseline="false")
        create("external", 422, capture_git_baseline=False)
        submit(port, key, "skip", dict(input="fixture", skip_git_baseline=True), 422)
        changed = update(capture_git_baseline=False)["applications"][0]
        assert changed[field] is False and changed["policy"] == app["policy"]
        f.stop()
        f.start()
        assert f.ui("GET", ADMIN)["applications"][0][field] is False
        skipped = create("off")["session_id"]
        receipt(skipped, False)
        assert receipt(create("legacy", 200)["session_id"], True) == before
        personal = f.session()
        receipt(personal, True)
        rev = change(f, "bindings", app_id=app["id"])["consent_revision"]
        shared = change(f, "share", app_id=app["id"], mode="continue", session_id=personal,
                        consent_revision=rev, confirm=True, context="approved excerpt")
        receipt(shared["session_id"], False)
        run = submit(port, key, "run", dict(external_id="new", input="fixture", wait_ms=8000), 200)
        assert run["status"] == "succeeded"
        receipt(run["session_id"], False)
        update(capture_git_baseline=True)
        assert create("off", 200)["session_id"] == skipped
        receipt(skipped, False)
        missing = f.ui("POST", "/application/call", dict(method="changes.list",
                       params=dict(scope="session", repository=str(repo)),
                       context=dict(extension="qa.baseline", project="default", session=skipped)), 409)
        assert missing["code"] == "git_baseline_missing"
        receipt(create("on")["session_id"], True)
        print("Legacy settings, opt-out, replay, native sessions, sharing and missing baseline PASS", flush=True)

        # Crash after ID reservation, before creating the native session.
        for start in (True, False):
            update(capture_git_baseline=start)
            name = "reserved-" + str(start)
            marker = f.home / "service/break-reservation"
            paused = f.home / "service/paused-reservation"
            marker.touch()
            with ThreadPoolExecutor(1) as pool:
                pending = pool.submit(create, name)
                until(paused.exists)
                f.stop()
                pending.exception(timeout=4)
            marker.unlink()
            paused.unlink()
            f.start()
            update(capture_git_baseline=not start)
            receipt(create(name)["session_id"], True)
        print("A recovery cannot drop a baseline required by the original or the current setting PASS", flush=True)

        scopes = ["read", "submit", "execute"]
        change(f, "create_app", 422, name="bad", model_id="queue-fixture", scopes=scopes,
               capture_git_baseline=False)
        update(422, scopes=scopes, capture_git_baseline=False)
        assert update(scopes=scopes)["applications"][0][field] is True
        update(422, capture_git_baseline=False)
        wide = change(f, "issue_key", app_id=app["id"], scopes=scopes, name="wide")["secret"]
        for token, label, execution in [(key, "narrow", False), (wide, "wide", True)]:
            row = create(label, caller=token)
            assert row["execute"] is execution
            receipt(row["session_id"], True)
        cli = [sys.executable, str(ROOT / "tools/service/admin.py"), "--ui-port", str(f.port),
               "create", "client", "--model", "queue-fixture", "--no-git-baseline"]
        assert json.loads(subprocess.check_output(cli))[field] is False
        assert subprocess.run(cli + ["--scopes", "execute"], capture_output=True).returncode == 2
        assert len(f.model.calls) == 1
        print("Execution grant, narrow key and local CLI PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

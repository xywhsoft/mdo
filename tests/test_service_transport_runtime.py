"""Service jobs retain transient network failures, with bounded permanent errors."""
import argparse
import json
import time
from pathlib import Path

from service_fixture import Model, free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_runs_runtime import cancel, finished, submit, task


class Faults(Model):
    attempts = 0
    disconnects = 0
    invalid = False

    def do_POST(self):
        type(self).attempts += 1
        if not self.invalid and self.attempts > self.disconnects:
            return super().do_POST()
        self.rfile.read(int(self.headers["Content-Length"]))
        if self.invalid:
            self.send_response(400)
            self.send_header("Content-Length", "0")
            self.end_headers()
        self.close_connection = True


def shorten(f):
    # Cross the short retry limit without waiting five minutes per probe.
    defaults = f.base / "default-home/config/defaults.json"
    settings = json.loads(defaults.read_text(encoding="utf-8"))
    settings["settings"]["agent"]["recovery_retries"] = 1
    defaults.write_text(json.dumps(settings), encoding="utf-8")
    unity = f.base / "generated/mdo_unity.c"
    unity.write_text("#define MDO_RECOVERY_WAIT_MS 550u\n#define MDO_MODEL_RETRY_BASE_MS 80u\n"
                     + unity.read_text(encoding="utf-8"), encoding="utf-8")


def check(host):
    with isolated(host, handler=Faults, prepare=shorten) as f:
        app, kid, key = provision(f)
        reader = change(f, "issue_key", app_id=app["id"], name="observer", scopes=["read"])["secret"]
        port = free_port()
        change(f, "configure", enabled=True, port=port)
        for name in ("recover", "bad_request", "cancel", "revoke"):
            f.model.invalid = name == "bad_request"
            f.model.attempts = 0
            f.model.disconnects = 3 if name == "recover" else 100
            body = dict(input="test", external_id=name)
            run = submit(port, key, name, body)["run_id"]
            if not f.model.invalid:
                def waiting():
                    view = task(port, reader, run)
                    assert not view["terminal"], (name, view["status"], f.model.attempts)
                    return f.model.attempts >= 2 and view["status"] == "retrying"
                until(waiting)
                time.sleep(.1)
                assert task(port, reader, run)["status"] == "retrying", (name, f.model.attempts, task(port, reader, run)["status"])
                assert submit(port, key, name, body)["run_id"] == run
            if name == "cancel":
                cancel(port, key, run)
            if name == "revoke":
                change(f, "revoke_key", key_id=kid)
            result = finished(port, reader, run)
            expected = {"recover": "succeeded", "bad_request": "failed"}.get(name, "cancelled")
            assert result["status"] == expected, (name, result["status"])
            assert f.model.attempts == {"recover": 4, "bad_request": 1}.get(name, 2)
            assert len(f.model.calls) == 1
            print(name, result["status"], f.model.attempts, "PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    check(parser.parse_args().host)

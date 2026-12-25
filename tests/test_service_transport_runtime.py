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
    mode = ""
    targets = []

    def do_POST(self):
        type(self).attempts += 1
        type(self).targets.append(self.path)
        if self.mode == "recover" and self.attempts > 1:
            return super().do_POST()
        self.rfile.read(int(self.headers["Content-Length"]))
        if self.mode != "disconnect":
            self.send_response(400 if self.mode == "bad_request" else 503)
            self.send_header("Retry-After", "1")
            self.send_header("Content-Length", "0")
            self.end_headers()
        self.close_connection = True


def one_retry(f):
    defaults = f.base / "default-home/config/defaults.json"
    settings = json.loads(defaults.read_text(encoding="utf-8"))
    settings["settings"]["agent"]["recovery_retries"] = 1
    defaults.write_text(json.dumps(settings), encoding="utf-8")


def check(host):
    with isolated(host, handler=Faults, prepare=one_retry) as f:
        app, kid, key = provision(f)
        reader = change(f, "issue_key", app_id=app["id"], name="observer", scopes=["read"])["secret"]
        port = free_port()
        change(f, "configure", enabled=True, port=port)
        for name in ("recover", "bad_request", "disconnect", "cancel", "revoke"):
            f.model.mode = name
            f.model.attempts = 0
            f.model.targets = []
            body = dict(input="test", external_id=name)
            run = submit(port, key, name, body)["run_id"]
            if name not in ('bad_request', 'disconnect'):
                def waiting():
                    view = task(port, reader, run)
                    assert not view["terminal"], (name, view["status"], f.model.attempts)
                    return f.model.attempts == 1 and view["status"] == "retrying"
                until(waiting)
                time.sleep(.1)
                assert task(port, reader, run)["status"] == "retrying", (name, f.model.attempts, task(port, reader, run)["status"])
                assert submit(port, key, name, body)["run_id"] == run
            if name == "cancel":
                cancel(port, key, run)
            if name == "revoke":
                change(f, "revoke_key", key_id=kid)
            try:
                result = finished(port, reader, run)
            except AssertionError:
                print(name, f.model.attempts, task(port, reader, run))
                raise
            expected = {"recover": "succeeded", "bad_request": "failed", "disconnect": "failed"}.get(name, "cancelled")
            assert result["status"] == expected, (name, result["status"])
            assert f.model.attempts == (2 if name == "recover" else 1), (name, f.model.attempts)
            assert result["usage"]["model_calls"] == f.model.attempts, (name, result)
            assert len(set(f.model.targets)) == 1, name
            assert len(f.model.calls) == 1
            print(name, result["status"], f.model.attempts, "PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    check(parser.parse_args().host)

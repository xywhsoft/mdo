"""An old stop receipt must never cancel a new turn in the same session."""
import argparse
from pathlib import Path

from service_fixture import isolated


def check(host):
    with isolated(host) as f:
        session = f.session()
        path = "/projects/default/sessions/" + session + "/runs"
        assert f.sdk("run.get", {"path": {"run": "missing"}}, 404)["code"] == "run_not_found"
        for source in ("ui", "sdk"):
            f.model.hold = True
            f.model.started.clear()
            f.model.release.clear()
            run = f.ui("POST", path, {"prompt": source + "-cancel"}, 202)["id"]
            assert f.model.started.wait(5)
            params = {"path": {"run": run}}
            if source == "ui":
                f.ui("DELETE", "/runs/" + run)
            else:
                assert f.sdk("run.cancel", params)["data"]["id"] == run
            f.model.release.set()
            stopped = f.finished(run)
            assert stopped["state"] == "cancelled", stopped["state"]
            assert f.sdk("run.get", params)["data"] == stopped
            f.model.hold = True
            f.model.started.clear()
            f.model.release.clear()
            current = f.ui("POST", path, {"prompt": source + "-keep"}, 202)["id"]
            assert f.model.started.wait(5)
            assert f.sdk("run.cancel", params)["data"]["id"] == run
            assert f.ui("DELETE", "/runs/" + run)["id"] == run
            assert not f.ui("GET", "/runs/" + current)["terminal"]
            f.model.release.set()
            assert f.finished(current)["state"] == "succeeded"
        assert len(f.model.calls) == 4
        print("UI and SDK exact cancellation, terminal replay and delayed stop isolation PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

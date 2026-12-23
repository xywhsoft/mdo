"""Two real portable boots, including service discovery without a UI request."""
import argparse
from http.server import ThreadingHTTPServer
import os
from pathlib import Path
import tempfile
import threading

from service_fixture import ROOT, configure_model, free_port, until
from test_packed_home_lease import request, site, start, stop, release_packed_copies, wait_bootstrap
from test_service_access_runtime import change, provision
from test_service_questions_runtime import AskingModel
from test_service_runs_runtime import http, submit, finished


class Admin:
    def __init__(self, port):
        self.port = port

    def ui(self, method, path, body=None, expected=200):
        status, response = request(self.port, method, "/api/v1" + path, body, timeout=8)
        assert status == expected, (method, path, status)
        return response["data"]


def check(packed):
    with tempfile.TemporaryDirectory(prefix="packed-service-", dir=ROOT / ".build") as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), AskingModel) as server:
        base = Path(tmp)
        env = dict(os.environ, USERPROFILE=tmp, HOME=tmp, USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="fixture-only")
        folder, port = site(base, "portable", packed)
        ui = Admin(port)
        AskingModel.calls = []
        threading.Thread(target=server.serve_forever, daemon=True).start()
        child = start(folder, packed, base / "home", env)
        try:
            _, bootstrap = wait_bootstrap(child, port, folder / "packed.log")
            assert bootstrap["data"]["ready"]
            configure_model(port, f"http://127.0.0.1:{server.server_port}/v1")
            assert not ui.ui("GET", "/connector/service")["enabled"]
            app, _, key = provision(ui)
            api = free_port()
            change(ui, "configure", enabled=True, port=api)
            body = dict(input="first", external_id="example", wait_ms=5000)
            run = submit(api, key, "one", body)
            assert run["status"] == "waiting_input"
            path = "/projects/default/sessions/" + run["session_id"] + "/asks"
            question = ui.ui("GET", path)["items"][0]
            ui.ui("PUT", path + "/" + str(question["id"]), {"answer": "A"})
            assert finished(api, key, run["run_id"])["output"]["text"] == "Done."
            stop(child)
            child = start(folder, packed, base / "home", env)

            def online():
                assert child.poll() is None
                try:
                    return http(api, key)["app_id"] == app["id"]
                except OSError:
                    return False

            until(online, 35)
            assert submit(api, key, "one", body, 200)["run_id"] == run["run_id"]
            history = http(api, key, "/service/v1/sessions/" + run["session_id"] + "/messages")
            assert [i["text"] for i in history["items"]] == ["first", "Done."]
            assert len(AskingModel.calls) == 2
            change(ui, "configure", enabled=False, port=api)
            assert ui.ui("GET", "/connector/service")["listening"] is False
            print("PASS packed service, UI answer, headless restart, history and replay")
        finally:
            stop(child)
            server.shutdown()
            release_packed_copies(folder / packed.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--packed", required=True, type=Path)
    check(parser.parse_args().packed.resolve())

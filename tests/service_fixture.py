"""Shared, disposable xs/TCC instance with a loopback-only chat provider."""
from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time

from test_api_runtime import ROOT, free_port, request, wait_ready, write_site
from test_packed_queue_start_recovery import configure_model
from test_queue_actions_runtime import Model


def until(read, seconds=12):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        result = read()
        if result:
            return result
        time.sleep(.04)
    raise AssertionError("service condition did not settle")


class ServiceFixture:
    def __init__(self, host, base, handler):
        self.host = host.resolve()
        self.base = base
        self.home = base / "home"
        self.port = free_port()
        self.config = write_site(base, self.port)
        self.child = None
        self.model = type("IsolatedModel", (handler,), dict(
            calls=[], hold=False, release=threading.Event(), started=threading.Event()))
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), self.model)
        self.worker = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.worker.start()

    def start(self):
        assert self.child is None
        # Session capture must not discover the source checkout above .build.
        env = dict(os.environ, USERPROFILE=str(self.base), HOME=str(self.base),
                   GIT_CEILING_DIRECTORIES=str(self.base),
                   USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="fixture-only")
        with (self.base / "host.log").open("ab") as log:
            self.child = subprocess.Popen(
                [str(self.host), str(self.config), "--", "--home", str(self.home)],
                cwd=self.base, env=env, stdout=log, stderr=subprocess.STDOUT,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        try:
            wait_ready(self.port, self.child)
        except Exception as exc:
            raise RuntimeError((self.base / "host.log").read_text(
                encoding="utf-8", errors="replace")[-4000:]) from exc

    def stop(self):
        if self.child:
            self.child.terminate()
            self.child.wait(timeout=12)
            self.child = None

    def ui(self, method, path, body=None, expected=200, **kwargs):
        status, _, raw = request(self.port, method, "/api/v1" + path,
            body=None if body is None else json.dumps(body).encode(),
            headers={"Content-Type": "application/json"}, **kwargs)
        data = json.loads(raw)
        assert status == expected, (path, status, data.get("error", {}).get("code"))
        return data["error" if status >= 400 else "data"]

    def sdk(self, method, params, expected=200):
        return self.ui("POST", "/application/call", {"method": method, "params": params}, expected)

    def session(self):
        return self.ui("POST", "/sessions", {
            "project_id": "default", "title": "Service QA", "agent_id": "mdo.default",
            "model_id": "queue-fixture", "protocol": "openai-chat-completions",
            "reasoning_effort": "none"}, 201)["id"]

    def finished(self, run):
        def read():
            current = self.ui("GET", "/runs/" + run)
            return current if current["terminal"] else None
        return until(read)


@contextmanager
def isolated(host, handler=Model, prepare=None):
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="service-test-", dir=ROOT / ".build") as folder:
        fixture = ServiceFixture(host, Path(folder), handler)
        try:
            if prepare:
                prepare(fixture)
            fixture.start()
            configure_model(fixture.port, f"http://127.0.0.1:{fixture.server.server_port}/v1")
            yield fixture
        finally:
            fixture.model.release.set()
            fixture.stop()
            fixture.server.shutdown()
            fixture.server.server_close()
            fixture.worker.join(timeout=2)

"""Sidebar persistence, CAS and real pointer/menu flows in an isolated Home."""
import argparse
import json
import os
from pathlib import Path
from urllib.parse import urlencode
import subprocess
import tempfile
from test_api_runtime import ROOT, free_port, request, wait_ready, write_site
from test_packed_home_lease import configure_offline_model, site as packed_site


def check(host, browser, width, packed=None):
    with tempfile.TemporaryDirectory(prefix="sidebar-layout-", dir=ROOT / ".build") as raw:
        base = Path(raw)
        if packed: runtime, port = packed_site(base, "packed", packed); config = None
        else: runtime = base; port = free_port(); config = write_site(base, port)
        home = base / "home"; workspace = base / "workspace"; workspace.mkdir()
        env = {**os.environ, "USERPROFILE": str(base), "HOME": str(base), "USE_WEBVIEW": "0"}
        log = (base / "runtime.log").open("wb"); process = None
        def start():
            nonlocal process
            command = [str(runtime / packed.name)] if packed else [str(host), str(config)]
            process = subprocess.Popen([*command, "--", "--home", str(home)], cwd=runtime, env=env,
                stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
            wait_ready(port, process)
        def stop():
            nonlocal process
            if process: process.terminate(); process.wait(timeout=12); process = None
        def call(method, path, body=None, expected=200):
            status, _, raw = request(port, method, "/api/v1" + path,
                body=json.dumps(body).encode() if body is not None else None,
                headers={"Content-Type": "application/json"} if body is not None else None)
            assert status == expected, (status, raw)
            return json.loads(raw).get("data") if raw else None
        try:
            start()
            initial = call("GET", "/sidebar-layout"); assert initial["groups"] == [] and initial["revision"] == 0
            assert not (home / "data/sidebar-layout.json").exists()
            call("HEAD", "/sidebar-layout")
            group = {"id": "a" * 32, "name": "工作 / Work"}
            first = {**initial, "placements": [{"key": "p:alpha", "group": ""}]}
            saved = call("PUT", "/sidebar-layout", first); assert saved["revision"] == 1
            call("PUT", "/sidebar-layout", first, 409)
            for invalid in ({**saved, "placements": [{"key": "s:../escape", "group": "a" * 32}]},
                {**saved, "groups": [group]}, {**saved, "placements": saved["placements"] * 2},
                {**saved, "collapsed": ["section:custom-" + group["id"]]},
                {**saved, "placements": [{"key": "s:alpha/task", "group": ""}]}, {**saved, "groups": [{"id": "a" * 32, "name": "\n"}]},
                {**saved, "placements": [{"key": "p:alpha", "group": "b" * 32}]}):
                call("PUT", "/sidebar-layout", invalid, 422)
            assert call("GET", "/sidebar-layout") == saved
            saved = call("PUT", "/sidebar-layout", {**saved,
                "placements": [{"key": "p:row" + str(index), "group": ""} for index in range(2048)]})
            assert call("GET", "/sidebar-layout") == saved
            too_large = {**saved, "placements": [{"key": "p:" + "p" * 100 + str(index).zfill(5), "group": ""} for index in range(1700)]}
            call("PUT", "/sidebar-layout", too_large, 422)
            stop(); start(); assert call("GET", "/sidebar-layout") == saved
            saved = call("PUT", "/sidebar-layout", {**initial, "revision": saved["revision"]})
            configure_offline_model(port)
            for name in ("alpha", "beta", "gamma"):
                (workspace / name).mkdir()
                if name != "gamma":
                    call("POST", "/projects", {"id": name, "name": name.title(), "workspace_root": str(workspace / name)}, 201)
            ids = []
            for project, title in (("alpha", "First alpha"), ("alpha", "Second alpha"), ("beta", "Beta task"), ("default", "Free task")):
                session = call("POST", "/sessions", {"project_id": project, "title": title, "agent_id": "mdo.default",
                    "model_id": "queue-fixture", "protocol": "openai-responses", "reasoning_effort": "none"}, 201)
                ids.append(session["id"])
            legacy_session = call("POST", "/sessions", {"project_id": "default", "title": "Historical archive",
                "agent_id": "mdo.default", "model_id": "queue-fixture", "protocol": "openai-responses", "reasoning_effort": "none"}, 201)
            old = legacy_session["id"]
            status, _, raw = request(port, "PATCH", "/api/v1/projects/default/sessions/" + old,
                body=b'{"archived":true}', headers={"Content-Type": "application/json",
                    "If-Match": f'"mdo-session-{old}-{legacy_session["revision"]}"'})
            assert status == 200, (status, raw)
            stop()
            layout = home / "data/sidebar-layout.json"
            legacy = {**saved, "groups": [group],
                "placements": [{"key": key, "group": group["id"]} for key in
                    ("p:beta", "s:alpha/" + ids[1], "s:default/" + ids[3])],
                "collapsed": ["section:custom-" + group["id"], "section:pinned"]}
            layout.write_text(json.dumps(legacy), encoding="utf-8")
            start()
            assert call("GET", "/sidebar-layout") == {**saved, "placements": [{"key": "p:beta", "group": ""}],
                "collapsed": ["section:pinned"]}
            assert json.loads(layout.read_text(encoding="utf-8")) == legacy
            call("PUT", "/sidebar-layout", first, 409)
            assert json.loads(layout.read_text(encoding="utf-8")) == legacy
            # The fixture profile points only at a closed loopback port. Keep a
            # retrying task in another project throughout the sidebar checks.
            live = call("POST", "/projects/beta/sessions/" + ids[2] + "/runs", {"prompt": "local retry test"}, 202)
            shot = ROOT / f".build/sidebar-ui/{'packed-' if packed else ''}{width}.png"; shot.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(prefix="sidebar-browser-") as profile:
                query = urlencode(dict(one=ids[0], two=ids[1], free=ids[3], old=old, busy=ids[2], workspace=str(workspace / "gamma")))
                url = f"http://127.0.0.1:{port}/?{query}#/projects/alpha/new"
                result = subprocess.run(["node", str(ROOT / "tests/queue_browser_driver.mjs"), str(browser), profile, url,
                    str(width), str(shot), str(ROOT / "tests/fixtures/sidebar-layout-runtime.js")],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=55,
                    creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
                assert result.returncode == 0, result.stderr.decode(errors="replace")[-2500:]
                report = json.loads(result.stdout.decode("utf-8")); print(json.dumps(report, ensure_ascii=False))
                assert report["passed"], report
            assert call("GET", f"/projects/alpha/sessions/{ids[0]}")["project_id"] == "alpha"
            assert call("GET", f"/projects/default/sessions/{ids[3]}")["project_id"] == "default"
            assert call("GET", "/runs/" + live["id"])["terminal"]
            assert call("GET", "/projects/beta/sessions/" + ids[2])["status"] == "active"
            assert call("GET", "/projects/default/sessions/" + old)["status"] == "archived"
            assert call("GET", "/projects/alpha/sessions/" + ids[0])["title"] == "Renamed alpha"
            call("GET", "/projects/alpha/sessions/" + ids[1], expected=404)
            before = call("GET", "/sidebar-layout")
            assert before["groups"] == [] and before["placements"] == [] and before["collapsed"] == ["project:beta"]
            assert json.loads(layout.read_text(encoding="utf-8")) == before
            stop(); start(); assert call("GET", "/sidebar-layout") == before
            stop(); layout.write_text("{broken", encoding="utf-8"); start()
            call("GET", "/sidebar-layout", expected=503); call("PUT", "/sidebar-layout", before, 503)
            assert layout.read_text(encoding="utf-8") == "{broken"
        except BaseException:
            log.flush(); print((base / "runtime.log").read_text(encoding="utf-8", errors="replace")[-4000:]); raise
        finally: stop(); log.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    parser.add_argument("--browser", type=Path, default=Path("C:/Program Files/Google/Chrome/Application/chrome.exe"))
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--packed", type=Path)
    args = parser.parse_args(); check(args.host.resolve(), args.browser.resolve(), args.width, args.packed.resolve() if args.packed else None)

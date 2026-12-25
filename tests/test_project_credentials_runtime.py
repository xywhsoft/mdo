"""Device-sealed project credentials through the UI API and a loopback Agent."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer

from test_api_runtime import request as raw
from test_interrupt_runtime import free_port, request, start_host, stop_host, until
from test_memory_recall_runtime import Peer, run
from test_tool_failure_diagnostics_runtime import read

ROOT = Path(__file__).resolve().parents[1]
PATH = "/api/v1/project-credentials/default"


class CredentialPeer(Peer):
    def do_POST(self):
        stream = self.rfile
        data = stream.read(int(self.headers["Content-Length"]))
        self.server.leaked |= self.server.private in data
        self.server.tools = {t.get("name") for t in json.loads(data).get("tools", [])}
        self.rfile = io.BytesIO(data)
        try:
            super().do_POST()
        finally:
            self.rfile = stream


def exercise(port, peer, work, home):
    def view(path=PATH):
        status, body = request(port, "GET", path)
        assert status == 200, (status, body.get("error", {}).get("code"))
        assert set(body["data"]) == {"enabled", "revision", "names"}
        return body["data"]

    def change(op, expect=200, path=PATH, **kwargs):
        rev = kwargs.pop("revision", None)
        status, body = request(port, "POST", path,
                               dict(action=op, revision=rev or view(path)["revision"], **kwargs))
        assert status == expect, (op, status, body.get("error", {}).get("code"))
        assert peer.private not in json.dumps(body).encode()
        return body.get("data", body.get("error"))

    assert view() == dict(enabled=False, revision="0", names=[])
    assert change("add", 409, name="deploy", password="test")["code"] == "credential_disabled"
    first_session, _ = run(port, peer, work, "off", [])
    assert not any((t or "").startswith("credential_") for t in peer.tools)
    initial = change("enable")
    change("add", 422, name="../other", password="test")
    change("add", name="deploy", password="replace-me")
    assert change("disable", 409, revision=initial["revision"])["code"] == "credential_conflict"
    change("replace", name="deploy", password=peer.private.decode())
    assert view()["names"] == ["deploy"]
    other = "/api/v1/project-credentials/isolated"
    status, body = request(port, "POST", "/api/v1/projects",
                           dict(id="isolated", name="Isolated", workspace_root=str(work)))
    assert status == 201, (status, body.get("error", {}).get("code"))
    assert change("enable", path=other)["names"] == []
    assert change("delete", 409, path=other, name="deploy")["code"] == "credential_missing"
    # Swapping project envelopes must not import either the grant or a secret.
    sealed = home / "config/secrets/projects"
    second = sealed / "isolated.sealed"
    original = second.read_bytes()
    try:
        second.write_bytes((sealed / "default.sealed").read_bytes())
        assert request(port, "GET", other)[0] == 503
    finally:
        second.write_bytes(original)
    assert not view(other)["names"]

    status, body = request(port, "POST", "/api/v1/sessions", dict(
        project_id="default", title="Restricted", agent_id="mdo.default", model_id=peer.model,
        workspace_root=str(work), permission_profile="read-only", max_output_tokens=1024,
        protocol="openai-responses"))
    assert status == 201, status
    run(port, peer, work, "restricted", [], body["data"]["id"])
    assert not any((t or "").startswith("credential_") for t in peer.tools)

    memory = "/api/v1/memory/projects/default"
    def write(text, expected):
        _, headers, _ = raw(port, "GET", memory)
        status, _, _ = raw(port, "PUT", memory, body=json.dumps(dict(id="config", content=text)).encode(),
                           headers={"Content-Type": "application/json", "If-Match": headers["etag"]})
        assert status == expected, status
    write("Set the API_KEY environment variable.\nPassword: @credential/deploy", 200)
    write('{"api_key": "fixture"}', 422)
    write("Password: @credential/deploy other", 422)

    def use(alias, value):
        digest = hashlib.sha256(value).hexdigest()
        program = ("import hashlib,os,sys; s=os.environ['MDO_CREDENTIAL']; print(s); "
                   "print(s,file=sys.stderr); sys.exit(0 if hashlib.sha256(s.encode()).hexdigest()"
                   f"=='{digest}' else 1)")
        return "credential_exec", dict(name=alias, argv=[sys.executable, "-c", program])
    invoke = use("deploy", peer.private)
    _, again = run(port, peer, work, "already-open", [invoke], first_session)
    assert "exit_code=0" in again[-1][1][0]

    # Revocation must be honored even if an approval screen was already open.
    status, body = request(port, "POST", "/api/v1/sessions", dict(
        project_id="default", title="Approval", agent_id="mdo.default", model_id=peer.model,
        workspace_root=str(work), permission_profile="balanced", max_output_tokens=1024,
        protocol="openai-responses"))
    assert status == 201, status
    sid = body["data"]["id"]
    peer.case, peer.steps, peer.seen = "approval", [invoke, ("read", dict(path="@memory-project/config.md"))], []
    status, body = request(port, "POST", f"/api/v1/projects/default/sessions/{sid}/runs", {"prompt": peer.case})
    assert status == 202, status
    rid = body["data"]["id"]
    approval, = until(lambda: read(port, "approvals")["items"], 12)
    assert approval["tool"] == "credential_exec" and peer.private not in json.dumps(approval).encode()
    assert json.loads(approval["arguments_json"]) == invoke[1]
    assert any(r["kind"] == "secret" and r["resource"] == "@credential/deploy" for r in approval["resources"])
    assert not change("disable")["enabled"]
    assert request(port, "PUT", f'/api/v1/approvals/{approval["id"]}', {"decision": "allow"})[0] == 200
    until(lambda: read(port, "runs/" + rid)["terminal"], 12)
    assert read(port, "runs/" + rid)["state"] == "succeeded"
    assert "credential_disabled" in peer.seen[-1][1][0] and "API_KEY environment" in peer.seen[-1][1][1]
    run(port, peer, work, "already-open-revoked", [], first_session)
    assert not any((t or "").startswith("credential_") for t in peer.tools)
    change("enable")

    save = "credential_save", dict(name="trial", after="Remember [", before="]")
    note = "@memory-project/config.md"
    steps = [("credential_list", {}), invoke, save, save, use("trial", b"sample-value"),
             ("write", dict(path=note, content="password: dummy")),
             ("edit", dict(path=note, edits=[dict(old_text="Set", new_text="token=dummy")])),
             ("write", dict(path=str(home / "memory/projects/default/config.md"), content="password=dummy")),
             ("read", dict(path=note))]
    _, seen = run(port, peer, work, "Remember [sample-value]", steps)
    results = seen[-1][1]
    assert "@credential/deploy" in results[0], results[0]
    assert "exit_code=0" in results[1] and "exit_code=0" in results[4]
    assert "Saved @credential/trial" in results[2], results[2]
    assert "credential_exists" in results[3], results[3]
    assert all("memory_sensitive" in results[i] for i in [5, 6, 7])
    assert "API_KEY environment" in results[8]

    def revoke():
        assert not change("disable")["enabled"]
        return invoke
    _, seen = run(port, peer, work, "live-revoke", [revoke, ("read", dict(path=note))])
    assert "credential_disabled" in seen[-1][1][0]
    assert "API_KEY environment" in seen[-1][1][1]
    assert change("delete", name="trial")["names"] == ["deploy"]
    assert "credential_disabled" == change("replace", 409, name="deploy", password="other")["code"]
    change("enable")
    _, seen = run(port, peer, work, "restored", [invoke])
    assert "exit_code=0" in seen[-1][1][0]
    assert not peer.leaked
    for f in home.rglob("*"):
        if f.is_file() and f.suffix not in (".lock",):
            assert peer.private not in f.read_bytes(), f.name
    print("PASS local credentials: default off, isolation, conflict, add/rotate/delete, "
          "Agent save, execution, output suppression, live revocation and task continuation")


def browser_test(browser, base, site, port):
    web = site / "web"
    html = (web / "index.html").read_text(encoding="utf-8")
    start = html.rindex("<section", 0, html.index('data-settings-panel="memory"'))
    panel = html[start:html.index("</section>", start)+10].replace(" hidden>", ">", 1)
    (web / "credentials-test.html").write_text(
        '<!doctype html><meta charset="utf-8"><link rel="stylesheet" href="/css/app.css">'
        '<link rel="stylesheet" href="/css/remote.css"><output id="result">pending</output>'
        + panel + '<script type="module" src="/credentials-test.js"></script>', encoding="utf-8")
    shutil.copyfile(ROOT / "tests/fixtures/project-credentials-browser.js", web / "credentials-test.js")
    result = subprocess.run([str(browser), "--headless=new", "--disable-gpu", "--no-first-run",
        "--disable-background-networking", "--disable-extensions", "--window-size=390,820",
        "--user-data-dir=" + str(base / "browser"), "--dump-dom", "--virtual-time-budget=15000",
        f"http://127.0.0.1:{port}/credentials-test.html"], capture_output=True, timeout=38)
    from browser_result import ResultParser
    parsed = ResultParser()
    parsed.feed(result.stdout.decode("utf-8", errors="replace"))
    assert parsed.result == "passed", (parsed.result, result.returncode)
    print("PASS Chrome project credential settings: scope, consent, creation, rotation, revocation and deletion")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--browser", type=Path)
    args = parser.parse_args()
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".build", prefix="credentials-") as tmp:
        base = Path(tmp)
        site, work, home = base / "site", base / "work", base / "home"
        work.mkdir()
        shutil.copytree(ROOT / "app", site)
        port, config = free_port(), site / "xs.json"
        config.write_text(json.dumps({"services": [{"enabled": True, "class": "http",
            "name": "probe", "ip": "127.0.0.1", "port": port, "host_default": {"enabled": True,
            "name": "mdo", "path": "web", "devlang": "c", "devfile": "generated/mdo_unity.c"}}]}))
        with ThreadingHTTPServer(("127.0.0.1", 0), CredentialPeer) as peer:
            peer.requests = peer.summaries = 0
            peer.model = "ornith-1.5-35b"
            peer.private, peer.leaked = os.urandom(24).hex().encode(), False
            threading.Thread(target=peer.serve_forever, daemon=True).start()
            env = dict(os.environ, USERPROFILE=str(base), HOME=str(base), USE_WEBVIEW="0",
                       MDO_ORNITH_RESPONSES_URL=f"http://127.0.0.1:{peer.server_port}/v1",
                       MDO_ORNITH_API_KEY="offline-fixture")
            process = None
            try:
                process = start_host(args.host.resolve(), config, home, env, base / "xs.log", port)
                exercise(port, peer, work, home)
                stop_host(process)
                process = start_host(args.host.resolve(), config, home, env, base / "xs.log", port)
                status, data = request(port, "GET", PATH)
                assert status == 200 and data["data"]["names"] == ["deploy"] and data["data"]["enabled"]
                status, data = request(port, "POST", PATH, dict(
                    action="delete", name="deploy", revision=data["data"]["revision"]))
                assert status == 200 and not data["data"]["names"]
                print("PASS credential protection after runtime restart")
                if args.browser:
                    browser_test(args.browser, base, site, port)
            finally:
                stop_host(process)
                peer.shutdown()


if __name__ == "__main__":
    main()

"""Offline Home cutover and rollback on disposable local packed instances only."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
from unittest.mock import patch
import zipfile

from test_packed_home_lease import ROOT, request, site, start, stop, wait_bootstrap
from test_packed_token_economy import Peer, ThreadingHTTPServer, configure_model, submit
from test_responses_followup_runtime import api

sys.path.insert(0, str(ROOT/"tools"))
import agent_cutover as tool


def rejected(destination, operation, reason=None):
    try:
        operation()
    except (ValueError, OSError, zipfile.BadZipFile) as exc:
        if reason:
            assert reason in str(exc), exc
    else:
        raise AssertionError("unsafe cutover accepted")
    assert not destination.exists()


def faults(base):
    home, binary, new, target = (base/name for name in ("source", "old", "new", "destination"))
    binary.write_bytes(b"old")
    new.write_bytes(b"new")
    home.mkdir()
    (home/".mdo.lock").touch()
    (home/"config").mkdir()
    config = home/"config/remote.json"
    ref = "a"*64
    cfg = dict(schema_version=2, name="test", member_id=42, allow_remote=True,
               password_owner=42, password_ref=ref)
    config.write_text(json.dumps(cfg))

    def stage():
        return tool.prepare(home, binary, target, replacement=new)

    nested = home/"nested"
    rejected(nested, lambda: tool.prepare(home, binary, nested, replacement=new), "disjoint")
    rejected(target, stage, "unresolved remote password")
    (home/"data/remote/accounts").mkdir(parents=True)
    (home/f"data/remote/password-{ref}.bin").write_bytes(b"password-envelope")
    rejected(target, stage, "device identity")
    (home/"data/remote/accounts/42.bin").write_bytes(b"identity-envelope")
    (home/"data/account").mkdir()
    (home/"data/account/session.bin").write_bytes(b"opaque-account-envelope\x00\xff")
    (home/"hard").hardlink_to(config)
    rejected(target, stage, "hard links")
    (home/"hard").unlink()
    try:
        (home/"link").symlink_to(new)
    except OSError:
        if os.name != "nt":
            raise
        # Junctions, unlike symlinks, need no extra Windows privilege.
        import _winapi
        external = base/"outside"
        external.mkdir()
        _winapi.CreateJunction(str(external), str(home/"link"))
        rejected(target, stage, "reparse point")
        (home/"link").rmdir()
        assert external.is_dir()
    else:
        rejected(target, stage, "link")
        (home/"link").unlink()

    (home/"projects").mkdir()
    (home/"projects/app.dev.json").write_bytes(b"{}")
    assert tool.migrate("projects/app.dev.json") and not tool.migrate("projects/.writer.lock")
    before = tool.inventory(home)
    with patch.object(tool, "unpack", side_effect=OSError("simulated restore failure")):
        rejected(target, stage, "simulated")
    assert not list(base.glob(".agent-stage-*")) and tool.inventory(home) == before
    original = tool.unpack

    def mutate(*args, **kwargs):
        result = original(*args, **kwargs)
        (home/"changed").touch()
        return result

    with patch.object(tool, "unpack", mutate):
        rejected(target, stage, "changed")
    (home/"changed").unlink()
    with tool.offline(home):
        tool.inventory(home)
        script = ("from pathlib import Path; import agent_cutover as t; import sys\n"
                  "try:\n    with t.offline(Path(sys.argv[1])): pass\n"
                  "except (PermissionError, BlockingIOError): sys.exit(42)\n"
                  "except OSError as exc:\n    if exc.errno == 13: sys.exit(42)\n    raise\n")
        status = subprocess.run([sys.executable, "-c", script, str(home)], cwd=ROOT/"tools",
                                capture_output=True, timeout=10)
        assert status.returncode == 42, status.stderr
    info = stage()
    assert tool.inventory(home) == tool.inventory(target/"ready/home") == before
    snapshot = target/"snapshot.zip"
    assert tool.digest(snapshot) == info["snapshot_sha256"]
    damaged = base/"damaged.zip"
    shutil.copyfile(snapshot, damaged)
    with damaged.open("ab") as stream:
        stream.write(b"trailing change")
    damaged.chmod(0o400)
    rollback = base/"credential-rollback"
    rejected(rollback, lambda: tool.prepare(home, binary, rollback, previous=damaged,
                                           checksum=info["snapshot_sha256"]), "checksum")
    bad = base/"malformed.zip"
    with zipfile.ZipFile(bad, "x") as archive:
        archive.writestr("home/.mdo.lock", "")
        archive.writestr("program/../escaped", "unsafe")
    bad.chmod(0o400)
    rejected(rollback, lambda: tool.prepare(home, binary, rollback, previous=bad,
                                           checksum=tool.digest(bad)), "unsafe archive")
    assert tool.inventory(home) == before and not list(base.glob(".agent-stage-*"))
    # Verify opaque credentials without relying on the test OS having a
    # credential vault. Do not load synthetic envelopes in a live client.
    migrated = target/"ready/home"
    (migrated/"data/account/session.bin").write_bytes(b"rotated-envelope")
    current = tool.inventory(migrated)
    undo = tool.prepare(migrated, target/"ready/program"/new.name, rollback,
                        previous=snapshot, checksum=info["snapshot_sha256"])
    assert tool.inventory(rollback/"ready/home") == before
    tool.unpack(rollback/"snapshot.zip", undo["snapshot_sha256"], base/"rotated")
    assert tool.inventory(base/"rotated/home") == current
    print("PASS opaque account, device, enabled remote configuration and rotated credential on rollback")
    print("PASS offline lease, paths, links, incomplete identity, concurrent mutation, interrupted restore and checksum")


@contextmanager
def boot(base, folder, binary, home, settings, port):
    if folder != settings:
        shutil.copyfile(settings/"xs.json", folder/"xs.json")
    process = start(folder, binary, home, dict(os.environ, USERPROFILE=str(base), USE_WEBVIEW="0",
                                             MDO_QUEUE_FIXTURE_KEY="loopback-only"))
    try:
        assert wait_bootstrap(process, port, folder/"packed.log")[1]["data"]["ready"]
        yield
    finally:
        stop(process)


def conversation(port, path):
    # Reopening the site rotates its projection epoch, and therefore the
    # derived node IDs and hashes. Compare every durable item in order.
    rows = []
    query = "?limit=4"
    for _ in range(20):
        page, _ = api(port, "GET", path+"/conversation"+query)
        items = json.loads(page["items_json"])
        for item in items:
            assert item.pop("projection_epoch") == page["epoch"]
            assert item.pop("node_id").endswith(f":{page['epoch']}:{item['event_id']}")
            assert len(item.pop("content_hash")) == 64
        rows = items + rows
        if not page["has_more"]:
            assert rows
            return rows
        query = f"?before={page['next_before']}&limit=4"
    raise AssertionError("unexpected number of conversation pages")


def packed_case(base, peer, old, new):
    settings, port = site(base, "original", old)
    home = base/"original-home"
    program = settings/old.name
    project = base/"workspace"
    project.mkdir()
    (project/"probe.txt").write_text("verified-tool-payload\n", encoding="utf8")
    stage, rollback = base/"stage", base/"rollback"
    sessions = "/api/v1/projects/tester/sessions/"
    with boot(base, settings, old, home, settings, port):
        rejected(stage, lambda: tool.prepare(home, program, stage, replacement=new))
        configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1", "openai-responses", parallel=True)
        assert request(port, "POST", "/api/v1/projects",
                       dict(id="tester", name="sample", workspace_root=str(project)))[0] == 201
        sid, calls = submit(peer, port, "Read probe.txt and reply OK.", [["probe.txt"]])
        assert "verified-tool-payload" in json.dumps(calls[-1]["input"])
        parent, headers = api(port, "GET", sessions+sid)
        history, _ = api(port, "GET", sessions+sid+"/history?fork=1")
        child, _ = api(port, "POST", sessions+sid+"/fork",
                       dict(title="Offline branch", through_sequence=history["last_sequence"],
                            client_session_id="b"*32), headers["etag"])
        assert child["parent_session_id"] == sid
        visible = {key: conversation(port, sessions+key) for key in (sid, child["id"])}
        assert "verified-tool-payload" in json.dumps(visible[sid])
    for name in ("attachments/fixture.dat", "data/index/catalog", "data/tasks/unknown-operation",
                 "memory/projects/tester/example.md", "data/jobs/do-not-resume"):
        (home/name).parent.mkdir(parents=True, exist_ok=True)
        (home/name).write_bytes(b"fixture-"+name.encode())
    (home/"empty-directory").mkdir()
    before = tool.inventory(home)
    report = tool.prepare(home, program, stage, replacement=new)
    assert report["sessions_archived"] == 2 and report["external_operations"] == "manual_review", report
    assert tool.inventory(home) == before
    ready = stage/"ready"
    current, upgraded = ready/"home", ready/"program"/new.name
    assert tool.inventory(current) == {k:v for k,v in before.items() if tool.migrate(k)}
    assert not (current/"sessions").exists() and not (current/"data/tasks").exists()
    assert tool.digest(upgraded) == tool.digest(new)
    with boot(base, upgraded.parent, new, current, settings, port):
        assert request(port, "GET", sessions+sid)[0] == 404
        assert len(peer.calls) == 2
        fresh, calls = submit(peer, port, "New version read probe.txt.", [["probe.txt"]])
        assert fresh not in (sid, child["id"]) and "verified-tool-payload" in json.dumps(calls[-1]["input"])
        assert "Read probe.txt and reply OK." not in json.dumps(calls)
    after = tool.inventory(current)
    undo = tool.prepare(current, upgraded, rollback, previous=stage/"snapshot.zip",
                        checksum=report["snapshot_sha256"])
    assert undo["sessions_archived"] == 1 and tool.inventory(current) == after
    assert tool.digest(rollback/"snapshot.zip") == undo["snapshot_sha256"]
    restored = rollback/"ready/home"
    original = rollback/"ready/program"/old.name
    assert tool.inventory(restored) == before and tool.digest(original) == tool.digest(program)
    with boot(base, original.parent, old, restored, settings, port):
        assert api(port, "GET", sessions+sid)[0]["agent_id"] == parent["agent_id"]
        assert api(port, "GET", sessions+child["id"])[0]["parent_session_id"] == sid
        for key, rows in visible.items():
            assert conversation(port, sessions+key) == rows
        assert request(port, "GET", sessions+fresh)[0] == 404 and len(peer.calls) == 2
    tool.unpack(rollback/"snapshot.zip", undo["snapshot_sha256"], base/"new-writes")
    assert tool.inventory(base/"new-writes/home") == after
    assert tool.inventory(home) == before
    print("PASS packed old/new/old, actual read and fork, isolated histories, attachments, pending work and preserved new writes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--old", type=Path, required=True)
    parser.add_argument("--packed", type=Path, required=True)
    args = parser.parse_args()
    (ROOT/".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="offline-cutover-", dir=ROOT/".build") as raw:
        faults(Path(raw))
        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                packed_case(Path(raw), server, args.old.resolve(), args.packed.resolve())
            finally:
                server.shutdown()

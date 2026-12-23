"""Queue ownership, ordering, extraction and background dispatch against xs/TCC.

Uses one disposable Home and a bounded loopback model. Never contacts a provider.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time

from test_api_runtime import ROOT, free_port, request, wait_ready, write_site
from test_packed_queue_start_recovery import configure_model


class Model(BaseHTTPRequestHandler):
    calls = []
    release = threading.Event()
    started = threading.Event()
    hold = False

    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        type(self).calls.append(body)
        if self.hold:
            type(self).hold = False
            self.started.set()
            self.release.wait(25)
        raw = json.dumps({"id": "queue-test", "model": body["model"],
            "choices": [{"index": 0, "message": {"role": "assistant", "content": "Done."},
                         "finish_reason": "stop"}],
            "usage": {"prompt_tokens": 20, "completion_tokens": 2}}).encode()
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except (ConnectionError, OSError):
            pass


def check(host, temp_root=None):
    # Keep source injection confined to .build, while allowing Home's atomic
    # directory operations to run on a native Linux filesystem under WSL.
    with tempfile.TemporaryDirectory(prefix="queue-actions-", dir=ROOT / ".build") as raw, \
            tempfile.TemporaryDirectory(prefix="queue-home-", dir=temp_root or raw) as home_raw:
        base = Path(raw)
        port = free_port()
        config = write_site(base, port)
        # Lose the last available slot after the dispatcher's capacity check,
        # then outlast the old five-failure session read ceiling. Exercise claim
        # release, re-admission and ordering without starting extra jobs.
        runs = base / "src/application/turn_start.c"
        source = runs.read_text(encoding="utf-8")
        marker = "bool Started = MdoRunStartWithOutcome(&Options, Info, &Error, &Failure->MayHaveExecuted);"
        assert source.count(marker) == 1
        runs.write_text(source.replace(marker, """static unsigned AdmissionFailures;
    bool Started;
    if (Queued && AdmissionFailures < 9u) {
        Error.eCode = AdmissionFailures++ ? XWORK_ERROR_IO : XWORK_ERROR_LIMIT;
        Started = false;
        Failure->MayHaveExecuted = false;
    } else """ + marker.removeprefix("bool ")), encoding="utf-8")
        dispatch = base / "src/api/queue_dispatch.inc.c"
        source = dispatch.read_text(encoding="utf-8")
        # Shorten only the fixture clock so eight failed reads fit the test timeout.
        wait = "Retry->After = MdoDeadlineAfterUs("
        assert source.count(wait) == 1
        start = source.index(wait)
        source = source[:start] + wait + "1000u)" + source[source.index(";", start):]
        marker = "bool Found = Queue.LastRunId[0] && MdoRunGetInfo(Queue.LastRunId, &Last);"
        assert source.count(marker) == 1
        dispatch.write_text(source.replace(marker, marker + """
            static bool MissedLast;
            if (Found && Last.Terminal && !MissedLast) { MissedLast = true; Found = false; }
        """), encoding="utf-8")
        home = Path(home_raw) / "home"
        environment = {**os.environ, "USERPROFILE": str(base), "HOME": str(base),
                       "USE_WEBVIEW": "0", "MDO_QUEUE_FIXTURE_KEY": "fixture-only"}
        server = ThreadingHTTPServer(("127.0.0.1", 0), Model)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        process = None
        log = (base / "queue.log").open("wb")

        def start():
            nonlocal process
            process = subprocess.Popen([str(host), str(config), "--", "--home", str(home)],
                cwd=base, env=environment, stdout=log, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
            wait_ready(port, process)

        def stop():
            nonlocal process
            if process:
                process.terminate()
                process.wait(timeout=12)
                process = None

        def call(method, path, body=None, expected=200):
            status, _, data = request(port, method, path,
                body=json.dumps(body).encode() if body is not None else None,
                headers={"Content-Type": "application/json"} if body is not None else None)
            reply = json.loads(data)
            assert status == expected, (method, path, status, reply)
            return reply.get("data", reply)

        def wait(predicate, seconds=12):
            until = time.monotonic() + seconds
            while time.monotonic() < until:
                result = predicate()
                if result:
                    return result
                time.sleep(.1)
            raise AssertionError("Queue operation did not finish")

        try:
            start()
            configure_model(port, f"http://127.0.0.1:{server.server_port}/v1")
            session = call("POST", "/api/v1/sessions", {"project_id": "default", "title": "Queue QA",
                "agent_id": "mdo.default", "model_id": "queue-fixture",
                "protocol": "openai-chat-completions", "reasoning_effort": "none"}, 201)
            path = f'/api/v1/projects/default/sessions/{session["id"]}'
            q = path + "/queue"
            image_bytes = (ROOT / "app/web/assets/mdo-app-icon.png").read_bytes()
            image_status, _, image_raw = request(port, "POST", path + "/attachments", body=image_bytes,
                headers={"Content-Type": "image/png"})
            assert image_status == 201, image_raw
            image_id = json.loads(image_raw)["data"]["id"]
            Model.hold = True
            run = call("POST", path + "/runs", {"prompt": "original running task"}, 202)
            assert Model.started.wait(5)
            ids = [str(i) * 32 for i in range(1, 4)]
            profile = {"model_id": "queue-fixture", "reasoning_effort": "none", "permission_profile": "balanced"}
            for index, item in enumerate(ids):
                call("POST", q, {"id": item, "text": f"queued-{index}", "attachments": [image_id] if index == 1 else [],
                    "first": False, "managed": True, "profile": profile}, 201)

            sequence = 10

            def action(kind, item="", before="", draft_revision=0, compact=False):
                nonlocal sequence
                for _ in range(8):
                    sequence += 1
                    body = {"id": f"{sequence:032x}", "kind": kind, "item": item, "before": before,
                        "revision": call("GET", q)["revision"], "draft_revision": draft_revision}
                    route = q + "/actions" + ("?response=delta" if compact else "")
                    status, _, raw_reply = request(port, "POST", route, body=json.dumps(body).encode(),
                        headers={"Content-Type": "application/json"})
                    reply = json.loads(raw_reply)
                    if status == 409 and reply["error"]["code"] == "queue_revision_conflict":
                        continue
                    return status, reply, body
                raise AssertionError("Queue never reached a stable revision")

            def disk_queue():
                state = call("GET", q)
                return {key: value for key, value in state.items()
                        if key not in {"remaining_items", "remaining_text_bytes", "compact_actions", "native_dispatch"}}

            wait(lambda: call("GET", q)["last_run_id"] == run["id"])
            status, moved, move = action("move", ids[2], ids[0], compact=True)
            assert status == 200, moved
            delta = moved["data"]
            assert "items" not in delta and delta["action"] == move
            assert delta["revision"] == delta["previous_revision"] + 1
            assert [x["id"] for x in call("GET", q)["items"]] == [ids[2], ids[0], ids[1]]
            assert call("POST", q + "/actions", move)["revision"] == delta["revision"]
            stale = {**move, "id": "f" * 32}
            assert call("POST", q + "/actions", stale, 409)["error"]["code"] == "queue_revision_conflict"
            removable = "a" * 32
            call("POST", q, {"id": removable, "text": "remove without waiting for the model", "first": False, "managed": True}, 201)
            status, removed, removal = action("remove", removable, compact=True)
            assert status == 200 and "items" not in removed["data"] and removed["data"]["action"] == removal, removed
            assert removable not in [row["id"] for row in call("GET", q)["items"]]
            assert call("POST", q + "/actions", removal)["revision"] == removed["data"]["revision"]

            status, withdrawn, extraction = action("withdraw", ids[1])
            assert status == 200, withdrawn
            draft = call("GET", path + "/draft")
            assert draft["text"] == "queued-1" and draft["composer_profile"] == profile
            assert draft["attachments"] == [image_id]
            assert call("POST", q + "/actions", extraction)["items"] == withdrawn["data"]["items"]
            status, refused, _ = action("withdraw", ids[0], draft_revision=draft["revision"])
            assert status == 409 and refused["error"]["code"] == "draft_conflict", refused
            assert call("GET", path + "/draft")["text"] == "queued-1"

            status, steered, _ = action("steer", ids[2])
            assert status == 200, steered
            wait(lambda: not call("GET", q)["items"])
            Model.release.set()
            wait(lambda: len(Model.calls) >= 3)
            assert call("GET", "/api/v1/runs/" + run["id"])["cancel_requested"]
            last_inputs = [[x for x in body["messages"] if x["role"] == "user"][-1]["content"]
                           for body in Model.calls[:3]]
            assert last_inputs == ["original running task", "queued-2", "queued-0"], last_inputs
            assert call("GET", path + "/draft")["text"] == "queued-1"
            wait(lambda: all(row["terminal"] for row in call("GET", "/api/v1/runs")["items"]))
            assert call("DELETE", path + "/attachments/" + image_id, expected=409)["error"]["code"] == "attachment_in_use"
            backup_status, _, backup = request(port, "GET", path + "/backup")
            assert backup_status == 200 and b"queue-withdrawn/" in backup, (backup_status, backup[:500])

            # A stopped/failed predecessor holds subsequent messages. A manual
            # resume is needed, so a page reload cannot silently restart work.
            Model.started.clear(); Model.release.clear(); Model.hold = True
            wait(lambda: all(row["terminal"] for row in call("GET", "/api/v1/runs")["items"]))
            second = call("POST", path + "/runs", {"prompt": "stop fixture"}, 202)
            assert Model.started.wait(5)
            fourth = "4" * 32
            call("POST", q, {"id": fourth, "text": "after stop", "first": False, "managed": True}, 201)
            wait(lambda: call("GET", q)["last_run_id"] == second["id"])
            call("DELETE", "/api/v1/runs/" + second["id"])
            paused = wait(lambda: (state if (state := call("GET", q))["paused"] else None))
            assert paused["error"] == "queue_stopped" and paused["items"][0]["id"] == fourth
            Model.release.set()
            status, resumed, _ = action("resume")
            assert status == 200, resumed
            wait(lambda: not call("GET", q)["items"])

            # Replay the on-disk handoff state immediately after draft commit,
            # including a subsequent user edit. Recovery must never overwrite it.
            wait(lambda: all(row["terminal"] for row in call("GET", "/api/v1/runs")["items"]))
            saved = disk_queue()
            stop()
            saved["schema_version"] = 8
            saved["items"] = [{"id": ids[1], "text": "queued-1", "attachments": [image_id],
                "priority": False, "profile": profile, "state": "editing", "edit": extraction}]
            saved["actions"] = [a for a in saved["actions"] if a["id"] != extraction["id"]]
            saved["last_run_id"] = ""
            session_home = home / "sessions/default" / session["id"]
            (session_home / "queue.json").write_text(json.dumps(saved), encoding="utf-8")
            saved_draft = json.loads((session_home / "draft.json").read_text(encoding="utf-8"))
            saved_draft["revision"] += 1
            saved_draft["text"] = "user edited restored draft"
            (session_home / "draft.json").write_text(json.dumps(saved_draft), encoding="utf-8")
            start()
            wait(lambda: not call("GET", q)["items"])
            assert call("GET", path + "/draft")["text"] == "user edited restored draft"
            assert call("POST", q, {"id": ids[1], "text": "queued-1", "first": False}, 409)["error"]["code"] == "queue_item_consumed"
            # A paused, obsolete steering reservation must permit replanning.
            # Explicit resume clears its old cancellation target and priorities.
            saved = disk_queue()
            stop()
            saved.update(schema_version=8, managed=True, paused=True, error="queue_run_changed",
                cancel_run_id=second["id"], last_run_id=second["id"], items=[
                    {"id": "5" * 32, "text": "old priority", "attachments": [], "priority": True, "state": "pending"},
                    {"id": "6" * 32, "text": "replanned first", "attachments": [], "priority": False, "state": "pending"}])
            (session_home / "queue.json").write_text(json.dumps(saved), encoding="utf-8")
            start()
            status, replanned, _ = action("move", "6" * 32, "5" * 32)
            assert status == 200 and replanned["data"]["items"][0]["id"] == "6" * 32, replanned
            status, resumed, _ = action("resume")
            assert status == 200 and resumed["data"]["cancel_run_id"] == "", resumed
            assert all(not row["priority"] for row in resumed["data"]["items"]), resumed
            wait(lambda: not call("GET", q)["items"])
            # Cancellation owns the input identity before any native run exists.
            # Its text/images remain recoverable, including across a restart.
            wait(lambda: all(row["terminal"] for row in call("GET", "/api/v1/runs")["items"]))
            session = call("POST", "/api/v1/sessions", {"project_id": "default", "title": "Preflight cancel",
                "agent_id": "mdo.default", "model_id": "queue-fixture", "protocol": "openai-chat-completions",
                "reasoning_effort": "none"}, 201)
            path = f'/api/v1/projects/default/sessions/{session["id"]}'
            q = path + "/queue"
            cancelled = "a" * 32
            calls_before = len(Model.calls)
            call("POST", q, {"id": cancelled, "text": "cancel before preparation", "first": False,
                "stage": True, "managed": True, "profile": profile}, 201)
            outcome = call("POST", q + "/" + cancelled + "/cancel")
            assert outcome["state"] == "cancelled" and outcome["terminal"] and not outcome["executed"], outcome
            assert call("GET", q)["items"][0]["state"] == "cancelled"
            assert call("POST", q, {"id": cancelled, "text": "cancel before preparation", "first": False}, 409)["error"]["code"] == "queue_item_consumed"
            stop(); start()
            assert call("GET", q + "/" + cancelled)["phase"] == "cancelled"
            assert len(Model.calls) == calls_before
            backup_status, _, backup = request(port, "GET", path + "/backup")
            assert backup_status == 200 and b"queue-cancellations/" in backup, (backup_status, backup[:500])
            newer = "b" * 32
            call("POST", q, {"id": newer, "text": "after preflight cancel", "first": False,
                "managed": True, "profile": profile}, 201)
            # Only a user's explicit continue releases a stopped queue.
            status, _, _ = action("resume")
            assert status == 200
            wait(lambda: len(Model.calls) == calls_before + 1)
            wait(lambda: len(call("GET", q)["items"]) == 1)
            assert call("GET", q)["items"][0]["id"] == cancelled
            status, restored, _ = action("withdraw", cancelled, draft_revision=call("GET", path + "/draft")["revision"])
            assert status == 200 and not restored["data"]["items"], restored
            assert call("GET", path + "/draft")["text"] == "cancel before preparation"
            early = "c" * 32
            assert call("POST", q + "/" + early + "/cancel")["state"] == "cancelled"
            assert call("POST", q, {"id": early, "text": "late arrival", "first": False}, 409)["error"]["code"] == "queue_item_consumed"
            held = "d" * 32
            before_held = len(Model.calls)
            call("POST", q, {"id": held, "text": "durable edit reservation", "first": False,
                "managed": True, "stage": True, "hold_for_edit": True, "profile": profile}, 201)
            assert call("PUT", q + "/" + held, {"state": "pending"}, 409)["error"]["code"] == "queue_state_conflict"
            assert action("resume")[0] == 200
            stop(); start()
            assert call("GET", q)["items"][0]["hold_for_edit"]
            assert len(Model.calls) == before_held, "a crash between edit phases cannot execute an unconfirmed replacement"
            call("POST", q + "/" + held + "/cancel")
            assert not call("GET", q)["items"][0].get("hold_for_edit")

            # A power loss can leave an admission claim without a reserved
            # run. Never replay it and never report perpetual preparation.
            orphan = "e" * 32
            session_home = home / "sessions/default" / session["id"]
            saved = disk_queue()
            stop()
            saved.update(schema_version=8, managed=True, paused=False, error="", actions=[],
                         last_run_id="", cancel_run_id="", items=[
                {"id": orphan, "text": "unresolved claim", "attachments": [],
                 "priority": False, "state": "sending"}])
            (session_home / "queue.json").write_text(json.dumps(saved), encoding="utf-8")
            receipt = session_home / "queue-receipts" / (orphan + ".json")
            receipt.write_text(json.dumps({"schema_version": 2, "id": orphan, "state": "starting"}), encoding="utf-8")
            start()
            uncertain = wait(lambda: (state if (state := call("GET", q))["paused"] else None))
            assert uncertain["error"] == "queue_confirmation_pending", (uncertain["error"], uncertain["items"][0])
            assert uncertain["items"][0]["id"] == orphan and receipt.exists()
            assert len(Model.calls) == before_held

            capacity_session = call("POST", "/api/v1/sessions", {
                "project_id": "default", "title": "Queue capacity QA", "agent_id": "mdo.default",
                "model_id": "queue-fixture", "protocol": "openai-chat-completions"}, 201)
            capacity_path = f'/api/v1/projects/default/sessions/{capacity_session["id"]}'
            capacity_queue = capacity_path + "/queue"
            draft_path = capacity_path + "/draft/submissions"
            intent_id = "a" * 32
            long_text = "abcd " * 62000 + "容量测试"
            stage = {"id": intent_id, "text": long_text, "first": False, "stage": True}
            saved_draft = call("GET", capacity_path + "/draft")
            call("PUT", capacity_path + "/draft", {"revision": saved_draft["revision"], "text": long_text})
            for item in ids:
                call("POST", draft_path, {"id": item, "text": long_text,
                    "attachments": [], "interrupt": False, "state": "prepared"}, 201)
                call("POST", capacity_queue, {**stage, "id": item}, 201)
            snapshot = call("GET", capacity_queue)
            assert snapshot["remaining_items"] == 253 and "remaining_text_bytes" not in snapshot
            assert all(item["text"] == long_text for item in snapshot["items"])
            stop(); start()
            drafts = call("GET", capacity_path + "/draft")
            assert drafts["text"] == long_text and len(drafts["submissions"]) == 3
            assert all(item["text"] == long_text for item in drafts["submissions"])
            for item in ids:
                call("DELETE", draft_path + "/" + item)
                call("DELETE", capacity_queue + "/" + item)

            # The normal managed queue dispatch sends the complete long input
            # to the provider. The fixture has a sufficiently large window.
            previous_calls = len(Model.calls)
            call("POST", capacity_queue, {**stage, "stage": False, "managed": True}, 201)
            wait(lambda: len(Model.calls) > previous_calls)
            assert next(msg["content"] for msg in reversed(Model.calls[-1]["messages"])
                        if msg["role"] == "user") == long_text
            wait(lambda: all(row["terminal"] for row in call("GET", "/api/v1/runs")["items"]))

            # Fill the item budget. Restart with an on-disk queue that already
            # exceeds the former byte budget when the last input is appended.
            stop()
            capacity_file = home / "sessions/default" / capacity_session["id"] / "queue.json"
            rows = [{"id": f"{i:032x}", "text": '"' * 700 + "x", "state": "staged",
                     "attachments": [], "priority": False} for i in range(1, 256)]
            capacity_file.write_text(json.dumps({"schema_version": 7, "items": rows,
                "discard_images": []}), encoding="utf-8")
            start()
            assert call("GET", capacity_queue)["remaining_items"] == 1
            last = {**stage, "id": f"{256:032x}"}
            overflow = {**stage, "id": f"{257:032x}"}
            assert call("POST", capacity_queue, last, 201)["remaining_items"] == 0
            call("POST", draft_path, {"id": overflow["id"], "text": long_text,
                "attachments": [], "interrupt": False, "state": "prepared"}, 201)
            intent_id = overflow["id"]
            claim_path = draft_path + "/" + intent_id
            call("PUT", claim_path, {"state": "posting", "expected_state": "prepared"})
            assert call("POST", capacity_queue, overflow, 422)["error"]["code"] == "queue_full"
            call("PUT", claim_path, {"state": "waiting_capacity"})
            stop(); start()
            assert call("GET", capacity_path + "/draft")["submissions"][0]["state"] == "waiting_capacity"
            assert [item["id"] for item in call("GET", capacity_queue)["items"]] == [
                row["id"] for row in rows] + [last["id"]]
            call("DELETE", capacity_queue + "/" + rows[0]["id"])
            claim = {"state": "posting", "expected_state": "waiting_capacity"}

            def try_claim():
                return request(port, "PUT", claim_path, body=json.dumps(claim).encode(),
                               headers={"Content-Type": "application/json"})

            with ThreadPoolExecutor(max_workers=2) as pool:
                attempts = [pool.submit(try_claim) for _ in range(2)]
                claims = sorted((attempt.result(timeout=10) for attempt in attempts), key=lambda result: result[0])
            assert [result[0] for result in claims] == [200, 409], claims
            assert json.loads(claims[1][2])["error"]["code"] == "draft_state_conflict"
            assert call("POST", capacity_queue, overflow, 201)["remaining_items"] == 0
            call("DELETE", claim_path)
            assert sum(item["id"] == intent_id for item in call("GET", capacity_queue)["items"]) == 1

            print("Queue runtime: long draft recovery, full model input, count-only admission and exclusive claims: PASS")
        except BaseException:
            if process and process.poll() is None:
                try:
                    if 'q' in locals(): print("QUEUE", call("GET", q))
                    print("RUNS", call("GET", "/api/v1/runs"))
                    print("MODEL_CALLS", len(Model.calls))
                except Exception:
                    pass  # Keep the original fixture failure and its log.
            log.flush()
            print((base / "queue.log").read_text(encoding="utf-8", errors="replace")[-9000:])
            raise
        finally:
            Model.release.set()
            stop()
            server.shutdown(); server.server_close(); log.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    parser.add_argument("--temp-root", type=Path, help="Disposable Home parent; use a native Linux filesystem when DrvFS lacks renameat2")
    args = parser.parse_args()
    check(args.host.resolve(), args.temp_root)

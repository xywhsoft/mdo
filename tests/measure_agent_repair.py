"""Replay a two-defect local repair on three Windows packs with an evidence-driven peer.

The peer knows the repair strategy, but can advance only on real tool results.
It cannot evaluate independent model reasoning, billing or task selection.
Only synthetic fixtures and loopback servers are used.
"""
import argparse
import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from unittest.mock import patch

from measure_agent_infrastructure import disk, ms, pin
from test_packed_agent_continuity import compact as request_summary
from test_packed_home_lease import site, start, stop, wait_bootstrap
from test_packed_token_economy import compact, configure_model
from test_responses_followup_runtime import api, terminal

SOURCE = """def intersect(lo, hi, other_lo, other_hi):
    start = min(lo, other_lo)
    end = min(hi, other_hi)
    return end - start
"""
SUITE = """from ranges import intersect
assert intersect(2, 8, 5, 12) == 3, 'OVERLAP_FAIL'
assert intersect(2, 4, 5, 10) == 0, 'DISJOINT_FAIL'
assert intersect(-8, -2, -7, -5) == 2
assert intersect(1, 5, 5, 9) == 0
assert intersect(1, 5, 1, 5) == 4
print('FIVE_TESTS_PASS')
"""
SOLUTION = SOURCE.replace("min(lo", "max(lo").replace("return end - start", "return max(0, end - start)")
SUMMARY = """## Goal
Repair ranges.py for half-open intervals, issue QA-271. Confirm the private audit code {code}.
## Constraints & Preferences
Do not change the test suite. Preserve the API. Only use the isolated workspace.
## Progress
Two independent bugs were reproduced with OVERLAP_FAIL and DISJOINT_FAIL. FIVE_TESTS_PASS was observed after editing.
## Key Decisions
Use max for the lower bound and min for the upper bound. Clamp the difference at zero.
## Next Steps
After restart rerun the exact test program and check the source again. Report the audit code.
## Critical Context
Use ranges.py and checks.py, not a stale source snapshot. The input interval excludes its right endpoint.
"""
CHECK = ("exec", dict(argv=[sys.executable, "-B", "checks.py"], timeout_ms=8000))


def edit(old, new):
    return "edit", dict(path="ranges.py", edits=[dict(old_text=old, new_text=new)])


def read(name):
    return "read", dict(path=name)


def seed(project, pages):
    project.mkdir(parents=True)
    (project/"ranges.py").write_bytes(SOURCE.encode())
    (project/"checks.py").write_bytes(SUITE.encode())
    for i in range(pages):
        rows = [f"{i:02d}/{j:03d} validated interval record {j * 97 + i} " + "x"*48 for j in range(80)]
        if i == 0:
            rows[39] = "audit code AQ-40679"
        (project/f"batch-{i}.txt").write_bytes(("\n".join(rows)+"\n").encode())


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            data = self.rfile.read(int(self.headers["Content-Length"]))
            reply = self.server.task.respond(json.loads(data), len(data))
            body = compact(reply).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception as error:
            self.server.task.failure = error
            self.send_error(400)


class Repair:
    def __init__(self, pages):
        self.pages = pages
        self.phase = ""
        self.calls = []
        self.failure = None
        self.index = self.repairs = self.explicit = self.omissions = 0
        self.phases = []

    def respond(self, request, size):
        self.index += 1
        values = [item["output"] for item in request["input"] if item["type"] == "function_call_output"]
        text = compact(request["input"])
        last = values[-1] if values else ""
        final, tools = "", []
        n = self.index
        if self.phase == "repair":
            if n == 1:
                tools = [read("ranges.py"), read("checks.py")]
            elif n == 2:
                assert "min(lo, other_lo)" in values[-2] and "DISJOINT_FAIL" in last
                tools = [CHECK]
            elif n == 3:
                assert "OVERLAP_FAIL" in last, last[:500]
                tools = [edit("min(lo, other_lo)", "max(lo, other_lo)")]
            elif n in (4, 6):
                assert "status: success" in last, last[:500]
                self.repairs += 1
                tools = [CHECK]
            elif n == 5:
                assert "DISJOINT_FAIL" in last, last[:500]
                tools = [edit("return end - start", "return max(0, end - start)")]
            elif n == 7:
                assert "FIVE_TESTS_PASS" in last, last[:500]
                tools = [read("ranges.py")]
            elif n == 8:
                assert "max(0, end - start)" in last
                tools = [read("ranges.py")]
            else:
                assert n == 9 and "status: success" in last
                final = "Fixed both interval boundaries in ranges.py. All five cases passed."
        elif self.phase == "audit":
            if n > 1:
                for j, value in enumerate(values[-4:]):
                    prefix = f"{(n-2)*4+j:02d}/"
                    assert prefix+"000" in value and prefix+"079" in value, prefix
            if n <= self.pages // 4:
                tools = [read(f"batch-{i}.txt") for i in range(4*(n-1), 4*n)]
            else:
                final = "Checked all audit records."
        elif self.phase == "recall":
            if "AQ-40679" not in text:
                assert n == 1, last[:180]
                tools = [read("batch-0.txt")]
                self.explicit += 1
                self.omissions += 1
            else:
                final = "Audit code AQ-40679. Preserve the half-open boundary rule."
        elif self.phase == "summary":
            assert n == 1 and "QA-271" in text and "FIVE_TESTS_PASS" in text
            assert "AQ-40679" in text
            final = SUMMARY.format(code="AQ-40679")
        elif self.phase == "verify":
            assert "Critical Context" in text and "QA-271" in text and "AQ-40679" in text, text[:260]
            if n == 1:
                tools = [read("ranges.py")]
            elif n == 2:
                assert "max(0, end - start)" in last and "max(lo, other_lo)" in last
                tools = [CHECK]
            else:
                assert n == 3 and "FIVE_TESTS_PASS" in last
                final = "QA-271 verified after restart. AQ-40679. All five cases passed."
        else:
            assert self.phase == "followup" and n == 1
            assert "AQ-40679" in text and "FIVE_TESTS_PASS" in text
            final = "Adjacent half-open ranges have zero overlap. AQ-40679."
        seq = len(self.calls) + 1
        items = [dict(type="function_call", name=name, arguments=compact(args), call_id=f"c{seq}_{i}")
                 for i, (name, args) in enumerate(tools)]
        if final:
            items = [dict(type="message", role="assistant", phase="final_answer",
                          content=[dict(type="output_text", text=final)])]
        self.calls.append((self.phase, request, size, items))
        if tools:
            items = [dict(type="reasoning", id=f"rs_{seq}", summary=[], encrypted_content=f"sealed-{seq}")] + items
        return dict(id=f"resp_{seq}", model=request["model"], object="response", status="completed",
                    output=items, usage=dict(input_tokens=5000, output_tokens=50))


def measure(encoder, task):
    # Include instructions and tool schemas at most once per call. When the
    # request envelope changes, no prefix reuse is credited for that request.
    def tokens(value):
        return len(encoder.encode_ordinary(value if isinstance(value, str) else compact(value)))

    def count(item):
        if item["type"] == "function_call":
            return tokens(item["name"]) + tokens(item["arguments"])
        if item["type"] == "function_call_output":
            return tokens(item["output"])
        if item.get("role"):
            parts = item["content"]
            return tokens(parts if isinstance(parts, str) else "".join(p.get("text", "") for p in parts))
        return tokens(item)

    rows, previous = [], None
    for phase, request, size, output in task.calls:
        items = request["input"]
        head = {k: v for k, v in request.items() if k != "input"}
        base = tokens(head.get("instructions", "")) + (tokens(head["tools"]) if "tools" in head else 0)
        total = base + sum(map(count, items))
        reusable = mutations = 0
        if previous and phase != "summary" and previous[0] != "summary":
            if previous[1] == head:
                reusable = base
                for a, b in zip(items, previous[2]):
                    if a != b:
                        break
                    reusable += count(a)
            mutations = sum(i >= len(items) or item != items[i] for i, item in enumerate(previous[2]))
        rows.append(dict(phase=phase, input=total, reusable=reusable, fresh=total-reusable,
                         output=sum(map(count, output)), mutations=mutations, body_bytes=size,
                         tools=sum(item["type"] == "function_call" for item in output)))
        previous = phase, head, items
    sums = {key: sum(r[key] for r in rows) for key in rows[0] if key != "phase"}
    summaries = [row for row in rows if row["phase"] == "summary"]
    sums.update(requests=len(rows), peak=max(row["input"] for row in rows),
                summary_input=sum(r["input"] for r in summaries), summary_output=sum(r["output"] for r in summaries),
                summaries=len(summaries), cache_read=None, cache_write=None, hidden_reasoning=None,
                input_equivalent={str(d): round(sums["fresh"]+sums["reusable"]/d) for d in (20, 50, 100)})
    return dict(estimate=sums, rows=rows)


def exercise(binary, encoder, pages):
    task = Repair(pages)
    report = dict(sha256=hashlib.sha256(binary.read_bytes()).hexdigest(), pages=pages)
    with tempfile.TemporaryDirectory(prefix="interval-qa-") as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        peer.task = task
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        base = Path(tmp)
        directory, port = site(base, "app", binary)
        config = directory/"xs.json"
        config.write_text(compact(dict(json.loads(config.read_bytes()), engine={"workers": 1})), encoding="utf8")
        home = base/"home"
        project = home/"workspace"
        seed(project, pages)
        proc = None

        def launch():
            nonlocal proc
            proc = start(directory, binary, home, dict(os.environ, HOME=tmp, USERPROFILE=tmp,
                         USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="local-only"))
            pin(ctypes.c_void_p(int(proc._handle)))
            assert wait_bootstrap(proc, port, directory/"packed.log")[1]["data"]["ready"]

        def turn(phase, prompt):
            task.phase, task.index = phase, 0
            try:
                if phase == "summary":
                    request_summary(port, session["id"])
                else:
                    run, _ = api(port, "POST", path+"/runs", dict(prompt=prompt))
                    result = terminal(port, run)
                    assert result["state"] == "succeeded" and not result["compactions"], (phase, result)
            finally:
                if task.failure:
                    raise task.failure
            task.phases.append(phase)

        try:
            launch()
            configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1", "openai-responses", parallel=True)
            session, _ = api(port, "POST", "/api/v1/sessions", dict(project_id="default", model_id="queue-fixture",
                agent_id="mdo.default", permission_profile="full-access", protocol="openai-responses",
                reasoning_effort="medium", max_output_tokens=2048))
            path = "/api/v1/projects/default/sessions/"+session["id"]
            begin = time.perf_counter()
            turn("repair", "QA-271. Repair half-open interval intersection. Use checks.py and leave it unchanged.")
            turn("audit", f"Check the {pages} numbered audit batches in groups of four.")
            turn("recall", "What audit code is in batch 0? Check the original if needed.")
            for i in range(3):
                turn("followup", f"Confirm the adjacent case and audit code. Review {i}.")
            turn("summary", "")
            stop(proc)
            launch()
            turn("verify", "Resume the repair. Read the implementation, retest and report the issue and code.")
            report.update(total_ms=ms(time.perf_counter()-begin), phases=task.phases, edits=task.repairs,
                          extra_reads=task.explicit, missing_on_recall=task.omissions)
            assert (project/"ranges.py").read_text() == SOLUTION
            assert (project/"checks.py").read_bytes() == SUITE.encode()
            subprocess.run([sys.executable, "-B", "checks.py"], cwd=project, check=True, timeout=8)
            assert task.repairs == 2
        finally:
            if proc:
                stop(proc)
            peer.shutdown()
        report.update(measure(encoder, task))
        report["disk"] = disk(home/"sessions/default"/session["id"])
        return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pages", type=int, choices=(24, 96), default=24)
    for key in ("p0", "pair", "current", "report"):
        parser.add_argument("--"+key, type=Path, required=True)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("Windows is required for affinity")
    from tiktoken import get_encoding
    with patch("tiktoken.load.read_file", side_effect=AssertionError("pre-cache o200k_base first")):
        encoder = get_encoding("o200k_base")
    reports = {}
    for key in ("p0", "pair", "current"):
        reports[key] = row = exercise(getattr(args, key).resolve(), encoder, args.pages)
        args.report.write_text(json.dumps(reports, indent=2)+"\n", encoding="utf8")
        print(key, row["estimate"], row["extra_reads"], row["total_ms"], flush=True)
    assert reports["current"]["estimate"]["mutations"] == 0

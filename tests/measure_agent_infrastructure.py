"""Offline three-build comparison. Run on Windows with a pre-cached o200k_base.

Uses one XS worker on one logical processor. Tools may spawn worker threads.
The prefix estimates assume a cache that covers only entire unchanged items.
No provider usage, cache writes, hidden reasoning or real prices are inferred.
"""
import argparse
import ctypes as ct
import hashlib
import json
import os
import statistics
import tempfile
import threading
import time
from collections import Counter
from functools import lru_cache
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

import test_packed_context_prefix as prefix
from test_packed_home_lease import request, site, start, stop, wait_bootstrap
from test_packed_token_economy import compact, configure_model

now = time.perf_counter


class Memory(ct.Structure):
    _fields_ = [("size", ct.c_uint32), ("faults", ct.c_uint32)] + [
        (field, ct.c_size_t) for field in ("peak", "rss", "pp", "p", "np", "n", "page", "peak_page")]


def checked(ok):
    if not ok:
        raise ct.WinError()


def pin(handle):
    proc, system = ct.c_size_t(), ct.c_size_t()
    kernel = ct.windll.kernel32
    checked(kernel.GetProcessAffinityMask(handle, ct.byref(proc), ct.byref(system)))
    mask = ct.c_size_t(proc.value & -proc.value)
    checked(kernel.SetProcessAffinityMask(handle, mask))
    return mask.value


def usage(handle):
    memory = Memory()
    memory.size = ct.sizeof(memory)
    checked(ct.windll.psapi.GetProcessMemoryInfo(handle, ct.byref(memory), memory.size))
    times = [ct.c_uint64() for _ in range(4)]
    checked(ct.windll.kernel32.GetProcessTimes(handle, *(ct.byref(v) for v in times)))
    return dict(peak_rss=memory.peak, cpu_ms=round(sum(t.value for t in times[2:])/10000, 2))


def disk(session):
    counts = Counter()
    for p in session.rglob("*"):
        if p.is_file():
            rel = p.relative_to(session)
            category = rel.parts[0] if len(rel.parts) > 1 else p.name
            if category == "artifacts":
                category = "receipts" if p.suffix == ".receipt" else (
                    "locks" if p.suffix == ".lock" else "artifacts")
            counts[category] += p.stat().st_size
    return dict(total=sum(counts.values()), breakdown=dict(counts))


def estimates(encoder, peer):
    @lru_cache(maxsize=2048)
    def tokens(s):
        return len(encoder.encode_ordinary(s))

    def count(item):
        kind = item.get("role") or item.get("type")
        if kind in ("developer", "system", "user"):
            value = item["content"]
            if isinstance(value, list):
                value = "".join(part.get("text", "") for part in value)
            return tokens(value)
        if kind == "function_call":
            return tokens(item["name"]) + tokens(item["arguments"])
        if kind == "function_call_output":
            return tokens(item["output"])
        return tokens(compact(item))

    rows, output, read_paths = [], 0, set()
    old, previous = [], None
    for i, call in enumerate(peer.calls):
        header = {k: v for k, v in call.items() if k != "input"}
        base = tokens(call.get("instructions") or "") + tokens(compact(call["tools"]))
        items = call["input"]
        same = 0
        if previous == header:
            same = base
            for a, b in zip(items, old):
                if a != b:
                    break
                same += count(a)
        total = base + sum(map(count, items))
        rows.append(dict(input=total, reusable=same, fresh=total-same,
                         body_bytes=peer.lengths[i], changed_header=i>0 and previous != header))
        old, previous = items, header
        batch = peer.batches[i] if i < len(peer.batches) else []
        read_paths.update(batch)
        output += sum(count(v) for v in prefix.response(i+1, batch)["output"] if v["type"] != "reasoning")
    sums = {key: sum(v[key] for v in rows) for key in rows[0]}
    sums.update(peak_input=max(r["input"] for r in rows), peak_body=max(peer.lengths),
                output_excluding_reasoning=output, hidden_reasoning=None, cache_read=None,
                cache_write=None, rereads=sum(map(len, peer.batches))-len(read_paths), summaries=0, input_equivalent={
                    str(ratio): round(sums["fresh"] + sums["reusable"]/ratio) for ratio in (20, 50, 100)})
    return dict(estimate=sums, rows=rows)


class ClockPeer(prefix.Peer):
    def do_POST(self):
        self.server.stamps.append(now())
        self.server.lengths.append(int(self.headers["Content-Length"]))
        super().do_POST()


def ms(value):
    return round(value*1000, 2)


def measure(packed, encoder):
    with tempfile.TemporaryDirectory(prefix="mdo-cost-") as tmp, ThreadingHTTPServer(
            ("127.0.0.1", 0), ClockPeer) as peer:
        peer.stamps, peer.lengths = [], []
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        root = Path(tmp)
        path, port = site(root, "local", packed)
        config = path/"xs.json"
        config.write_text(compact(dict(json.loads(config.read_bytes()), engine={"workers": 1})), encoding="utf8")
        home, project = root/"mdo-home", root/"sample"
        project.mkdir()
        env = dict(os.environ, USERPROFILE=str(root), USE_WEBVIEW="0", MDO_QUEUE_FIXTURE_KEY="loopback-only")
        proc = None
        report = dict(size=packed.stat().st_size, sha256=hashlib.sha256(packed.read_bytes()).hexdigest())

        def launch(stage):
            nonlocal proc
            stamp = now()
            proc = start(path, packed, home, env)
            report[stage+"_mask"] = pin(ct.c_void_p(int(proc._handle)))
            assert wait_bootstrap(proc, port, path/"packed.log")[1]["data"]["ready"]
            report[stage+"_bootstrap_ms"] = ms(now() - stamp)

        def restart(sid):
            nonlocal session, resume
            report["turn1_ms"] = ms(now()-begin)
            report["turn1"] = usage(ct.c_void_p(int(proc._handle)))
            stop(proc)
            session = home/"sessions"/"tester"/sid
            report["disk1"] = disk(session)
            launch("warm")
            resume = now()

        session = resume = None
        try:
            launch("cold")
            with patch.object(prefix.model_fixture, "model_catalog", prefix.catalog):
                configure_model(port, f"http://127.0.0.1:{peer.server_port}/v1",
                                "openai-responses", parallel=True)
            assert request(port, "POST", "/api/v1/projects",
                           dict(id="tester", name="sample", workspace_root=str(project)))[0] == 201
            batches = prefix.generate_files(project)
            begin = now()
            calls = prefix.exercise(port, peer, batches, restart)
            report["turn2_ms"] = ms(now()-resume)
            report["total_ms"] = ms(now()-begin)
            report["turn2"] = usage(ct.c_void_p(int(proc._handle)))
        finally:
            if proc:
                stop(proc)
            peer.shutdown()
        report.update(prefix.validate(calls))
        report["disk2"] = disk(session)
        starts = peer.stamps
        report["first_request_ms"] = ms(starts[0] - begin)
        report["resume_request_ms"] = ms(starts[39] - resume)
        gaps = [b-a for a, b in zip(starts, starts[1:])]
        report["early_gap_ms"] = ms(statistics.median(gaps[:10]))
        report["late_gap_ms"] = ms(statistics.median(gaps[-10:]))
        done = [d for line in (session/"ui-events.jsonl").read_bytes().splitlines()
                if (d := json.loads(line))["kind"] == 4]
        assert len(done) == len(peer.calls)
        first = [d.get("model_timing", {}).get("first_token_ms") for d in done]
        report["first_token_ms"] = statistics.median(first) if None not in first else None
        report.update(estimates(encoder, peer))
        return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("p0", "pair", "current", "report"):
        parser.add_argument("--"+key, type=Path, required=True)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("Windows is required for affinity and process counters")
    from tiktoken import get_encoding
    # Prevent a cache miss or corrupt cached file from causing a download.
    with patch("tiktoken.load.read_file", side_effect=AssertionError("pre-cache o200k_base first")):
        encoder = get_encoding("o200k_base")
    results = {}
    for key in ("p0", "pair", "current"):
        results[key] = result = measure(getattr(args, key).resolve(), encoder)
        print(key, len(result["changes"]), result["total_ms"], result["estimate"], flush=True)
        args.report.write_text(json.dumps(results, indent=2)+"\n", encoding="utf8")
    assert results["p0"]["changes"] and results["pair"]["changes"]
    assert not results["current"]["changes"]


if __name__ == "__main__":
    main()

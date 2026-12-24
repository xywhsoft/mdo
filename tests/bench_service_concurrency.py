"""Local, disposable HTTP + AI workload. No credentials or cloud calls."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess
from threading import Lock
from time import perf_counter, sleep, time_ns

from service_fixture import free_port, isolated, until
from test_queue_actions_runtime import Model
from test_service_access_runtime import change, provision
from test_service_runs_runtime import http, submit, task


class Delayed(Model):
    lock = Lock()
    active = peak = 0

    def do_POST(self):
        model = type(self)
        with self.lock:
            model.active += 1
            model.peak = max(model.active, model.peak)
        try:
            if model.gated:
                assert self.release.wait(90), "model gate not released"
            sleep(0.5)
            super().do_POST()
        finally:
            with self.lock:
                model.active -= 1


def measure(label, workers, count, operation):
    def timed(i):
        start = perf_counter()
        result = operation(i)
        return (perf_counter() - start) * 1000, result

    start = perf_counter()
    with ThreadPoolExecutor(workers) as pool:
        rows = list(pool.map(timed, range(count)))
    seconds = perf_counter() - start
    ms = sorted(row[0] for row in rows)
    print(json.dumps(dict(label=label, clients=workers, count=count,
                          per_second=round(count / seconds, 1), p50_ms=round(ms[count // 2], 2),
                          p95_ms=round(ms[(count * 95 - 1) // 100], 2), max_ms=round(ms[-1], 2))), flush=True)
    return [row[1] for row in rows]


def profile_writes(f):
    # Probe only the disposable app copy. No paths, request data or secrets.
    path = f.base / "src/storage/home.c"
    source = path.read_text(encoding="utf-8")
    start = source.index("bool MdoHomeAtomicWrite(")
    end = source.index("\n}", start)
    body = source[start:end]
    lock = "xrtMutexLock(g_MdoHome.Lock);"
    unlock = "xrtMutexUnlock(g_MdoHome.Lock);"
    assert body.count(lock) == body.count(unlock) == 1
    body = body.replace(lock, "uint64 T0=MdoMonotonicUs(); " + lock + " uint64 T1=MdoMonotonicUs();")
    groups = ("intents/", "sessions.json", "pending.json", "/runs/", "request.json", "result.json",
              "queue-receipts/", "queue.json", "meta.json", "workbench-baselines/",
              "turn-ledger.json", "turn-recovery.json", "run-restart")
    label = "".join(f'strstr(Path,"{s}") ? "{s.strip("/").split(".")[0]}" : ' for s in groups)
    body = body.replace(unlock, "uint64 T2=MdoMonotonicUs(); " + unlock + r'''
    fprintf(stderr,"atomic_us=%llu,%llu,%s\n",(unsigned long long)(T1-T0),
        (unsigned long long)(T2-T1),''' + label + '"other");\n')
    path.write_text(source[:start] + body + source[end:], encoding="utf-8")

    def span(file, name, begin, end):
        path = f.base / "src" / file
        text = path.read_text(encoding="utf-8")
        assert text.count(begin) == 1, name
        text = text.replace(begin, f"uint64 bench_{name}=MdoMonotonicUs();\n    " + begin)
        pos = text.index(end, text.index(begin))
        probe = (f'fprintf(stderr,"stage_us={name},%llu\\n",'
                 f'(unsigned long long)(MdoMonotonicUs()-bench_{name}));\n    ')
        text = text[:pos] + probe + text[pos:]
        path.write_text(text, encoding="utf-8")

    span("application/session_create.inc.c", "create_lock", "if (Options.RequestedId && (!g_MdoApiSessionCreateLock",
         "bool Ok = MdoCreateOrMatchSession(")
    span("sessions/manager.c", "capture", "if (g_MdoSessions.WorkspaceCapture && !(Options->SkipGitBaseline",
         "Agent = MdoAgentSessionCreateWithRuntime(")
    span("service/runs.c", "prune", "const xvalue* Previous=SdkGet(Old,\"items\");",
         "xrtValueRelease(Old);")


def totals(rows):
    values = Counter()
    for name, us in rows:
        values[name.decode()] += int(us)
    return {key: round(value / 1000, 2) for key, value in values.items()}


def check(host, count, profile, gated, clients, apps=4, git_files=0, precreate=False, full_checks=0,
          no_git_baseline=False):
    with isolated(host, handler=Delayed, prepare=profile_writes if profile else None) as f:
        if git_files:
            repo = f.home / "workspace"
            repo.mkdir(exist_ok=True)
            env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}
            subprocess.run(["git", "init", "--quiet", "--template="], cwd=repo, check=True, env=env)
            for i in range(git_files):
                (repo / f"doc{i}.txt").write_bytes(bytes([65 + i % 25]) * 1024)
        f.model.gated = gated
        port = free_port()
        keys = []
        stripes = set()
        for i in range(apps):
            app, _, key = provision(f, f"client-{i}")
            stripes.add(app["id"][0])
            change(f, "update_app", app_id=app["id"], requests_per_minute=6000, max_active=8,
                   max_pending=count if full_checks else 100, capture_git_baseline=not no_git_baseline)
            keys.append(key)
        change(f, "configure", enabled=True, port=port)
        read = lambda i: http(port, keys[i % len(keys)])
        read(0)
        for readers in (1, 8, 24):
            measure("me", readers, 240, read)
        print(json.dumps(dict(apps=apps, stripes=len(stripes), git_files=git_files, precreate=precreate,
                              capture_git_baseline=not no_git_baseline)))
        if precreate:
            def create(i):
                return http(port, keys[i % apps], "/service/v1/sessions", 201, method="POST",
                            body=dict(external_id=f"independent-{i}"), idem=f"create-{i}", timeout=25)
            sessions = measure("create", clients, count, create)
        started = perf_counter()
        offset = (f.base / "host.log").stat().st_size
        def start(i):
            return submit(port, keys[i % len(keys)], f"submit-{i}",
                          dict(input=f"fixture {i}", external_id=f"independent-{i}"))
        runs = measure("submit", clients, count, start)
        assert len({r["run_id"] for r in runs}) == len({r["session_id"] for r in runs}) == count
        if precreate:
            assert all(s["session_id"] == r["session_id"] for s, r in zip(sessions, runs))
        def query(i):
            j = i % count
            result = task(port, keys[j % len(keys)], runs[j]["run_id"])
            assert result["session_id"] == runs[j]["session_id"]
            return result
        if gated:
            until(lambda: f.model.active >= min(8, count), seconds=20)
        states = measure("read_under_load", 16, count * 4, query)
        if gated:
            assert f.model.peak == min(8, count), f.model.peak
            assert not any(row["terminal"] for row in states)
            print(json.dumps(dict(held=f.model.active, statuses=sorted({r["status"] for r in states}))))
            if full_checks:
                directory = f.home / "service/apps" / app["id"]
                def snapshot():
                    return ((directory / "sessions.json").read_bytes(), (directory / "pending.json").read_bytes(),
                            set((directory / "intents/submit").glob("*.json")))
                def reject(i):
                    reply = submit(port, keys[0], f"busy-{i}", dict(input="busy", external_id=f"busy-{i}"), 429)
                    assert reply["error"]["code"] == "application_busy" and not reply["error"]["may_have_executed"]
                def replay(i):
                    assert start(i % count)["run_id"] == runs[i % count]["run_id"]
                before = snapshot()
                measure("full_reject", clients, full_checks, reject)
                measure("full_replay", clients, full_checks, replay)
                assert snapshot() == before
            released_ns = time_ns()
            f.model.release.set()
        def finish(i):
            def done():
                view = query(i)
                return view if view["terminal"] else None
            data = until(done, seconds=90)
            assert data["status"] == "succeeded" and data["output"]["text"] == "Done."
            assert data["usage"]["model_calls"] == 1
        measure("drain", 8, count, finish)
        assert len(f.model.calls) == count and f.child.poll() is None
        elapsed = perf_counter() - started
        if gated:
            # Pollers start in waves of eight. Measure every terminal result
            # from the same release instant, independently of polling order.
            jobs = f.home / "service/jobs"
            ages = sorted(((jobs / run["run_id"] / "result.json").stat().st_mtime_ns - released_ns)
                          / 1e6 for run in runs)
            print(json.dumps(dict(release_to_result_ms=dict(p50=round(ages[count // 2], 2),
                p95=round(ages[(count * 95 - 1) // 100], 2), maximum=round(ages[-1], 2)))))
        if profile:
            log = (f.base / "host.log").read_bytes()[offset:]
            rows = re.findall(rb"atomic_us=(\d+),(\d+),([\w-]+)", log)
            assert rows
            print(json.dumps(dict(writes=len(rows), wait_s=sum(int(a) for a, _, _ in rows) / 1e6,
                                  held_s=sum(int(b) for _, b, _ in rows) / 1e6,
                                  counts=Counter(name.decode() for _, _, name in rows),
                                  held_ms=totals((name, b) for _, b, name in rows),
                                  stage_ms=totals(re.findall(rb"stage_us=(\w+),(\d+)", log)))))
        print(json.dumps(dict(model_calls=len(f.model.calls), peak=f.model.peak,
                              elapsed_s=round(elapsed, 2))), flush=True)
        receipts = f.home / "workbench-baselines/default/sessions"
        for run in runs:
            path = receipts / (run["session_id"] + ".json")
            if no_git_baseline:
                assert not path.exists()
                continue
            record = json.loads(path.read_bytes())
            if git_files:
                assert record["available"] and record["tree"], record.get("reason")
            else:
                assert record["reason"] in ("git_not_repository", "git_unavailable"), record.get("reason")
        measure("me_after", 1, 120, read)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=32)
    parser.add_argument("--profile-writes", action="store_true")
    parser.add_argument("--hold", action="store_true", help="hold replies until the default eight slots are occupied")
    parser.add_argument("--clients", type=int, default=12)
    parser.add_argument("--apps", type=int, default=4)
    parser.add_argument("--git-files", type=int, default=0, help="initialize a local Git fixture with N one-KiB files")
    parser.add_argument("--no-git-baseline", action="store_true", help="opt out of Git capture for fixture apps")
    parser.add_argument("--precreate", action="store_true", help="time session creation separately from submission")
    parser.add_argument("--full-checks", type=int, default=0,
                        help="measure N rejections and N replays while the application's pending limit is full")
    args = parser.parse_args()
    if not (1 <= args.apps <= 64 and 1 <= args.clients and 1 <= args.jobs <= 100 * args.apps
            and 0 <= args.git_files <= 20000):
        parser.error("check app, client, job and workspace sizes against fixture limits")
    if args.full_checks and not (args.apps == 1 and args.hold and 1 <= args.full_checks <= 100):
        parser.error("--full-checks requires --apps 1 --hold and a count between 1 and 100")
    check(args.host, args.jobs, args.profile_writes, args.hold, args.clients,
          args.apps, args.git_files, args.precreate, args.full_checks, args.no_git_baseline)

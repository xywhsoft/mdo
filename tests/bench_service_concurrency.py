"""Local, disposable HTTP + AI workload. No credentials or cloud calls."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
from threading import Lock
from time import perf_counter, sleep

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


def check(host, count):
    with isolated(host, handler=Delayed) as f:
        port = free_port()
        keys = []
        for i in range(4):
            app, _, key = provision(f, f"client-{i}")
            change(f, "update_app", app_id=app["id"], requests_per_minute=6000, max_active=8)
            keys.append(key)
        change(f, "configure", enabled=True, port=port)
        read = lambda i: http(port, keys[i % len(keys)])
        read(0)
        for clients in (1, 8, 24):
            measure("me", clients, 240, read)
        started = perf_counter()
        def start(i):
            return submit(port, keys[i % len(keys)], f"submit-{i}",
                          dict(input=f"fixture {i}", external_id=f"independent-{i}"))
        runs = measure("submit", 12, count, start)
        assert len({r["run_id"] for r in runs}) == len({r["session_id"] for r in runs}) == count
        def query(i):
            j = i % count
            result = task(port, keys[j % len(keys)], runs[j]["run_id"])
            assert result["session_id"] == runs[j]["session_id"]
            return result
        measure("read_under_load", 16, count * 4, query)
        def finish(i):
            def done():
                view = query(i)
                return view if view["terminal"] else None
            data = until(done, seconds=90)
            assert data["status"] == "succeeded" and data["output"]["text"] == "Done."
            assert data["usage"]["model_calls"] == 1
        measure("drain", 8, count, finish)
        assert len(f.model.calls) == count and f.child.poll() is None
        print(json.dumps(dict(model_calls=len(f.model.calls), peak=f.model.peak,
                              elapsed_s=round(perf_counter() - started, 2))), flush=True)
        measure("me_after", 1, 120, read)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=32)
    args = parser.parse_args()
    check(args.host, args.jobs)

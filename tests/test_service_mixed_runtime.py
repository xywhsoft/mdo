"""Mixed SSE, synchronous waits and burst reads must leave room for control calls."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path

from bench_service_concurrency import Delayed
from service_fixture import free_port, isolated, until
from test_service_access_runtime import ADMIN, change, provision
from test_service_events_runtime import event, stream
from test_service_runs_runtime import RUNS, cancel, finished, http, submit, task


def check(host):
    with isolated(host, handler=Delayed) as f:
        port = free_port()
        f.model.gated = True
        keys = [provision(f, f"caller-{i}")[2] for i in range(4)]
        change(f, "configure", enabled=True, port=port)
        bodies = [dict(input="fixture", external_id=f"session-{i}") for i in range(9)]

        def send(i, wait=0, expected=202):
            return submit(port, keys[i % 4], f"submit-{i}", dict(bodies[i], wait_ms=wait), expected)

        runs = [send(i)["run_id"] for i in range(8)]
        until(lambda: f.model.active == 8, seconds=20)
        runs.append(send(8)["run_id"])
        assert task(port, keys[0], runs[8])["status"] == "queued"
        with ThreadPoolExecutor(max_workers=26) as workers, ExitStack() as stack:
            try:
                streams = [stack.enter_context(stream(port, keys[i], RUNS + "/" + runs[i] + "/events"))
                           for i in range(2)]
                for i, response in enumerate(streams):
                    row = event(response)
                    assert row["run_id"] == runs[i] and row["status"] == "running"
                waits = [workers.submit(send, i, 15000, 200) for i in (2, 3)]
                until(lambda: f.ui("GET", ADMIN)["connections"] == 4)
                assert send(4, 15000)["run_id"] == runs[4]
                assert http(port, keys[0], RUNS + "/" + runs[0] + "/events", 429)["error"]["code"] == "subscription_limit"

                def read(i):
                    j = i % 8
                    row = task(port, keys[j % 4], runs[j])
                    assert row["run_id"] == runs[j] and row["status"] == "running"
                    return row["request_id"]

                pending = [workers.submit(read, i) for i in range(120)]
                cancel(port, keys[0], runs[8])
                assert finished(port, keys[0], runs[8])["status"] == "cancelled"
                assert len({p.result() for p in pending}) == len(pending)
                assert all(not p.done() for p in waits)
            finally:
                f.model.release.set()
            for i, pending in enumerate(waits, 2):
                row = pending.result()
                assert row["run_id"] == runs[i] and row["status"] == "succeeded"
            for response in streams:
                assert event(response)["status"] == "succeeded" and event(response) is None
        for i in range(8):
            assert finished(port, keys[i % 4], runs[i])["usage"]["model_calls"] == 1
        until(lambda: f.ui("GET", ADMIN)["connections"] == 0)
        assert len(f.model.calls) == f.model.peak == 8 and f.child.poll() is None
        print("8 active jobs, 2 SSE, 2 held requests, 120 reads, queued cancel, capacity release PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

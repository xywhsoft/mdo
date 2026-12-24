"""Read-only binding cache in disposable XS instances, including quota exhaustion."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path

from service_fixture import free_port, isolated
from test_service_access_runtime import change, provision
from test_service_runs_runtime import submit, task


def instrument(f, small):
    ledger = f.base / "src/service/ledger.c"
    source = ledger.read_text(encoding="utf8")
    # Make both test applications contend for one slot deterministically.
    source = source.replace("xmutex* Lock = g_MdoServiceStripes[Stripe];",
                            "Stripe=0; xmutex* Lock = g_MdoServiceStripes[Stripe];")
    if small:
        source = source.replace("(24u * 1024u * 1024u)", "65536u")
    ledger.write_text(source, encoding="utf8")
    store = f.base / "src/service/store.c"
    source = store.read_text(encoding="utf8")
    source = source.replace("return xrtValueRetain(Cache->Parsed);",
        r'{ fprintf(stderr,"BIND-HIT\n"); fflush(stderr); return xrtValueRetain(Cache->Parsed); }')
    source = source.replace("bool Bypass=Scope.Previous || Scope.Rejections;",
        r'''bool Bypass=Scope.Previous || Scope.Rejections;
    if (Scope.Rejections) { fprintf(stderr,"BIND-REJECT\n"); fflush(stderr); }
    if (!xrtAllocationBudgetInfo(Cache->Budget,&Info) || Info.PeakBytes>Info.Limit)
        fprintf(stderr,"BIND-OVER\n");''')
    store.write_text("#include <stdio.h>\n" + source, encoding="utf8")


def check(host, small):
    with isolated(host, prepare=lambda f: instrument(f, small)) as f:
        port = free_port()
        apps = [provision(f, name) for name in ("one", "two")]
        change(f, "configure", enabled=True, port=port)
        runs = [submit(port, k, "same", dict(input="fixture", wait_ms=8000), 200)
                for _, _, k in apps]
        assert all(r["status"] == "succeeded" for r in runs)
        f.stop()
        paths = [f.home / "service/apps" / a["id"] / "sessions.json" for a, _, _ in apps]
        for path in paths:
            bindings = json.loads(path.read_bytes())
            entry, = bindings["items"]
            bindings["items"] += [dict(entry, session_id=f"5e7a1ce0{i:024x}") for i in range(256)]
            path.write_text(json.dumps(bindings, separators=(",", ":")), encoding="utf8")
            assert 16384 < path.stat().st_size < 65536
        f.start()

        def read(index=0, expected=200):
            run = runs[index]
            result = task(port, apps[index][2], run["run_id"], expected)
            if expected == 200:
                assert result["session_id"] == run["session_id"] and result["status"] == "succeeded"
            return result

        def log():
            return (f.base / "host.log").read_bytes()

        read()
        read()
        assert b"BIND-OVER" not in log()
        if small:
            assert b"BIND-REJECT" in log() and b"BIND-HIT" not in log()
            print("Allocation limit fallback PASS")
            return
        assert b"BIND-HIT" in log() and b"BIND-REJECT" not in log()
        with ThreadPoolExecutor(6) as pool:
            list(pool.map(read, [0, 1] * 10))
        read()
        path = paths[0]
        original = path.read_bytes()
        stat = path.stat()

        def replace(data):
            temp = path.with_suffix(".new")
            temp.write_bytes(data)
            os.utime(temp, ns=(stat.st_atime_ns, stat.st_mtime_ns))
            temp.replace(path)

        other = original.replace(b'"epoch":0', b'"epoch":1', 1)
        assert other != original and len(other) == len(original)
        replace(other)
        read(expected=404)
        replace(original)
        read()
        replace(b"!" + original[1:])
        read(expected=503)
        replace(original)
        read()
        path.unlink()
        read(expected=404)
        replace(original)
        read()
        app, kid, _ = apps[0]
        revision = change(f, "bindings", app_id=app["id"])["consent_revision"]
        params = dict(app_id=app["id"], session_id=runs[0]["session_id"])
        hold = change(f, "takeover", **params, consent_revision=revision)
        assert read(expected=409)["error"]["code"] == "session_taken_over"
        change(f, "handback", **params, consent_revision=hold["consent_revision"], confirm=True)
        read()
        read()
        change(f, "revoke_key", key_id=kid)
        read(expected=401)
        read(1)
        f.stop()
        hits = log().count(b"BIND-HIT")
        f.start()
        read(1)
        assert log().count(b"BIND-HIT") == hits and len(f.model.calls) == 2
        print("Concurrent cache isolation, atomic replacement, corruption, deletion, grants and restart PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    host = parser.parse_args().host
    check(host, False)
    check(host, True)

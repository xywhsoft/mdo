"""Count native event-reader I/O for a cancelled draft with a legacy receipt."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

from test_api_runtime import ROOT, free_port

SESSION = "0" * 32
ITEM = "a" * 32

PROBE = r'''
static unsigned long long ProbeBytes;
#define ServiceInit ProductInit
#include "generated/mdo_unity.c"
#undef ServiceInit
#define SESSION "00000000000000000000000000000000"
#define ITEM "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define REQUIRE(expr) do { if (!(expr)) { printf("failed line %d\n",__LINE__); return false; } } while(0)

static bool Probe(void)
{
    REQUIRE(MdoHomeInit() && MdoApiQueueInit());
    MdoQueueItem Item = {0};
    strcpy(Item.Id, ITEM);
    Item.State = MDO_QUEUE_CANCELLED;
    bool Consumed = false;
    xrtMutexLock(g_MdoQueueLock);
    for (int i = 0; i < 2; ++i) {
        ProbeBytes = 0;
        uint64 Start = MdoMonotonicUs();
        bool Ok = MdoQueueResolveItem("default",SESSION,&Item,&Consumed);
        printf("scan%d=%llu us=%llu\n",i,ProbeBytes,(unsigned long long)(MdoMonotonicUs()-Start));
        REQUIRE(Ok && !Consumed && Item.State == MDO_QUEUE_CANCELLED);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoApiQueueUnit();
    MdoHomeUnit();
    return true;
}

void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    printf("probe_done=%d\n",Probe() ? 1 : 0);
    fflush(stdout);
}
'''


def run(host, mib):
    with tempfile.TemporaryDirectory(prefix="queue-cursor-", dir=ROOT / ".build") as raw:
        base = Path(raw)
        site = base / "site"
        shutil.copytree(ROOT / "app", site, ignore=shutil.ignore_patterns(".qa-*"))
        # Count cache fills in the disposable host only. A byte bound is stable
        # even when the OS page cache makes repeated scans look fast.
        reader = site / "src/sessions/event_reader.inc.c"
        source = reader.read_text(encoding="utf-8")
        mark = "if (!xrtSeek(Reader->File,"
        assert source.count(mark) == 1
        reader.write_text(source.replace(mark, "ProbeBytes += Reader->CacheSize;\n            " + mark), encoding="utf-8")
        (site / "probe.c").write_text(PROBE, encoding="utf-8")
        config = site / "xs.json"
        config.write_text(json.dumps({"services": [{"enabled": True, "class": "http", "name": "queue-cursor",
            "ip": "127.0.0.1", "port": free_port(), "host_default": {"enabled": True, "name": "mdo",
            "path": "web", "devlang": "c", "devfile": "probe.c"}}]}), encoding="utf-8")
        home = base / "home"
        folder = home / "sessions/default" / SESSION
        for sub, fields in [("queue-cancellations", {"after_event_id": 1}), ("queue-receipts", {"run_id": "run-old"})]:
            (folder / sub).mkdir(parents=True)
            (folder / sub / (ITEM + ".json")).write_text(
                json.dumps(dict(schema_version=1, id=ITEM, **fields)), encoding="utf-8")
        # Short JSONL records cross cache boundaries and do not contain the ID.
        block = (b'{"text":"' + b'x' * 1012 + b'"}' + b'\n') * 1024
        assert len(block) == 1024 * 1024
        with (folder / "ui-events.jsonl").open("wb") as events:
            for _ in range(mib):
                events.write(block)
        log = base / "runtime.log"
        with log.open("wb") as out:
            process = subprocess.Popen([str(host.resolve()), str(config)], cwd=site, stdout=out,
                stderr=subprocess.STDOUT, env={**os.environ, "MDO_HOME": str(home), "USE_WEBVIEW": "0"},
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            try:
                deadline = time.monotonic() + 45
                while process.poll() is None and time.monotonic() < deadline:
                    if "probe_done=" in log.read_text(errors="replace"):
                        break
                    time.sleep(.1)
            finally:
                if process.poll() is None:
                    process.terminate()
                process.wait(timeout=10)
        text = log.read_text(errors="replace")
        assert "probe_done=1" in text, text[-2400:]
        scans = [int(n) for n in re.findall(r"scan\d+=(\d+)", text)]
        print([line for line in text.splitlines() if "scan" in line])
        assert len(scans) == 2 and scans[0] == mib * len(block), scans


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--mib", type=int, default=8, choices=range(2, 257), metavar="2..256")
    args = parser.parse_args()
    run(args.host, args.mib)

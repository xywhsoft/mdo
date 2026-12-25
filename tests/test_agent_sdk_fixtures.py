"""Compile the app's native probes and run isolated SDK fixtures without a live account."""
import argparse
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from test_account_online import HOOK
from test_packed_home_lease import ROOT, free_port


def probe(host, name):
    with tempfile.TemporaryDirectory(prefix="agent-sdk-", dir=ROOT/".build") as raw:
        path = Path(raw)
        (path/"web").mkdir()
        (path/".build/computer-use").mkdir(parents=True)
        fixtures = ROOT/"tests/fixtures"
        if name == "app":
            for folder in ("src", "generated", "include"):
                shutil.copytree(ROOT/"app"/folder, path/folder)
            router = path/"src/api/router.c"
            marker = "static const MdoApiRoute g_MdoApiRoutes[]"
            text = router.read_text(encoding="utf8")
            assert text.count(marker) == 1
            router.write_text(text.replace(marker, HOOK+"\n"+(fixtures/"knowledge-probe.c").read_text(
                encoding="utf8")+"\n"+marker), encoding="utf8")
            code = """
#include <stdio.h>
#include <stdlib.h>
#define ServiceInit AppInit
#define ServiceUnit AppUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit
void ServiceInit(XS_HostInfo* Host) { puts("compiled=PASS"); fflush(stdout); exit(0); }
void ServiceUnit(XS_HostInfo* Host) {}
"""
        else:
            code = (fixtures/f"computer-use-{name}.c").read_text(encoding="utf8")
            code = code.replace("QA_UTF8_PEER", (fixtures/"mcp-utf8-peer.py").as_posix())
            code = code.replace("tests/fixtures/computer-use-image-peer.py",
                                (fixtures/"computer-use-image-peer.py").as_posix())
        (path/"probe.c").write_text(code, encoding="utf8")
        config = {"services": [{"enabled": True, "name": "probe", "class": "http", "ip": "127.0.0.1",
                                "port": free_port(), "host_default": {"enabled": True, "name": "test",
                                "path": "web", "devlang": "c", "devfile": "probe.c"}}]}
        (path/"xs.json").write_text(json.dumps(config), encoding="utf8")
        env = dict(os.environ, USE_WEBVIEW="0", MDO_HOME=str(path/"home"), USERPROFILE=str(path))
        try:
            result = subprocess.run([host, "xs.json"], cwd=path, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=15)
        except subprocess.TimeoutExpired as error:
            raise AssertionError((name, error.stdout[-900:] if error.stdout else "no output")) from error
        output = result.stdout.decode("utf8", errors="replace")
        assert result.returncode == 0, (name, result.returncode, output[-900:])
        if name == "responses":
            rows = dict(line.split("=", 1) for line in output.splitlines()
                        if line.startswith(("wire_", "schema_wire=")))
            for key in ("plain", "text", "mixed", "image", "texts"):
                row = json.loads(rows["wire_"+key])["input"][-1]
                assert row["call_id"] == "call-capture" and row["type"] == "function_call_output"
                parts = json.dumps(row["output"])
                assert ("window-tree" in parts) == (key in ("text", "mixed", "texts"))
                assert ("data:image/png" in parts) == (key in ("image", "mixed"))
                assert ("second-part" in parts) == (key == "texts")
            opened, incomplete, closed = json.loads(rows["schema_wire"])["tools"]
            assert incomplete["strict"] is False and "required" not in incomplete["parameters"]
            assert opened["strict"] is False and closed["strict"] is True, (opened, closed)
            assert opened["parameters"]["properties"]["args"]["additionalProperties"] is True
        else:
            assert "=PASS" in output, output[-500:]
        print("PASS", name, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    host = parser.parse_args().host.resolve()
    for name in ("app", "catalog", "discovery", "result-cap", "image-cap", "responses"):
        probe(host, name)

"""Import canonical xwork MCP changes into the pinned (pre-directory-move) xs SDK."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_mdo


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT.parent / "xrt")
    parser.add_argument("--xs", type=Path, default=ROOT.parent / "xserver")
    args = parser.parse_args()
    lock_file = ROOT / "deps.lock"
    lock = json.loads(lock_file.read_text(encoding="utf-8"))
    sdk = build_mdo.find_xserver(None, lock)
    overlay = lock["sdk_overlay"]
    patch = ROOT / overlay["path"]
    content = patch.read_text(encoding="utf-8")
    target = "lib/xwork/src/xwork_mcp.c"
    old = subprocess.check_output(["git", "show", overlay["base_commit"] + ":" + target],
                                  cwd=args.xs).decode().replace("\r\n", "\n")
    new = (args.source / "extlibs/xwork/src/work/xwork_mcp.c").read_text(encoding="utf-8")
    new = new.replace('../internal/xwork_internal.h', 'xwork_internal.h')
    delta = ''.join(difflib.unified_diff(old.splitlines(True), new.splitlines(True),
                                         fromfile="a/" + target, tofile="b/" + target))
    pattern = r"(?ms)^--- a/" + re.escape(target) + r"\n.*?(?=^--- (?:a/|/dev/null)|\Z)"
    content = re.sub(pattern, "", content) + delta
    header = "lib/xwork/xwork.h"
    enum = r"(?s)typedef enum xwork_mcp_transport \{.*?\} xwork_mcp_transport;"
    api = (args.source / "extlibs/xwork/include/xwork/api.h").read_text(encoding="utf-8")
    hdr = re.sub(enum, re.search(enum, api)[0], (sdk / header).read_text(encoding="utf-8"))
    original = subprocess.check_output(["git", "show", overlay["base_commit"] + ":" + header],
                                       cwd=args.xs).decode().replace("\r\n", "\n")
    hd = ''.join(difflib.unified_diff(original.splitlines(True), hdr.splitlines(True),
                                      fromfile="a/" + header, tofile="b/" + header))
    content = re.sub(r"(?ms)^--- a/lib/xwork/xwork\.h\n.*?(?=^--- (?:a/|/dev/null)|\Z)",
                     lambda _: hd, content)
    with tempfile.TemporaryDirectory() as work:
        lib = Path(work) / "lib/xwork"
        shutil.copytree(sdk / "lib/xwork", lib)
        (Path(work) / header).write_text(hdr, encoding="utf-8", newline="\n")
        (Path(work) / target).write_text(new, encoding="utf-8", newline="\n")
        lock["libraries"]["xwork"]["production_tree_sha256"] = build_mdo.production_tree_sha256(lib)
    patch.write_text(content, encoding="utf-8", newline="\n")
    overlay["sha256"] = hashlib.sha256(patch.read_bytes()).hexdigest()
    lock_file.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()

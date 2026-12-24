"""Rebase the compact XS host on a coordinated XS/XRT agent-library update.

The existing compact commit supplies Android, embedded TCC, XRTPACK and UI
bridges. Only updates to the reviewed modular snapshot are automatic. Other
XS or core changes require an explicit port of the compact host.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_mdo as build

LIBS = ("xllm", "xllm-session", "xwork")
IMPORTS = tuple(f"src/script/import_{name.replace('-', '_')}.inc" for name in LIBS)


def git(repo: Path, *args: str) -> str:
    return subprocess.check_output(["git", *args], cwd=repo, encoding="utf-8").strip()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xs", type=Path, default=ROOT.parent / "xserver")
    parser.add_argument("--xrt", type=Path, default=ROOT.parent / "xrt")
    parser.add_argument("--bundle-base", help="XS ancestor available on build machines (default: previous XS mainline)")
    args = parser.parse_args()
    xs, xrt = args.xs.resolve(), args.xrt.resolve()
    lock = build.load_object(build.LOCK_PATH)
    server, core = lock["xserver"], lock["xrt"]
    previous = server["source_bundle"]
    bundle = ROOT / previous["path"]
    if hashlib.sha256(bundle.read_bytes()).hexdigest() != previous["sha256"]:
        raise ValueError("previous compact bundle hash mismatch")
    xs_head, xrt_head = git(xs, "rev-parse", "HEAD"), git(xrt, "rev-parse", "HEAD")
    base = git(xs, "rev-parse", "--verify", (args.bundle_base or server["upstream_commit"]) + "^{commit}")
    git(xs, "merge-base", "--is-ancestor", base, xs_head)
    if git(xs, "status", "--porcelain", "--", "lib", "src", "tools"):
        raise ValueError("commit XS changes before refreshing the SDK")
    subprocess.run([sys.executable, "tools/sync_xrt.py", "--check"], cwd=xs, check=True)
    manifest = build.load_object(xs / "lib/xrt_sources.lock.json")
    if manifest["upstream_commit"] != xrt_head or manifest["upstream_working_tree"]:
        raise ValueError("XS must contain the selected committed XRT snapshot")
    for relative, key in (("xrt.h", "single_header_sha256"), ("xrt_decl.h", "declarations_sha256")):
        if build.source_file_sha256(xs / "lib" / relative) != core[key]:
            raise ValueError("XRT core changed. Review the native platform overlay first.")
    copied = ["lib/xrt_sources.lock.json", "lib/xrt_version.txt", "src/script/import_xrt.inc", *IMPORTS]
    for path in git(xs, "diff", "--name-only", server["upstream_commit"], xs_head).splitlines():
        if path in copied or path in (".gitattributes", "tools/sync_xrt.py", "tools/test_sync_xrt.py", "tools/test_xrt_sync.py"):
            continue
        if path.startswith(tuple("lib/" + name + "/" for name in (*LIBS, "xcp936"))):
            continue
        if path.startswith("lib/") and path.endswith("/UPSTREAM.txt"):
            copied.append(path)
            continue
        raise ValueError(f"review XS change before updating compact host: {path}")

    with tempfile.TemporaryDirectory(prefix="mdo-xs-") as temp:
        stage = Path(temp) / "sdk"
        git(xs, "clone", "-q", "--shared", "--no-checkout", str(xs), str(stage))
        git(stage, "config", "core.autocrlf", "false")
        git(stage, "fetch", "-q", "--no-tags", str(bundle), previous["ref"])
        if git(stage, "rev-parse", "FETCH_HEAD") != server["commit"]:
            raise ValueError("wrong compact template commit")
        git(stage, "checkout", "-q", "--detach", "FETCH_HEAD")
        git(stage, "restore", "--source", xs_head, "--", *copied)
        export = [sys.executable, str(xrt / "tools/export_agent_libraries.py"),
                  "--revision", xrt_head, "--xserver", str(stage)]
        subprocess.run(export, check=True)
        subprocess.run([*export, "--check"], check=True)

        for name in LIBS:
            record = lock["libraries"][name]
            root = stage / "lib" / name
            record["source_commit"] = xrt_head
            record["production_tree_sha256"] = build.production_tree_sha256(root)
        header = (stage / "lib/xwork/xwork.h").read_text(encoding="utf-8")
        lock["libraries"]["xwork"].update(
            version=build.macro(header, "XWORK_VERSION_TEXT"),
            abi_version=int(build.macro(header, "XWORK_ABI_VERSION").rstrip("uU")))
        core["commit"] = xrt_head
        server["native_extensions"]["xrudp"].update(
            source_commit=xrt_head, snapshot_manifest_sha256=build.source_file_sha256(
                stage / "lib/xrt_sources.lock.json"))
        git(stage, "add", "-A", "--", "lib", "src/script/import_xrt.inc", *IMPORTS)
        tree = git(stage, "write-tree")
        if tree == git(stage, "rev-parse", "HEAD^{tree}") and git(stage, "rev-parse", "HEAD~1") == xs_head:
            current = build.load_object(build.LOCK_PATH)
            if current != lock:
                raise ValueError("existing compact snapshot does not match deps.lock")
            result = build.prepare_sdk_overlay(stage, current)
            build.verify_dependencies(result, current)
            subprocess.run([*export[:-1], str(result), "--check"], check=True)
            print(f"Verified existing compact XS {server['commit']} from {xs_head}, XRT {xrt_head}")
            return
        commit = git(stage, "commit-tree", tree, "-p", xs_head, "-m",
                     f"Compact XS host at {xs_head[:12]} with XRT agent exports {xrt_head[:12]}")
        tag = f"refs/tags/mdo-xs-compact-{commit[:12]}"
        git(stage, "update-ref", tag, commit)
        output = bundle.with_name(f"xs-compact-{commit[:12]}.bundle")
        # Include this XS refresh as well as the host adaptation. A clone
        # with the previous upstream revision can reconstruct the full SDK.
        git(stage, "bundle", "create", str(output), tag, "^" + base)
        server.update(commit=commit, upstream_commit=xs_head, source_bundle={
            "path": output.relative_to(ROOT).as_posix(), "ref": tag,
            "sha256": hashlib.sha256(output.read_bytes()).hexdigest()})
        lock["sdk_overlay"]["base_commit"] = commit
        patch = ROOT / lock["sdk_overlay"]["path"]
        body = patch.read_bytes()
        if body.startswith(b"# Compact XS base "):
            body = body.partition(b"\n")[2]
        # Keep the SDK cache key specific to both components, even when the
        # platform patch has not changed between two XRT updates.
        data = f"# Compact XS base {commit}\n".encode() + body
        lock["sdk_overlay"]["sha256"] = hashlib.sha256(data).hexdigest()
        git(stage, "checkout", "-q", "--detach", commit)
        # Validate the proposed patch separately before changing the active lock.
        with tempfile.TemporaryDirectory(prefix="xs-refresh-", dir=ROOT) as pending:
            candidate = Path(pending) / patch.name
            candidate.write_bytes(data)
            result = build.prepare_sdk_overlay(stage, lock, patch_override=candidate)
            build.verify_dependencies(result, lock)
            subprocess.run([*export[:-1], str(result), "--check"], check=True)
            proposed = Path(pending) / "deps.lock"
            proposed.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")
            original = patch.read_bytes()
            candidate.replace(patch)
            try:
                proposed.replace(build.LOCK_PATH)
            except OSError:
                patch.write_bytes(original)
                raise
        print(f"Verified compact XS {commit} from {xs_head}, XRT {xrt_head}")


if __name__ == "__main__":
    main()

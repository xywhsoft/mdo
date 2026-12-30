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


def update_compact_registry(stage: Path, xs: Path, upstream: str) -> None:
    """Keep compact compile flags and the reviewed native source layout."""
    registry = stage / "tools/extensions.json"
    entries = build.load_object(registry)
    external = build.load_object(xs / "tools/extensions.json")
    previous = json.loads(git(xs, "show", upstream + ":tools/extensions.json"))
    for name in sorted(set(external) | set(previous)):
        if name not in LIBS and previous.get(name) != external.get(name):
            raise ValueError(f"review non-agent XS registry entry before refresh: {name}")
    # This retired standalone header is absent from both v4 include graphs.
    obsolete = entries["xllm"]["headers"].pop("xllm-executor.h", None)
    if obsolete is not None:
        if obsolete != "lib/xllm/xllm-executor.h" or "xllm/executor.h" in external["xllm"]["headers"]:
            raise ValueError("inconsistent executor header layout")
        (stage / obsolete).unlink()
        registry.write_text(json.dumps(entries, indent=1, ensure_ascii=False) + "\n",
                            encoding="utf-8", newline="\n")
    for name in LIBS:
        for header in entries[name]["headers"].values():
            if not (stage / header).is_file():
                raise ValueError(f"missing compact SDK header: {header}")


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
    # Restore both reviewed headers together. The hashes above guard the raw
    # snapshot, verify_dependencies also checks the patched platform header.
    copied = ["lib/xrt_sources.lock.json", "lib/xrt_version.txt", "lib/xrt.h", "lib/xrt_decl.h",
              "src/script/import_xrt.inc", *IMPORTS]
    # The public suffix context ownership change was reviewed alongside the
    # new XRT snapshot. Only replace unmodified copies of those exact files.
    policy = {"lib/xhttp-policy/include/xrt/cookie_jar.h", "lib/xhttp-policy/src/http/cookie_jar.c",
              "lib/xhttp-policy/src/internal/xrt_cookie_jar.h", "src/script/import_xhttp_policy.inc"}
    for path in git(xs, "diff", "--name-only", server["upstream_commit"], xs_head).splitlines():
        if path in policy:
            copied.append(path)
            continue
        if path in copied or path in ("tools/extensions.json", ".gitattributes", "tools/sync_xrt.py", "tools/test_sync_xrt.py", "tools/test_xrt_sync.py"):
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
        for path in policy.intersection(copied):
            if git(stage, "rev-parse", "HEAD:" + path) != git(xs, "rev-parse", server["upstream_commit"] + ":" + path):
                raise ValueError(f"review compact changes to {path} first")
        git(stage, "restore", "--source", xs_head, "--", *copied)
        export = [sys.executable, str(xrt / "tools/export_agent_libraries.py"),
                  "--revision", xrt_head, "--xserver", str(stage)]
        subprocess.run(export, check=True)
        update_compact_registry(stage, xs, server["upstream_commit"])
        subprocess.run([*export, "--check"], check=True)

        for name in LIBS:
            record = lock["libraries"][name]
            root = stage / "lib" / name
            record["source_commit"] = xrt_head
            record["production_tree_sha256"] = build.production_tree_sha256(root)
            header = (root / f"{name}.h").read_text(encoding="utf-8")
            prefix = name.upper().replace("-", "_")
            record["version"] = ".".join(build.macro(header, f"{prefix}_VERSION_{part}").rstrip("uU")
                                         for part in ("MAJOR", "MINOR", "PATCH"))
            if name in ("xllm-session", "xwork"):
                record["abi_version"] = int(build.macro(header, f"{prefix}_ABI_VERSION").rstrip("uU"))
                kind = "EVENT" if name == "xwork" else "PERSISTENCE"
                record[f"{kind.lower()}_schema_version"] = int(
                    build.macro(header, f"{prefix}_{kind}_SCHEMA_VERSION").rstrip("uU"))
        core["commit"] = xrt_head
        server["native_extensions"]["xrudp"].update(
            source_commit=xrt_head, snapshot_manifest_sha256=build.source_file_sha256(
                stage / "lib/xrt_sources.lock.json"))
        git(stage, "add", "-A", "--", "lib", "tools/extensions.json", *copied)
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

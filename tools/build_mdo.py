#!/usr/bin/env python3
"""Verify locked dependencies, generate the unity source, and build mdo."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path
try:
    from version_code import release_code
except ModuleNotFoundError:  # Imported as a module by the build contract suite.
    from tools.version_code import release_code


ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "app"
LOCK_PATH = ROOT / "deps.lock"
MUSL_THREAD_STACK_BYTES = 8 * 1024 * 1024
SOURCES_PATH = APP / "sources.json"
GENERATED = APP / "generated"
UNITY_PATH = GENERATED / "mdo_unity.c"
GENERATED_LOCK_PATH = GENERATED / "deps.lock"
MODULE_HEADER_PATH = ROOT / "include" / "mdo" / "module.h"
GENERATED_MODULE_HEADER_PATH = GENERATED / "module-sdk" / "mdo" / "module.h"
BUILTIN_CONNECTION_PATH = ROOT / ".build" / "ornith-connection.json"
BUILTIN_KEY_PATH = APP / "default-home" / "config" / "secrets" / "builtin-model.key"
ICON_PATH = ROOT / "assets" / "branding" / "mdo.ico"
HOST_PROFILE_PATH = ROOT / "tools" / "host-profile.json"
HEX40 = re.compile(r"[0-9a-f]{40}\Z")


class BuildError(RuntimeError):
    pass


def verify_package_resources(package: Path, *, windows: bool) -> None:
    """Desktop test deliveries need the same updater resources as releases."""
    if windows:
        installer = package / "update/install.ps1"
        if not installer.is_file() or installer.stat().st_size == 0:
            raise BuildError("Windows update installer resource is missing or empty: update/install.ps1; build the complete app directory")


def load_object(path: Path) -> dict:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise BuildError(f"cannot read {path.relative_to(ROOT)}: {error}") from error
    if not isinstance(value, dict):
        raise BuildError(f"{path.relative_to(ROOT)} must contain a JSON object")
    return value


def locked_commit(record: dict, label: str) -> str:
    value = record.get("commit")
    if not isinstance(value, str) or HEX40.fullmatch(value) is None:
        raise BuildError(f"deps.lock {label}.commit must be 40 lowercase hexadecimal characters")
    return value


def git_head(root: Path) -> str | None:
    try:
        return subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=root, text=True,
            stderr=subprocess.DEVNULL,
        ).strip().lower()
    except (OSError, subprocess.CalledProcessError):
        # Windows-created Git worktrees also build inside WSL. Resolve only
        # their .git pointer; never change the worktree or global Git config.
        pointer = root / ".git"
        if os.name != "nt" and pointer.is_file():
            value = pointer.read_text(encoding="utf-8").strip().removeprefix("gitdir: ")
            if re.match(r"^[A-Za-z]:/", value):
                mapped = "/mnt/" + value[0].lower() + value[2:]
                try:
                    return subprocess.check_output(["git", "--git-dir", mapped, "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip().lower()
                except (OSError, subprocess.CalledProcessError):
                    pass
        return None


def restore_bundled_xserver(candidates: list[Path], lock: dict) -> Path | None:
    """Restore a locked compatibility commit without changing any user checkout.

    The small Git bundle carries the compatible xs platform/repair commits; the
    normal xs repository supplies their historical base. A fixed snapshot ref
    lets fresh machines rebuild without retaining a live development branch.
    """
    bundle = lock["xserver"].get("source_bundle")
    if bundle is None:
        return None
    if not isinstance(bundle, dict):
        raise BuildError("xserver.source_bundle must be an object")
    relative, digest, ref = bundle.get("path"), bundle.get("sha256"), bundle.get("ref")
    if (not isinstance(relative, str) or not isinstance(digest, str)
            or not re.fullmatch(r"[0-9a-f]{64}", digest)
            or not isinstance(ref, str) or not ref.startswith(("refs/heads/", "refs/tags/"))):
        raise BuildError("xserver source bundle path/hash is invalid")
    path = (ROOT / relative).resolve()
    # Binary Git bundles must be hashed byte-for-byte, not normalized.
    if (not path.is_relative_to(ROOT.resolve()) or not path.is_file()
            or hashlib.sha256(path.read_bytes()).hexdigest() != digest):
        raise BuildError("xserver source bundle is missing or has the wrong SHA-256")
    expected = locked_commit(lock["xserver"], "xserver")
    destination = ROOT / ".build" / "locked-xs" / expected
    if destination.exists():
        if git_head(destination) == expected:
            return destination
        raise BuildError(f"existing locked xserver checkout has a different revision: {destination}")
    for candidate in candidates:
        root = candidate.expanduser().resolve()
        if not root.is_dir() or git_head(root) is None:
            continue
        exists = subprocess.run(["git", "cat-file", "-e", expected + "^{commit}"],
            cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
        if not exists:
            if subprocess.run(["git", "bundle", "verify", str(path)], cwd=root,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
                continue  # This clone does not have the bundle's base yet.
            subprocess.run(["git", "fetch", str(path), ref], cwd=root, check=True,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            exists = subprocess.run(["git", "cat-file", "-e", expected + "^{commit}"],
                cwd=root, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
        if exists:
            destination.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run(["git", "worktree", "add", "--detach", str(destination), expected],
                cwd=root, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            return destination
    return None


def find_xserver(explicit: Path | None, lock: dict) -> Path:
    expected = locked_commit(lock["xserver"], "xserver")
    if explicit is None and not os.environ.get("MDO_XSERVER_ROOT", "").strip() and isinstance(lock.get("sdk_overlay"), dict):
        record = lock["sdk_overlay"]
        cache = os.environ.get("MDO_SDK_OVERLAY_CACHE")
        cache_root = Path(cache).expanduser().resolve() if cache else ROOT / ".build/sdk-overlays"
        cached = cache_root / record["sha256"]
        marker = cached / ".mdo-sdk-overlay.json"
        if marker.is_file() and load_object(marker) == record:
            # An already verified export needs no extra checkout or branch.
            sdk = prepare_sdk_overlay(cached, lock)
            verify_dependencies(sdk, lock)
            return sdk
    if explicit is not None:
        candidates = [explicit]
    else:
        candidates = []
        configured = os.environ.get("MDO_XSERVER_ROOT", "").strip()
        if configured:
            candidates.append(Path(configured))
        candidates.extend((ROOT.parent / "xserver", ROOT.parent / "xserver-mdo-refactor",
                           ROOT / ".build" / "implementation-xs", ROOT / ".build/linux-xs"))
    checked: list[str] = []
    seen: set[Path] = set()
    for candidate in candidates:
        root = candidate.expanduser().resolve()
        if root in seen:
            continue
        seen.add(root)
        marker = root / ".mdo-sdk-overlay.json"
        if marker.is_file() and load_object(marker) == lock.get("sdk_overlay"):
            return prepare_sdk_overlay(root, lock)
        head = git_head(root) if root.is_dir() else None
        checked.append(f"{root} @ {head or 'unavailable'}")
        if head == expected:
            return prepare_sdk_overlay(root, lock)
        if explicit is not None:
            break
    if explicit is None:
        recovered = restore_bundled_xserver(candidates, lock)
        if recovered is not None:
            return prepare_sdk_overlay(recovered, lock)
    detail = "; ".join(checked) if checked else "no candidates"
    raise BuildError(f"locked xserver {expected} was not found ({detail})")


def prepare_sdk_overlay(source: Path, lock: dict, *, patch_override: Path | None = None) -> Path:
    """Materialize verified compatibility fixes without editing a user checkout."""
    record = lock.get("sdk_overlay")
    if record is None:
        return source
    if record.get("base_commit") != lock["xserver"]["commit"]:
        raise BuildError("SDK compatibility patch targets a different xs revision")
    patch = (patch_override or ROOT / record["path"]).resolve()
    if (not patch.is_relative_to(ROOT) or not patch.is_file()
            or hashlib.sha256(patch.read_bytes()).hexdigest() != record["sha256"]):
        raise BuildError("SDK compatibility patch hash mismatch")
    marker = source / ".mdo-sdk-overlay.json"
    if marker.is_file() and load_object(marker) == record:
        # Explicit SDK exports already contain the locked compatibility patch.
        # They need no Git metadata or dependency on a caller's cache setting.
        verify_native_browser_sources(source, lock)
        return source
    cache = os.environ.get("MDO_SDK_OVERLAY_CACHE")
    cache_root = Path(cache).expanduser().resolve() if cache else ROOT / ".build/sdk-overlays"
    destination = cache_root / record["sha256"]
    if destination.exists():
        if load_object(destination / ".mdo-sdk-overlay.json") != record:
            raise BuildError("SDK compatibility overlay metadata mismatch")
        verify_native_browser_sources(destination, lock)
        return destination
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="prepare-", dir=destination.parent) as raw:
        stage = Path(raw)
        archive = stage / "sdk.tar"
        subprocess.run(["git", "archive", "--format=tar", "-o", str(archive),
                        locked_commit(lock["xserver"], "xserver")], cwd=source, check=True)
        extracted = stage / "sdk"
        extracted.mkdir()
        with tarfile.open(archive) as contents:
            contents.extractall(extracted, filter="data")
        if record.get("xrt_single_header_sha256") and source_file_sha256(extracted / "lib/xrt.h") != lock["xrt"]["single_header_sha256"]:
            raise BuildError("SDK patch base xrt header differs from the locked upstream header")
        # Host fixes must not be a second implementation of the agent libraries.
        # Check the unpatched archive too, so bumping a patched tree hash cannot
        # hide source drift. The final SDK is verified again after git apply.
        for name, library in lock.get("libraries", {}).items():
            root = extracted / "lib" / name
            if not root.is_dir() or production_tree_sha256(root) != library["production_tree_sha256"]:
                raise BuildError(f"{name} must be updated through XRT and XS, not the host overlay")
        # This archive lives below the application's Git checkout. Discovery
        # of that parent repository makes git apply silently skip SDK paths.
        patch_env = os.environ.copy()
        patch_env["GIT_CEILING_DIRECTORIES"] = str(stage)
        subprocess.run(["git", "apply", "--whitespace=nowarn",
                        str(patch)], cwd=extracted, env=patch_env, check=True)
        verify_native_browser_sources(extracted, lock)
        verify_dependencies(extracted, lock)
        (extracted / ".mdo-sdk-overlay.json").write_text(
            json.dumps(record, indent=2) + "\n", encoding="utf-8")
        extracted.rename(destination)
    return destination


def verify_native_browser_sources(source: Path, lock: dict) -> None:
    """Keep reviewed native sources and the locked dependency patch in sync."""
    for relative, row in lock.get("sdk_overlay", {}).get("native_sources", {}).items():
        native = (source / relative).resolve()
        canonical = (ROOT / row["path"]).resolve()
        if not native.is_relative_to(source.resolve()) or not canonical.is_relative_to(ROOT.resolve()):
            raise BuildError("Native browser source escaped its repository")
        if (not native.is_file() or not canonical.is_file() or
                source_file_sha256(native) != row["sha256"] or
                source_file_sha256(canonical) != row["sha256"]):
            raise BuildError("Native browser source/SDK patch mismatch: " + relative)


def normalized_source_bytes(path: Path) -> bytes:
    """Return source bytes in the line-ending form used by deps.lock."""
    return path.read_bytes().replace(b"\r\n", b"\n")


def source_file_sha256(path: Path) -> str:
    return hashlib.sha256(normalized_source_bytes(path)).hexdigest()


def production_files(root: Path) -> list[Path]:
    files = [
        path for path in root.iterdir()
        if path.is_file() and path.suffix in (".c", ".h")
        and not path.name.endswith("-xrt.c")
    ]
    source = root / "src"
    if source.is_dir():
        files.extend(path for path in source.rglob("*") if path.is_file())
    return sorted(files, key=lambda path: path.relative_to(root).as_posix())


def production_tree_sha256(root: Path) -> str:
    digest = hashlib.sha256()
    for path in production_files(root):
        digest.update(path.relative_to(root).as_posix().encode("utf-8"))
        digest.update(b"\0")
        digest.update(normalized_source_bytes(path))
        digest.update(b"\0")
    return digest.hexdigest()


def image_extension_sha256(root: Path) -> str:
    """Pin wrapper/config and every decoder/license byte, using LF normalization."""
    files = production_files(root) + [root / "UPSTREAM.json"]
    files.extend(path for path in (root / "vendor").rglob("*") if path.is_file())
    digest = hashlib.sha256()
    for path in sorted(files, key=lambda path: path.relative_to(root).as_posix()):
        digest.update(path.relative_to(root).as_posix().encode("utf-8"))
        digest.update(b"\0"); digest.update(normalized_source_bytes(path)); digest.update(b"\0")
    return digest.hexdigest()


def macro(header: str, name: str) -> str:
    match = re.search(rf"^\s*#define\s+{re.escape(name)}\s+([^\s/]+)", header, re.MULTILINE)
    if match is None:
        raise BuildError(f"required macro {name} is missing")
    return match.group(1).strip('"')


def verify_version(header_path: Path, names: tuple[str, str, str], expected: str) -> None:
    header = header_path.read_text(encoding="utf-8")
    actual = ".".join(macro(header, name).rstrip("uU") for name in names)
    if expected.endswith("-dev"):
        actual += "-dev"
    if actual != expected:
        raise BuildError(f"{header_path.name} version {actual} does not match {expected}")


def verify_xrudp_snapshot(xserver: Path, record: dict, xrt_commit: str) -> None:
    """Keep XRUDP's changed native structs and embedded SDK on one snapshot."""
    path = xserver / "lib/xrt_sources.lock.json"
    if not path.is_file() or source_file_sha256(path) != record.get("snapshot_manifest_sha256"):
        raise BuildError("XRUDP snapshot manifest hash differs from deps.lock")
    manifest = load_object(path)
    if (manifest.get("upstream_commit") != xrt_commit or
            record.get("source_commit") != xrt_commit):
        raise BuildError("XRUDP and XRT must use the same upstream snapshot")
    files = manifest["files"]
    expected = {name for name in files if name.startswith("lib/xrudp/")}
    actual = {item.relative_to(xserver).as_posix()
              for item in (xserver / "lib/xrudp").rglob("*") if item.is_file()}
    if not expected or actual != expected:
        raise BuildError("XRUDP snapshot file list mismatch")
    for name in sorted(expected | {"src/script/import_xrudp.inc"}):
        source = xserver / name
        if not source.is_file() or hashlib.sha256(source.read_bytes()).hexdigest() != files.get(name, {}).get("sha256"):
            raise BuildError("XRUDP source differs from the locked snapshot: " + name)


def verify_product_schemas(lock: dict) -> None:
    product = lock.get("mdo")
    if not isinstance(product, dict):
        raise BuildError("deps.lock must define mdo")
    version = (APP / "include/mdo/version.h").read_text(encoding="utf-8")
    module = MODULE_HEADER_PATH.read_text(encoding="utf-8")
    events = (APP / "src/sessions/events.c").read_text(encoding="utf-8")
    for source, name, key in (
        (version, "MDO_MODULE_ABI_VERSION", "module_abi_version"),
        (module, "MDO_MODULE_ABI_VERSION", "module_abi_version"),
        (version, "MDO_CONFIG_SCHEMA_VERSION", "config_schema_version"),
        (version, "MDO_SESSION_SCHEMA_VERSION", "session_schema_version"),
        (events, "MDO_SESSION_EVENT_SCHEMA", "session_event_schema_version"),
    ):
        expected = product.get(key)
        if type(expected) is not int or macro(source, name).rstrip("uU") != str(expected):
            raise BuildError(f"{name} does not match deps.lock mdo.{key}")


def verify_dependencies(xserver: Path, lock: dict) -> None:
    verify_product_schemas(lock)
    xrt = lock.get("xrt")
    libraries = lock.get("libraries")
    if not isinstance(xrt, dict) or not isinstance(libraries, dict):
        raise BuildError("deps.lock must define xrt and libraries objects")
    if "md4c" in lock["xserver"].get("required_extensions", []):
        record = lock["xserver"].get("native_extensions", {}).get("md4c", {})
        if production_tree_sha256(xserver / "lib/md4c") != record.get("tree_sha256"):
            raise BuildError("md4c source hash differs from deps.lock")
    image_record = lock["xserver"].get("native_extensions", {}).get("image", {})
    image_root = xserver / "lib/xs-image"
    if image_record.get("tree_sha256") != image_extension_sha256(image_root):
        raise BuildError("xs image extension/decoder source hash differs from deps.lock")
    if int(macro((image_root / "xs-image.h").read_text(encoding="utf-8"), "XS_IMAGE_ABI_VERSION").rstrip("uU")) != image_record.get("abi_version"):
        raise BuildError("xs image ABI differs from deps.lock")
    if "xoauth2" in lock["xserver"].get("required_extensions", []):
        record = lock["xserver"].get("native_extensions", {}).get("xoauth2", {})
        oauth_root = xserver / "lib/xoauth2"
        if production_tree_sha256(oauth_root) != record.get("tree_sha256"):
            raise BuildError("xoauth2 production source hash differs from deps.lock")
        verify_version(oauth_root / "xoauth2.h", ("XOAUTH2_VERSION_MAJOR", "XOAUTH2_VERSION_MINOR", "XOAUTH2_VERSION_PATCH"), "2.0.0")
    xrt_commit = locked_commit(xrt, "xrt")
    if "xrudp" in lock["xserver"].get("required_extensions", []):
        verify_xrudp_snapshot(xserver, lock["xserver"]["native_extensions"]["xrudp"], xrt_commit)
    header = xserver / "lib" / "xrt.h"
    expected_xrt = lock.get("sdk_overlay", {}).get("xrt_single_header_sha256", xrt.get("single_header_sha256"))
    if source_file_sha256(header) != expected_xrt:
        raise BuildError("xserver lib/xrt.h does not match the locked xrt single header")
    if xrt.get("declarations_sha256") and source_file_sha256(xserver / "lib/xrt_decl.h") != xrt["declarations_sha256"]:
        raise BuildError("xserver lib/xrt_decl.h does not match the locked xrt declarations")
    if macro(header.read_text(encoding="utf-8"), "XRT_VERSION_TEXT") != xrt.get("version"):
        raise BuildError("xserver lib/xrt.h version does not match deps.lock")

    expected_versions = {
        "xllm": ("xllm.h", ("XLLM_VERSION_MAJOR", "XLLM_VERSION_MINOR", "XLLM_VERSION_PATCH")),
        "xllm-session": ("xllm-session.h", ("XLLM_SESSION_VERSION_MAJOR", "XLLM_SESSION_VERSION_MINOR", "XLLM_SESSION_VERSION_PATCH")),
        "xwork": ("xwork.h", ("XWORK_VERSION_MAJOR", "XWORK_VERSION_MINOR", "XWORK_VERSION_PATCH")),
    }
    for name, (header_name, version_macros) in expected_versions.items():
        record = libraries.get(name)
        if not isinstance(record, dict):
            raise BuildError(f"deps.lock libraries.{name} is missing")
        source_commit = record.get("source_commit")
        if not isinstance(source_commit, str) or HEX40.fullmatch(source_commit) is None:
            raise BuildError(
                f"deps.lock libraries.{name}.source_commit must be "
                "40 lowercase hexadecimal characters"
            )
        if source_commit != xrt_commit:
            raise BuildError(f"{name} must use the same XRT revision as the host")
        root = xserver / "lib" / name
        upstream = (root / "UPSTREAM.txt").read_text(encoding="utf-8")
        if f"基线: xrt@{source_commit}" not in upstream:
            raise BuildError(
                f"{name}/UPSTREAM.txt does not pin {source_commit}"
            )
        actual_hash = production_tree_sha256(root)
        if actual_hash != record.get("production_tree_sha256"):
            raise BuildError(f"{name} production tree hash mismatch: {actual_hash}")
        verify_version(root / header_name, version_macros, record.get("version", ""))

    session_header = (xserver / "lib" / "xllm-session" / "xllm-session.h").read_text(encoding="utf-8")
    if int(macro(session_header, "XLLM_SESSION_ABI_VERSION").rstrip("uU")) != libraries["xllm-session"].get("abi_version"):
        raise BuildError("xllm-session ABI version does not match deps.lock")
    if int(macro(session_header, "XLLM_SESSION_PERSISTENCE_SCHEMA_VERSION").rstrip("uU")) != libraries["xllm-session"].get("persistence_schema_version"):
        raise BuildError("xllm-session persistence schema version does not match deps.lock")

    xwork_header = (xserver / "lib" / "xwork" / "xwork.h").read_text(encoding="utf-8")
    if int(macro(xwork_header, "XWORK_ABI_VERSION").rstrip("uU")) != libraries["xwork"].get("abi_version"):
        raise BuildError("xwork ABI version does not match deps.lock")
    if int(macro(xwork_header, "XWORK_EVENT_SCHEMA_VERSION").rstrip("uU")) != libraries["xwork"].get("event_schema_version"):
        raise BuildError("xwork event schema version does not match deps.lock")

    xs_version = (xserver / "src" / "core" / "xs_version.h").read_text(encoding="utf-8")
    if macro(xs_version, "XS_VERSION_STRING") != lock["xserver"].get("version"):
        raise BuildError("xserver version does not match deps.lock")
    pack = (xserver / "src" / "core" / "xs_pack.h").read_text(encoding="utf-8")
    pack_lock = lock.get("pack", {})
    if 'memcpy(arrHeader, "XRTPACK\\0", 8u);' not in pack:
        raise BuildError("xserver does not emit the locked XRTPACK format")
    version = pack_lock.get("version")
    if not isinstance(version, int) or f"XS_PackWriteU16(arrHeader + 8u, {version}u);" not in pack:
        raise BuildError("xserver pack version does not match deps.lock")


def validate_source_graph(sources: list[str]) -> None:
    """Reject orphan application C files and private headers before packing.

    TCC modules in default-home are discovered at runtime and have separate
    entry points. SDK headers outside app/ are validated by the dependency lock.
    """
    application = APP.resolve()
    pending = [(application / source).resolve() for source in sources]
    reached: set[Path] = set()
    quoted_include = re.compile(r'^\s*#\s*include\s*"([^"\r\n]+)"', re.MULTILINE)
    while pending:
        source = pending.pop()
        if source in reached:
            continue
        reached.add(source)
        for include in quoted_include.findall(source.read_text(encoding="utf-8")):
            dependency = (source.parent / include).resolve()
            if dependency.is_relative_to(application) and dependency.is_file():
                pending.append(dependency)
    owned = {path.resolve() for directory in (APP / "src", APP / "include")
             for path in directory.rglob("*") if path.suffix in (".c", ".h") and path.is_file()}
    orphans = sorted(path.relative_to(application).as_posix() for path in owned - reached)
    if orphans:
        raise BuildError("application files are not reachable from sources.json: " + ", ".join(orphans))


def source_list() -> list[str]:
    manifest = load_object(SOURCES_PATH)
    if manifest.get("schema_version") != 1:
        raise BuildError("app/sources.json has an unsupported schema_version")
    values = manifest.get("sources")
    if not isinstance(values, list) or not values:
        raise BuildError("app/sources.json sources must be a nonempty array")
    result: list[str] = []
    seen: set[str] = set()
    for value in values:
        if not isinstance(value, str):
            raise BuildError("every unity source must be a string")
        normalized = value.replace("\\", "/")
        parts = normalized.split("/")
        if normalized.startswith("/") or parts[0] != "src" or any(part in ("", ".", "..") for part in parts):
            raise BuildError(f"invalid application source path: {value}")
        if not normalized.endswith(".c"):
            raise BuildError(f"unity source must be a .c file: {value}")
        key = normalized.casefold()
        if key in seen:
            raise BuildError(f"duplicate application source: {value}")
        path = (APP / normalized).resolve()
        if not path.is_relative_to(APP.resolve()) or not path.is_file():
            raise BuildError(f"missing application source: {value}")
        seen.add(key)
        result.append(normalized)
    validate_source_graph(result)
    return result


def generated_unity(lock: dict, sources: list[str]) -> str:
    release=load_object(APP / "release.json")
    code=release_code(release)
    ids=[release[key] for key in ("windows_build_id","windows_server_build_id","android_lite_build_id","android_full_build_id",
        "linux_glibc_gui_build_id","linux_glibc_server_build_id","linux_musl_gui_build_id","linux_musl_server_build_id")]
    if any(type(i) is not int or not 10000000 <= i <= 99999999 for i in ids) or len(set(ids))!=len(ids):
        raise BuildError("release build IDs must be distinct eight-digit integers")
    lines = [
        f'#define MDO_VERSION_TEXT {json.dumps(release["version_name"])}',
        '#ifndef MDO_VERSION_CODE',
        f'#define MDO_VERSION_CODE 0x{code}u',
        '#endif',
        '#ifndef MDO_BUILD_ID',
        f'#define MDO_BUILD_ID {release["windows_build_id"]}u',
        '#endif',
        f'#define MDO_TOOLPACK_REVISION {release["toolpack_revision"]}u',
        "/* Generated by tools/build_mdo.py from app/sources.json. Do not edit. */",
        f'#define MDO_BUILD_XRT_COMMIT "{lock["xrt"]["commit"]}"',
        f'#define MDO_BUILD_XSERVER_COMMIT "{lock["xserver"]["commit"]}"',
        "",
    ]
    lines.extend(f'#include "../{source}"' for source in sources)
    lines.append("")
    return "\n".join(lines)


def write_if_changed(path: Path, content: bytes) -> None:
    if path.is_file() and path.read_bytes() == content:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(content)
    os.replace(temporary, path)


def prepare_builtin_credential(connection: Path | None = None) -> None:
    """Remove legacy bundled keys; online models now use the user's login.

    Keep the legacy argument accepted by shared desktop/Android build callers,
    but never read or embed its provider secret in a client artifact.
    """
    BUILTIN_KEY_PATH.unlink(missing_ok=True)


def prepare(lock: dict, connection: Path | None = None) -> None:
    prepare_builtin_credential(connection)
    write_if_changed(UNITY_PATH, generated_unity(lock, source_list()).encode("utf-8"))
    write_if_changed(GENERATED_LOCK_PATH, LOCK_PATH.read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH, MODULE_HEADER_PATH.read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("builtin_tool.h"),
                     (ROOT / "include/mdo/builtin_tool.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("agent.h"),
                     (ROOT / "include/mdo/agent.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("command.h"),
                     (ROOT / "include/mdo/command.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("lifecycle.h"),
                     (ROOT / "include/mdo/lifecycle.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("instance.h"),
                     (ROOT / "include/mdo/instance.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("work.h"),
                     (ROOT / "include/mdo/work.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("mailbox.h"),
                     (ROOT / "include/mdo/mailbox.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("lease.h"),
                     (ROOT / "include/mdo/lease.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("state.h"),
                     (ROOT / "include/mdo/state.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("execution.h"),
                     (ROOT / "include/mdo/execution.h").read_bytes())
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("sdk.h"),
                     (ROOT / "include/mdo/sdk.h").read_bytes())
    import application_sdk
    application_sdk.generate(ROOT)
    import extension_builtins
    extension_builtins.generate(ROOT)
    write_if_changed(GENERATED_MODULE_HEADER_PATH.with_name("workbench.h"),
                     (ROOT / "include/mdo/workbench.h").read_bytes())


def command_text(command: list[str]) -> str:
    return subprocess.list2cmdline(command) if os.name == "nt" else shlex.join(command)


def run(command: list[str], cwd: Path, dry_run: bool) -> None:
    print(command_text(command), flush=True)
    if not dry_run:
        subprocess.run(command, cwd=cwd, check=True)


def tracked_app_files() -> list[Path]:
    """Return the Git-indexed app inputs used by the package builder."""
    try:
        files = subprocess.check_output(["git", "ls-files", "-z", "--", "app"], cwd=ROOT)
    except (OSError, subprocess.CalledProcessError) as error:
        raise BuildError("package staging needs a readable mdo Git index") from error
    if not files:
        raise BuildError("the mdo Git index contains no app files")
    return sorted({Path(os.fsdecode(entry)).relative_to("app") for entry in files.split(b"\0") if entry})

def stage_app(package: Path) -> None:
    def copy(relative: Path) -> None:
        source = APP / relative
        if (source.is_symlink() or not source.resolve().is_relative_to(APP.resolve())
                or not source.is_file()):
            raise BuildError(f"missing or unsafe package input: app/{relative.as_posix()}")
        target = package / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)

    if package.exists():
        shutil.rmtree(package)
    for relative in tracked_app_files():
        copy(relative)
    for name in ("mdo_unity.c", "deps.lock", "application-routes.inc.h", "application-contracts.inc.h",
                 "application-native.inc.h", "application-sdk-fingerprint.inc.h"):
        copy(Path("generated") / name)
    sdk = Path("generated/module-sdk/mdo")
    for name in ("agent", "builtin_tool", "command", "execution", "instance", "lease", "lifecycle",
                 "mailbox", "module", "sdk", "state", "work", "workbench"):
        copy(sdk / (name + ".h"))
    for header in sorted((package / "include/mdo").glob("*.h")):
        if header.name != "application.h":
            relative = sdk / "native" / header.name
            copy(relative)
            native = package / relative
            data = native.read_bytes()
            # Keep context-dependent mirrors intact. A self-contained duplicate
            # can reference its canonical copy inside the packaged VFS.
            if (len(data) >= 2048 and data == header.read_bytes()
                    and not re.search(rb'^\s*#\s*include\s*"', data, re.M)):
                native.write_text(f'#include "../../../../include/mdo/{header.name}"\n',
                                  encoding="utf-8", newline="\n")
    # Regenerate archives from staged resources so a local file cannot enter
    # indirectly through a built-in extension ZIP.
    import extension_builtins
    extension_builtins.generate(ROOT, app=package)


def host_profile_arguments(full_host: bool) -> list[str]:
    return [] if full_host else ["--profile", str(HOST_PROFILE_PATH)]


def host_profile_digest(full_host: bool) -> str:
    if full_host:
        return "full"
    value = load_object(HOST_PROFILE_PATH)
    value["xrt_modules"] = sorted(value["xrt_modules"])
    if "windows_sdk_headers" in value:
        value["windows_sdk_headers"] = sorted(value["windows_sdk_headers"])
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def stamp_host_overlay(host: Path, lock: dict) -> None:
    """Bind a freshly built native binary to the verified SDK compatibility patch."""
    receipt_path = host.with_name(host.name + ".build.json")
    receipt = load_object(receipt_path)
    if receipt.get("binary_sha256") != hashlib.sha256(host.read_bytes()).hexdigest():
        raise BuildError("cannot stamp changed native host: " + str(host))
    receipt["sdk_overlay_sha256"] = lock.get("sdk_overlay", {}).get("sha256", "")
    write_if_changed(receipt_path, (json.dumps(receipt, indent=2) + "\n").encode())


def verify_host_receipt(host: Path, lock: dict, full_host: bool, *, icon: bool = False) -> None:
    """A locked dependency alone cannot prove a reused binary matches it."""
    receipt_path = host.with_name(host.name + ".build.json")
    try:
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
        revision = receipt.get("revision", "")
        valid = (receipt.get("schema_version") == 1
                 and receipt.get("profile_sha256") == host_profile_digest(full_host)
                 and re.fullmatch(r"[0-9a-f]{7,40}", revision) is not None
                 and lock["xserver"]["commit"].startswith(revision)
                 and receipt.get("sdk_overlay_sha256", "") == lock.get("sdk_overlay", {}).get("sha256", "")
                 and set(lock["xserver"]["required_extensions"]).issubset(receipt.get("extensions", []))
                 and receipt.get("binary_sha256") == hashlib.sha256(host.read_bytes()).hexdigest())
        if icon:
            valid = valid and receipt.get("icon_sha256") == hashlib.sha256(ICON_PATH.read_bytes()).hexdigest()
        if not valid:
            raise ValueError("binary, revision, profile, extensions or icon mismatch")
    except (OSError, ValueError, TypeError, AttributeError) as error:
        raise BuildError(f"cannot reuse {host}: {error}; rebuild without --skip-host-build/--skip-native-build") from error
    if not full_host:
        # Check actual application API references before creating a release.
        # This also guards future mdo changes that need an additional xrt root.
        available = set(receipt.get("xrt_symbols", []))
        extension_symbols = receipt.get("extension_symbols", {})
        if not isinstance(extension_symbols, dict):
            raise BuildError("host extension API receipt is invalid; rebuild the host")
        for name in lock["xserver"]["required_extensions"]:
            names = extension_symbols.get(name, [])
            if not isinstance(names, list) or any(not isinstance(symbol, str) for symbol in names):
                raise BuildError("host extension API receipt is invalid; rebuild the host")
            available.update(names)
        used = set()
        for path in APP.rglob("*"):
            if path.suffix not in (".c", ".h") or "generated" in path.relative_to(APP).parts:
                continue
            source = path.read_text(encoding="utf-8")
            # SDK headers declare the entire public API; declarations and text
            # are not references from the application to a runtime symbol.
            source = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*', " ", source, flags=re.DOTALL)
            source = re.sub(r"\bXRT_API\b[^;{}]*;", " ", source)
            used.update(re.findall(r"\b(xrt[A-Za-z0-9_]+)\s*\(", source))
        missing = sorted(used - available)
        if missing:
            raise BuildError("compact host is missing application APIs: " + ", ".join(missing) + "; check tools/host-profile.json and selected extension exports")


def verify_linux_host_abi(receipt: dict, libc: str, frontend: str, maximum: str) -> None:
    """A cached host must satisfy the same release ceiling as a fresh build."""
    if maximum != "native" and not re.fullmatch(r"[0-9]+\.[0-9]+(?:\.[0-9]+)?", maximum):
        raise BuildError("invalid --glibc-max: " + maximum)
    for key in ("linux_abi", "gui_linux_abi") if frontend == "native" else ("linux_abi",):
        value = receipt.get(key)
        if not isinstance(value, dict):
            raise BuildError("host ABI receipt is missing; rebuild without --skip-host-build")
        required = value.get("glibc_required")
        if key == "linux_abi" and bool(value.get("static_core")) != (libc == "musl"):
            raise BuildError("host ABI receipt does not match the requested libc")
        if required is not None:
            if not isinstance(required, str) or not re.fullmatch(r"[0-9]+\.[0-9]+(?:\.[0-9]+)?", required):
                raise BuildError("host ABI receipt has an invalid glibc version")
            if maximum != "native" and tuple(map(int, required.split('.'))) > tuple(map(int, maximum.split('.'))):
                raise BuildError(f"cached {key} requires glibc {required}, maximum is {maximum}; rebuild in the baseline root")


def verify_musl_host_stack(host: Path) -> None:
    """musl uses PT_GNU_STACK to size new native threads (128 KiB otherwise).

    Nested Agent tool batches alone need more than 280 KiB per frame. Require
    the linked default on cached hosts too, before packing a crashing product.
    """
    with host.open("rb") as stream:
        header = stream.read(64)
        if len(header) != 64 or header[:6] != b"\x7fELF\x02\x01":
            raise BuildError("musl host must be a little-endian ELF64 executable")
        offset = struct.unpack_from("<Q", header, 32)[0]
        width, count = struct.unpack_from("<HH", header, 54)
        if width < 56 or width > 4096 or not 0 < count <= 256:
            raise BuildError("musl host has an invalid program header table")
        for index in range(count):
            stream.seek(offset + index * width)
            entry = stream.read(56)
            if len(entry) != 56:
                raise BuildError("musl host has a truncated program header table")
            if struct.unpack_from("<I", entry)[0] == 0x6474E551:
                if struct.unpack_from("<Q", entry, 40)[0] >= MUSL_THREAD_STACK_BYTES:
                    return
                break
    raise BuildError("musl native threads need an 8 MiB default stack; rebuild without --skip-host-build")


def build(args: argparse.Namespace, xserver: Path, lock: dict) -> None:
    edition = getattr(args, "edition", "gui")
    libc = getattr(args, "libc", "glibc")
    if os.name == "nt" and libc == "musl":
        raise BuildError("musl targets Linux; use MinGW GCC on Windows")
    if libc == "musl" and getattr(args, "sysroot", None) is None:
        raise BuildError("musl builds require --sysroot; tools/build_linux.py prepares it automatically")
    frontend = "none" if edition == "server" else "native"
    suffix = ".exe" if os.name == "nt" else ""
    output = (args.output or ROOT / (("mdo-server" if edition == "server" else "mdo") + suffix)).resolve()
    if not args.dry_run:
        output.parent.mkdir(parents=True, exist_ok=True)
    legacy = os.name == "nt" and edition == "gui"
    host_dir = ROOT / ".build/host" if legacy else ROOT / ".build/host" / (("windows" if os.name == "nt" else "linux") + "-" + edition + "-" + libc)
    if getattr(args, "host_dir", None) is not None:
        host_dir = args.host_dir.resolve()
    host = host_dir / ("xs" + suffix)
    extensions = lock["xserver"].get("required_extensions")
    if not isinstance(extensions, list) or not all(isinstance(item, str) for item in extensions):
        raise BuildError("xserver.required_extensions must be a string array")
    if not args.skip_host_build:
        os.environ["XS_BUILD_COMMIT"] = lock["xserver"]["commit"]
        run([
            sys.executable, "tools/build.py", *extensions,
            "--build-dir", str(host_dir / "objects" if getattr(args, "host_dir", None) is not None
                               else ROOT / ".build" / "xserver" / (edition + "-" + libc)),
            "--output", str(host),
            "--cc", args.cc,
            "--frontend", frontend,
            "--gui-cc", getattr(args, "gui_cc", "gcc"),
            *(["--glibc-max", getattr(args, "glibc_max", "2.28")] if os.name != "nt" else []),
            *(["--sysroot", str(args.sysroot), "--compile-extra", "-idirafter " + shlex.quote(str(args.sysroot / "include")), f"--link-extra=-static -Wl,-z,stack-size={MUSL_THREAD_STACK_BYTES}"] if libc == "musl" else []),
            *host_profile_arguments(args.full_host),
            *(["--icon", str(ICON_PATH)] if os.name == "nt" else []),
        ], xserver, args.dry_run)
    elif not args.dry_run and not host.is_file():
        raise BuildError(f"--skip-host-build requested but {host} does not exist")

    packer = host.with_name("xsw.exe") if os.name == "nt" and edition == "gui" else host
    if not args.dry_run and not packer.is_file():
        raise BuildError(f"pack host was not built: {packer}")
    if not args.dry_run:
        if not args.skip_host_build:
            stamp_host_overlay(host, lock)
            if packer != host:
                stamp_host_overlay(packer, lock)
        verify_host_receipt(packer, lock, args.full_host, icon=os.name == "nt")
        if libc == "musl":
            verify_musl_host_stack(host)
    if not args.dry_run:
        receipt = load_object(host.with_name(host.name + ".build.json"))
        if receipt.get("frontend") != frontend or (libc == "musl" and "-static" not in receipt.get("link_extra", "")):
            raise BuildError("host frontend/libc does not match this product; rebuild the host")
        if sys.platform == "linux":
            verify_linux_host_abi(receipt, libc, frontend, getattr(args, "glibc_max", "2.28"))
    package = ROOT / ".build/packages" / (output.stem + "-" + host_dir.name if getattr(args, "host_dir", None) is not None
                                          else ("windows" if os.name == "nt" else "linux") + "-" + edition + "-" + libc)
    if not args.dry_run:
        # copytree overlays stale files, so pack only a fresh staging tree.
        if not package.resolve().is_relative_to((ROOT / ".build/packages").resolve()):
            raise BuildError("package staging directory escaped the build workspace")
        stage_app(package)
        import build_model_supervisor
        build_model_supervisor.build(package / ("generated/native/windows/model-supervisor.exe" if os.name == "nt" else "generated/native/linux/model-supervisor"), args.cc)
        if os.name == "nt":
            import build_cli_forwarder
            build_cli_forwarder.build(xserver, package / "generated/native/windows/cli-forwarder.exe", args.cc)
        config = load_object(package / "xs.json")
        for service in config["services"]:
            if service.get("class") != "app":
                continue
            if edition == "server":
                service.pop("window", None)
                service["port"] = 5390
            elif os.name != "nt":
                service["window"]["profile_dir"]["subdir"] = "data/cache/webkit"
        write_if_changed(package / "xs.json", (json.dumps(config, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
        unity = package / "generated/mdo_unity.c"
        linux_defines = ""
        if os.name != "nt":
            build_id = load_object(APP / "release.json")["linux_" + libc + "_" + edition + "_build_id"]
            linux_defines = f'#define MDO_PRODUCT_LIBC "{libc}"\n#define MDO_BUILD_ID {build_id}u\n'
        elif edition == "server":
            build_id = load_object(APP / "release.json")["windows_server_build_id"]
            linux_defines = f'#define MDO_BUILD_ID {build_id}u\n'
        public_key = os.environ.get("MDO_UPDATE_PUBLIC_KEY", "").strip().lower()
        if public_key and not re.fullmatch(r"[0-9a-f]{64}", public_key):
            raise BuildError("MDO_UPDATE_PUBLIC_KEY must be a 32-byte Ed25519 public key in hex")
        signature_define = f'#define MDO_UPDATE_PUBLIC_KEY_HEX "{public_key}"\n' if public_key else ""
        unity.write_text(signature_define + linux_defines + ("#define MDO_SERVER_BUILD 1\n" if edition == "server" else "") + '#define MDO_PRODUCT_EDITION "' + ("server" if edition == "server" else "desktop") + '"\n' + unity.read_text(encoding="utf-8"), encoding="utf-8")
    if not args.dry_run:
        output.parent.mkdir(parents=True, exist_ok=True)
    if not args.dry_run:
        verify_package_resources(package, windows=os.name == "nt")
    run([str(packer), "pack", str(package), "-o", str(output)], ROOT, args.dry_run)
    if not args.dry_run:
        digest = hashlib.sha256()
        package_files = {}
        for path in sorted(package.rglob('*')):
            if path.is_file():
                name = path.relative_to(package).as_posix()
                checksum = hashlib.sha256(path.read_bytes())
                package_files[name] = checksum.hexdigest()
                digest.update(name.encode() + b'\0')
                digest.update(checksum.digest())
        product = {"schema_version": 1, "platform": "windows" if os.name == "nt" else "linux",
                   "version_code": release_code(load_object(APP / "release.json")),
                   "edition": edition, "libc": "mingw" if os.name == "nt" else libc,
                   "xs_commit": lock['xserver']['commit'], "mdo_commit": git_head(ROOT),
                   "packaged_app_sha256": digest.hexdigest(),
                   "packaged_app_files": package_files,
                   "mdo_worktree_dirty": bool(subprocess.check_output(
                       ["git", "status", "--porcelain", "--untracked-files=all"], cwd=ROOT)),
                   "sha256": hashlib.sha256(output.read_bytes()).hexdigest(), "bytes": output.stat().st_size,
                   # Windows GUI packs embed xsw.exe, whereas xs.exe is the
                   # console host used by probes. Record the actual prefix.
                   "host": load_object(packer.with_name(packer.name + ".build.json"))}
        receipt_path = output.with_name('build.json') if output.parent != ROOT else ROOT / '.build/product-receipts' / (output.name + '.json')
        write_if_changed(receipt_path, (json.dumps(product, indent=2) + '\n').encode())
    print(f"[mdo] {'would build' if args.dry_run else 'built'} {output}", flush=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xserver-root", type=Path,
                        help="xserver checkout at the exact revision in deps.lock")
    parser.add_argument("--output", type=Path, help="mdo executable path")
    parser.add_argument("--host-dir", type=Path, help="isolated host output and object directory")
    parser.add_argument("--edition", choices=("gui", "server"), default="gui")
    parser.add_argument("--libc", choices=("glibc", "musl"), default="glibc", help="Linux libc (Windows uses MinGW)")
    parser.add_argument("--sysroot", type=Path, help="musl target CRT to embed in the TCC VFS")
    parser.add_argument("--gui-cc", default="gcc", help="glibc compiler for Linux GTK helper")
    parser.add_argument("--glibc-max", default="2.28", help="maximum Linux GLIBC import version; native for development only")
    parser.add_argument("--cc", default="gcc", help="C/C++ compiler used by xserver")
    parser.add_argument("--builtin-connection", type=Path,
                        help="obsolete compatibility argument; online provider keys are never bundled")
    parser.add_argument("--prepare-only", action="store_true",
                        help="verify dependencies and generate the unity source only")
    parser.add_argument("--skip-host-build", action="store_true",
                        help="reuse .build/host after dependency verification")
    parser.add_argument("--full-host", action="store_true", help="use the complete xs/xrt/Windows SDK instead of the mdo compact profile")
    parser.add_argument("--dry-run", action="store_true",
                        help="print host and pack commands without executing them")
    args = parser.parse_args(argv)
    try:
        lock = load_object(LOCK_PATH)
        if lock.get("schema_version") != 1:
            raise BuildError("deps.lock has an unsupported schema_version")
        xserver = find_xserver(args.xserver_root, lock)
        verify_dependencies(xserver, lock)
        prepare(lock, args.builtin_connection)
        print(f"[mdo] dependencies verified at {lock['xserver']['commit'][:12]}", flush=True)
        print(f"[mdo] generated {UNITY_PATH.relative_to(ROOT)}", flush=True)
        if not args.prepare_only:
            build(args, xserver, lock)
    except (BuildError, KeyError, OSError, subprocess.CalledProcessError, ValueError) as error:
        print(f"[mdo] failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""MDO-0 source layout, dependency lock, and unity generation contracts."""

from __future__ import annotations

import importlib.util
import argparse
import contextlib
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
SPEC = importlib.util.spec_from_file_location("mdo_build", ROOT / "tools" / "build_mdo.py")
assert SPEC is not None and SPEC.loader is not None
BUILD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(BUILD)


def load_driver(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / filename)
    module = importlib.util.module_from_spec(spec)
    with patch.dict(sys.modules, {"build_mdo": BUILD}):
        spec.loader.exec_module(module)
    return module


ANDROID_BUILD = load_driver("mdo_android_build", "build_android.py")
ALL_BUILD = load_driver("mdo_all_build", "build.py")


class BuildContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.lock = json.loads((ROOT / "deps.lock").read_text(encoding="utf-8"))

    def stage_native_sources(self, root: Path, sdk: Path) -> None:
        for relative, row in self.lock["sdk_overlay"].get("native_sources", {}).items():
            data = (ROOT / row["path"]).read_bytes()
            for target in (root / row["path"], sdk / relative):
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)

    def test_fresh_sdk_patch_applies_inside_another_git_checkout(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            project = Path(raw).resolve()
            source = project / "source"
            source.mkdir()
            def git(directory, *args):
                return subprocess.check_output(["git", "-C", str(directory), *args],
                    stderr=subprocess.DEVNULL, text=True).strip()
            git(project, "init")
            (project / "target.txt").write_text("outer\n", encoding="utf-8")
            git(source, "init")
            (source / "target.txt").write_text("before\n", encoding="utf-8")
            library = source / "lib/xwork"
            library.mkdir(parents=True)
            (library / "xwork.h").write_bytes(b"/* upstream interface */\n")
            git(source, "add", "target.txt", "lib")
            git(source, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                "commit", "-m", "fixture")
            revision = git(source, "rev-parse", "HEAD")
            patch_file = project / "compat.patch"
            patch_file.write_text("diff --git a/target.txt b/target.txt\n"
                "--- a/target.txt\n+++ b/target.txt\n@@ -1 +1 @@\n-before\n+after\n",
                encoding="utf-8", newline="\n")
            record = {"base_commit": revision, "path": "compat.patch",
                      "sha256": hashlib.sha256(patch_file.read_bytes()).hexdigest()}
            lock = {**self.lock, "xserver": {**self.lock["xserver"], "commit": revision},
                    "sdk_overlay": record,
                    "libraries": {"xwork": {"production_tree_sha256": BUILD.production_tree_sha256(library)}}}
            def verify(sdk, _lock):
                self.assertEqual((sdk / "target.txt").read_text(encoding="utf-8"), "after\n")
            with patch.object(BUILD, "ROOT", project), \
                 patch.object(os, "environ", {**os.environ, "MDO_SDK_OVERLAY_CACHE": str(project / ".build/sdk-overlays")}), \
                 patch.object(BUILD, "verify_dependencies", side_effect=verify) as verified:
                drift = {**lock, "libraries": {"xwork": {"production_tree_sha256": "0" * 64}}}
                with self.assertRaisesRegex(BUILD.BuildError, "through XRT and XS"):
                    BUILD.prepare_sdk_overlay(source, drift)
                verified.assert_not_called()
                sdk = BUILD.prepare_sdk_overlay(source, lock)
                verified.assert_called_once()
                self.assertEqual((sdk / "target.txt").read_text(encoding="utf-8"), "after\n")
                self.assertEqual((project / "target.txt").read_text(encoding="utf-8"), "outer\n")

    def test_explicit_sdk_export_does_not_require_git_or_the_original_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            sdk = root / "exported-sdk"; sdk.mkdir()
            compat = root / "compat.patch"; compat.write_bytes(b"locked compatibility patch")
            record = {**self.lock["sdk_overlay"], "path": "compat.patch",
                      "sha256": hashlib.sha256(compat.read_bytes()).hexdigest()}
            (sdk / ".mdo-sdk-overlay.json").write_text(json.dumps(record), encoding="utf-8")
            self.stage_native_sources(root, sdk)
            lock = {**self.lock, "sdk_overlay": record}
            with patch.object(BUILD, "ROOT", root), patch.object(os, "environ",
                    {**os.environ, "MDO_SDK_OVERLAY_CACHE": str(root / "different-cache")}), \
                    patch.object(BUILD.subprocess, "run", side_effect=AssertionError("must not export patched SDK from Git")):
                self.assertEqual(BUILD.find_xserver(sdk, lock), sdk)
                self.assertFalse((root / "different-cache").exists())
                relative = next(iter(record["native_sources"]))
                native = sdk / relative
                original = native.read_bytes()
                native.write_bytes(original + b"\n/* changed export */\n")
                with self.assertRaisesRegex(BUILD.BuildError, "Native browser source/SDK patch mismatch"):
                    BUILD.find_xserver(sdk, lock)
                native.write_bytes(original)
                compat.write_bytes(b"changed patch")
                with self.assertRaisesRegex(BUILD.BuildError, "patch hash mismatch"):
                    BUILD.find_xserver(sdk, lock)

    def test_android_editions_keep_distinct_outputs_and_build_ids(self) -> None:
        release = json.loads((ROOT / "app/release.json").read_text(encoding="utf-8"))
        args = argparse.Namespace(edition="both", output=None, version_code=None)
        outputs = ANDROID_BUILD.edition_outputs(args, release)
        self.assertEqual(outputs, [
            ("lite", ROOT / "mdo-arm64-v8a.apk", release["android_lite_build_id"]),
            ("full", ROOT / "mdo-full-arm64-v8a.apk", release["android_full_build_id"]),
        ])
        with tempfile.TemporaryDirectory() as raw:
            args.edition = "full"
            args.output = Path(raw) / "qa.apk"
            args.version_code = 30000099
            self.assertEqual(ANDROID_BUILD.edition_outputs(args, release), [("full", args.output.resolve(), 30000099)])
            args.edition = "both"
            with self.assertRaises(BUILD.BuildError):
                ANDROID_BUILD.edition_outputs(args, release)

    def test_verified_cached_sdk_needs_no_additional_checkout(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            compat = root / "compat.patch"; compat.write_bytes(b"locked patch")
            record = {**self.lock["sdk_overlay"], "path": "compat.patch",
                      "sha256": hashlib.sha256(compat.read_bytes()).hexdigest()}
            sdk = root / ".build/sdk-overlays" / record["sha256"]
            sdk.mkdir(parents=True)
            (sdk / ".mdo-sdk-overlay.json").write_text(json.dumps(record), encoding="utf-8")
            self.stage_native_sources(root, sdk)
            lock = {**self.lock, "sdk_overlay": record}
            with patch.object(BUILD, "ROOT", root), \
                 patch.object(os, "environ", {**os.environ, "MDO_SDK_OVERLAY_CACHE": str(root / ".build/sdk-overlays")}), \
                 patch.object(BUILD, "verify_dependencies") as verify, \
                 patch.object(BUILD, "git_head", side_effect=AssertionError("must reuse the SDK export")), \
                 patch.object(BUILD, "restore_bundled_xserver", side_effect=AssertionError("must not create a checkout")):
                self.assertEqual(BUILD.find_xserver(None, lock), sdk)
                verify.assert_called_once_with(sdk, lock)
                compat.write_bytes(b"damaged patch")
                with self.assertRaisesRegex(BUILD.BuildError, "patch hash mismatch"):
                    BUILD.find_xserver(None, lock)

    def test_unified_build_runs_both_editions_and_reuses_desktop_host(self) -> None:
        toolchain = ["--sdk", "/sdk", "--java-home", "/java", "--wsl"]
        with patch.object(ALL_BUILD, "android_toolchain", return_value=toolchain), \
             patch.object(BUILD, "find_xserver", return_value=ROOT / ".build/implementation-xs"), \
             patch.object(BUILD, "run") as run:
            self.assertEqual(ALL_BUILD.main(["--skip-host-build", "--skip-native-build"]), 0)
        self.assertEqual(run.call_count, 2)
        desktop, android = [call.args[0] for call in run.call_args_list]
        self.assertEqual(Path(desktop[1]).name, "build_mdo.py")
        self.assertEqual(Path(android[1]).name, "build_android.py")
        self.assertEqual(android[android.index("--edition") + 1], "both")
        self.assertIn("--skip-host-build", android)
        self.assertIn("--skip-native-build", android)
        self.assertNotIn("--output", android)

    def test_unified_build_failure_does_not_continue_or_report_success(self) -> None:
        with patch.object(ALL_BUILD, "android_toolchain", return_value=["--sdk", "/sdk", "--java-home", "/java"]), \
             patch.object(BUILD, "find_xserver", return_value=ROOT / ".build/implementation-xs"), \
             patch.object(BUILD, "run", side_effect=subprocess.CalledProcessError(1, "build")) as run, \
             contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(ALL_BUILD.main([]), 1)
        self.assertEqual(run.call_count, 1)

    def test_reused_host_requires_matching_profile_revision_icon_and_bytes(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            base = Path(raw)
            host = base / "xs.exe"
            host.write_bytes(b"fixture-host")
            app = base / "app"
            app.mkdir()
            (app / "entry.c").write_text('const char* text = "https://example.test/xrtTextOnly()"; void f(void) { xrtFree(0); }', encoding="utf-8")
            (app / "sdk.h").write_text("XRT_API str xrtHeaderOnly(void);", encoding="utf-8")
            receipt = {"schema_version": 1, "profile_sha256": BUILD.host_profile_digest(False),
                       "sdk_overlay_sha256": self.lock.get("sdk_overlay", {}).get("sha256", ""),
                       "revision": self.lock["xserver"]["commit"],
                       "extensions": self.lock["xserver"]["required_extensions"],
                       "icon_sha256": hashlib.sha256(BUILD.ICON_PATH.read_bytes()).hexdigest(),
                       "binary_sha256": hashlib.sha256(host.read_bytes()).hexdigest(),
                       "xrt_symbols": ["xrtFree"]}
            path = host.with_name("xs.exe.build.json")
            with patch.object(BUILD, "APP", app):
                path.write_text(json.dumps(receipt))
                BUILD.verify_host_receipt(host, self.lock, False, icon=True)
                for key, value in (("profile_sha256", "full"), ("revision", "0000000"),
                                   ("sdk_overlay_sha256", "previous-overlay"),
                                   ("icon_sha256", "0" * 64), ("binary_sha256", "0" * 64),
                                   ("extensions", []), ("xrt_symbols", [])):
                    with self.subTest(key=key):
                        path.write_text(json.dumps({**receipt, key: value}))
                        with self.assertRaises(BUILD.BuildError):
                            BUILD.verify_host_receipt(host, self.lock, False, icon=True)
                path.unlink()
                with self.assertRaises(BUILD.BuildError):
                    BUILD.verify_host_receipt(host, self.lock, False)

    def test_default_host_is_compact_and_full_mode_is_explicit(self) -> None:
        self.assertEqual(BUILD.host_profile_arguments(False), ["--profile", str(BUILD.HOST_PROFILE_PATH)])
        self.assertEqual(BUILD.host_profile_arguments(True), [])
        self.assertEqual(BUILD.host_profile_digest(True), "full")
        self.assertEqual(len(BUILD.host_profile_digest(False)), 64)

    def test_online_models_never_bundle_a_provider_credential(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            source, target = Path(raw) / "connection.json", Path(raw) / "bundled.key"
            with patch.object(BUILD, "BUILTIN_CONNECTION_PATH", source), patch.object(BUILD, "BUILTIN_KEY_PATH", target):
                BUILD.prepare_builtin_credential()
                self.assertFalse(target.exists())
                source.write_text('{"api_key":"fixture-only-key"}', encoding="ascii")
                target.write_bytes(b"stale-provider-key")
                BUILD.prepare_builtin_credential()
                self.assertFalse(target.exists())
                source.write_text('{"api_key":"bad\\nkey"}', encoding="ascii")
                BUILD.prepare_builtin_credential()
                self.assertFalse(target.exists())
                source.unlink()
                BUILD.prepare_builtin_credential()
                self.assertFalse(target.exists())
                BUILD.prepare_builtin_credential(source)
                self.assertFalse(target.exists())

    def test_dependency_lock_is_complete_and_exact(self) -> None:
        self.assertEqual(self.lock["schema_version"], 1)
        self.assertEqual(self.lock["hash_algorithm"],
                         "sha256-path-nul-lf-normalized-content-nul-v1")
        self.assertRegex(self.lock["xrt"]["commit"], r"^[0-9a-f]{40}$")
        self.assertRegex(self.lock["xserver"]["commit"], r"^[0-9a-f]{40}$")
        self.assertEqual(self.lock["xserver"]["required_extensions"],
                         ["xwork", "webview", "image", "xrudp", "xoauth2", "md4c"])
        image = self.lock["xserver"]["native_extensions"]["image"]
        self.assertEqual(image["abi_version"], 1)
        self.assertRegex(image["tree_sha256"], r"^[0-9a-f]{64}$")
        for name in ("xllm", "xllm-session", "xwork"):
            record = self.lock["libraries"][name]
            self.assertRegex(record["source_commit"], r"^[0-9a-f]{40}$")
            self.assertRegex(record["production_tree_sha256"], r"^[0-9a-f]{64}$")
        self.assertEqual(self.lock["pack"], {"format": "XRTPACK", "version": 1})
        self.assertEqual(self.lock["mdo"], {
            "module_abi_version": 2,
            "session_event_schema_version": 16,
            "session_schema_version": 3,
            "config_schema_version": 1,
        })

    def test_xrudp_native_sources_and_embedded_headers_share_the_xrt_snapshot(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            root = Path(raw)
            revision = "a" * 40
            names = ["lib/xrudp/include/xrudp.h", "lib/xrudp/src/network/rudp_endpoint.c",
                     "src/script/import_xrudp.inc"]
            files = {}
            for name in names:
                source = root / name
                source.parent.mkdir(parents=True, exist_ok=True)
                source.write_bytes(name.encode())
                files[name] = {"sha256": hashlib.sha256(source.read_bytes()).hexdigest()}
            manifest = root / "lib/xrt_sources.lock.json"
            manifest.write_text(json.dumps({"files": files, "upstream_commit": revision}), encoding="utf8")
            record = {"source_commit": revision, "snapshot_manifest_sha256": BUILD.source_file_sha256(manifest)}
            BUILD.verify_xrudp_snapshot(root, record, revision)
            with self.assertRaisesRegex(BUILD.BuildError, "same upstream"):
                BUILD.verify_xrudp_snapshot(root, record, "b" * 40)
            for name in names:
                with self.subTest(name=name):
                    (root / name).write_bytes(b"stale")
                    with self.assertRaisesRegex(BUILD.BuildError, "source differs"):
                        BUILD.verify_xrudp_snapshot(root, record, revision)
                    (root / name).write_bytes(name.encode())
            (root / names[0]).unlink()
            with self.assertRaisesRegex(BUILD.BuildError, "file list"):
                BUILD.verify_xrudp_snapshot(root, record, revision)

    def test_dependency_source_hash_is_checkout_line_ending_independent(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            root = Path(raw)
            lf = root / "lf.h"
            crlf = root / "crlf.h"
            lf.write_bytes(b"one\ntwo\n")
            crlf.write_bytes(b"one\r\ntwo\r\n")
            self.assertEqual(BUILD.source_file_sha256(lf),
                             BUILD.source_file_sha256(crlf))

    def test_native_image_pin_covers_decoder_and_license_bytes(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            root = Path(raw)
            (root / "vendor").mkdir(); (root / "src").mkdir()
            (root / "xs-image.c").write_bytes(b"wrapper\n")
            (root / "src/config.h").write_bytes(b"scalar\n")
            (root / "UPSTREAM.json").write_bytes(b"{}\n")
            notice = root / "vendor/LICENSE"
            notice.write_bytes(b"license\n")
            first = BUILD.image_extension_sha256(root)
            notice.write_bytes(b"license\r\n")
            self.assertEqual(first, BUILD.image_extension_sha256(root))
            notice.write_bytes(b"different license\n")
            self.assertNotEqual(first, BUILD.image_extension_sha256(root))
            notice.write_bytes(b"license\n")
            (root / "vendor/decoder.c").write_bytes(b"added decoder\n")
            self.assertNotEqual(first, BUILD.image_extension_sha256(root))

    def test_new_source_root_is_independent_from_legacy_app(self) -> None:
        sources = BUILD.source_list()
        self.assertTrue(sources)
        self.assertEqual(len(sources), len(set(sources)))
        self.assertEqual(sources[0], "src/storage/home.c")
        self.assertEqual(sources[-1], "src/bootstrap/service.c")
        for unit in sources:
            self.assertTrue(unit.startswith("src/") and unit.endswith(".c"), unit)
            self.assertTrue((ROOT / "app" / unit).is_file(), unit)
        for required in ("src/extensions/manager.c", "src/modules/manager.c",
                         "src/agents/runtime.c", "src/api/router.c"):
            self.assertIn(required, sources)
        # Validate the actual include closure rather than an obsolete snapshot
        # of the entire list; orphan code/headers must still fail the gate.
        BUILD.validate_source_graph(sources)
        for path in (ROOT / "app").rglob("*"):
            if path.is_file() and path.suffix.lower() in {".c", ".h", ".json", ".js"}:
                self.assertNotIn("app_bak", path.read_text(encoding="utf-8"))

    def test_source_graph_rejects_orphan_sources_and_private_headers(self) -> None:
        with tempfile.TemporaryDirectory() as raw:
            app = Path(raw)
            (app / "src").mkdir()
            (app / "include").mkdir()
            (app / "src/main.c").write_text('#include "helper.inc.c"\n')
            (app / "src/helper.inc.c").write_text('#include "../include/helper.h"\n')
            (app / "include/helper.h").write_text("/* reachable private header */\n")
            with patch.object(BUILD, "APP", app):
                BUILD.validate_source_graph(["src/main.c"])
                for name in ("src/orphan.c", "include/orphan.h"):
                    orphan = app / name
                    orphan.write_text("/* no entry */\n")
                    with self.assertRaisesRegex(BUILD.BuildError, "not reachable"):
                        BUILD.validate_source_graph(["src/main.c"])
                    orphan.unlink()

    def test_unity_generation_is_manifest_ordered_and_deterministic(self) -> None:
        first = BUILD.generated_unity(self.lock, BUILD.source_list())
        second = BUILD.generated_unity(self.lock, BUILD.source_list())
        self.assertEqual(first, second)
        self.assertEqual(first.count('#include "../src/storage/home.c"'), 1)
        self.assertEqual(first.count('#include "../src/security/secrets.c"'), 1)
        self.assertEqual(first.count('#include "../src/models/catalog.c"'), 1)
        self.assertEqual(first.count('#include "../src/bootstrap/bootstrap.c"'), 1)
        self.assertEqual(first.count('#include "../src/modules/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/skills/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/schedules/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/schedules/executor.c"'), 1)
        self.assertEqual(first.count('#include "../src/runs/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/approvals/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/asks/manager.c"'), 1)
        self.assertEqual(first.count('#include "../src/api/approvals.c"'), 1)
        self.assertEqual(first.count('#include "../src/api/asks.c"'), 1)
        self.assertEqual(first.count('#include "../src/api/workspace_files.c"'), 1)
        self.assertEqual(first.count('#include "../src/api/router.c"'), 1)
        self.assertEqual(first.count('#include "../src/bootstrap/service.c"'), 1)
        self.assertIn(self.lock["xrt"]["commit"], first)
        self.assertIn(self.lock["xserver"]["commit"], first)

    def test_module_sdk_header_is_generated_byte_for_byte(self) -> None:
        BUILD.prepare(self.lock)
        self.assertEqual(BUILD.GENERATED_MODULE_HEADER_PATH.read_bytes(),
                         BUILD.MODULE_HEADER_PATH.read_bytes())

    def test_dev_and_pack_configs_use_the_same_generated_entry(self) -> None:
        dev = json.loads((ROOT / "dev.json").read_text(encoding="utf-8"))
        packed = json.loads((ROOT / "app" / "xs.json").read_text(encoding="utf-8"))
        dev_host = dev["services"][0]["host_default"]
        packed_host = packed["services"][0]["host_default"]
        self.assertEqual(dev_host["devfile"], "app/" + packed_host["devfile"])
        self.assertEqual(dev_host["path"], "app/" + packed_host["path"])
        self.assertEqual(packed_host["devfile"], "generated/mdo_unity.c")

    def test_built_in_home_and_web_roots_are_explicit(self) -> None:
        home = ROOT / "app" / "default-home"
        for relative in ("config/defaults.json", "modules/README.md",
                         "skills/README.md", "mcp/README.md"):
            self.assertTrue((home / relative).is_file(), relative)
        defaults = json.loads((home / "config" / "defaults.json").read_text(encoding="utf-8"))
        self.assertEqual(defaults["schema_version"], 1)
        self.assertEqual(defaults["models"], {"default_model": "", "providers": [], "items": []})
        self.assertTrue((ROOT / "app" / "web" / "index.html").is_file())
        self.assertIn("mdo-home/", (ROOT / ".gitignore").read_text(encoding="utf-8"))
        self.assertIn("app/generated/", (ROOT / ".gitignore").read_text(encoding="utf-8"))

    def test_build_rejects_mixed_product_headers_and_event_format(self) -> None:
        BUILD.verify_product_schemas(self.lock)
        for key, value in self.lock["mdo"].items():
            stale = {**self.lock, "mdo": {**self.lock["mdo"], key: value - 1}}
            with self.subTest(key=key), self.assertRaisesRegex(BUILD.BuildError, key):
                BUILD.verify_product_schemas(stale)
        with tempfile.TemporaryDirectory() as raw:
            old = Path(raw) / "module.h"
            old.write_text("#define MDO_MODULE_ABI_VERSION 1u\n", encoding="ascii")
            with patch.object(BUILD, "MODULE_HEADER_PATH", old), self.assertRaisesRegex(
                    BUILD.BuildError, "MDO_MODULE_ABI_VERSION"):
                BUILD.verify_product_schemas(self.lock)

    def test_version_header_matches_locked_mdo_schemas(self) -> None:
        header = (ROOT / "app" / "include" / "mdo" / "version.h").read_text(
            encoding="utf-8")
        names = {
            "MDO_CONFIG_SCHEMA_VERSION": "config_schema_version",
            "MDO_SESSION_SCHEMA_VERSION": "session_schema_version",
            "MDO_MODULE_ABI_VERSION": "module_abi_version",
        }
        for macro_name, lock_name in names.items():
            match = re.search(rf"#define\s+{macro_name}\s+(\d+)u", header)
            self.assertIsNotNone(match, macro_name)
            self.assertEqual(int(match.group(1)), self.lock["mdo"][lock_name])


if __name__ == "__main__":
    unittest.main(verbosity=2)

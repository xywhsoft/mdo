"""Static contracts for the MDO Agent session product boundary."""

from __future__ import annotations

import json
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent


class AgentContractTests(unittest.TestCase):
    def test_agent_runtime_is_in_the_deterministic_unity_build(self) -> None:
        manifest = json.loads((ROOT / "app/sources.json").read_text(encoding="utf-8"))
        self.assertIn("src/agents/runtime.c", manifest["sources"])
        self.assertLess(
            manifest["sources"].index("src/modules/manager.c"),
            manifest["sources"].index("src/agents/runtime.c"),
        )

    def test_public_api_exposes_versioned_session_and_run_options(self) -> None:
        header = (ROOT / "app/include/mdo/agents.h").read_text(encoding="utf-8")
        for symbol in (
            "MdoAgentSessionOptions",
            "MdoAgentSessionInfo",
            "MdoAgentRunOptions",
            "MdoAgentRunInfo",
            "MdoAgentSessionCreateWithRuntime",
            "Recover",
            "MdoAgentSessionRef",
            "MdoAgentSessionRelease",
            "MdoAgentRunCreate",
            "MdoAgentRunStart",
            "MdoAgentRunWait",
            "MdoAgentRunCancel",
            "MdoAgentRunDestroy",
        ):
            self.assertIn(symbol, header)
        self.assertGreaterEqual(header.count("uint32 Size;"), 4)

    def test_only_xwork_drives_managed_model_steps_and_tool_delivery(self) -> None:
        forbidden = re.compile(
            r"\b(?:MdoAgent(?:SessionDriveNative|NativeContext|NativeDriveFn)|OnModelComplete|"
            r"mdoAgent(?:RunDefault|Native)|MDO_AGENT_(?:BEFORE_REQUEST|AFTER_RESPONSE)|"
            r"fPruneTrigger|uToolPruneBytes|xllmSession(?:CreateBound|BindClient|Send|Complete|"
            r"DispatchRequest|ForwardDriver|HasDriver|RunWithTools|BeginModelCall|"
            r"AddAssistantResponse|AddToolResult(?:WithImage)?|CommitCompaction))\b"
        )
        calls = {"xllmClientComplete": [], "xworkExecutorBind": []}
        for directory in ("app/src", "app/include", "include/mdo", "examples"):
            for path in (ROOT / directory).rglob("*"):
                if path.suffix not in (".c", ".h", ".inc"):
                    continue
                source = path.read_text(encoding="utf-8")
                relative = path.relative_to(ROOT).as_posix()
                self.assertNotRegex(source, forbidden, relative)
                for name in calls:
                    calls[name].extend(relative for _ in re.finditer(r"\b" + name + r"\s*\(", source))
        # One standalone model probe and the SDK's single admitted tool call.
        self.assertEqual(calls["xllmClientComplete"], ["app/src/models/online_access.inc.c"])
        self.assertEqual(calls["xworkExecutorBind"], ["app/src/agents/runtime.c"])
        for path in (ROOT / "examples/agents").glob("*.md"):
            self.assertNotRegex(path.read_text(encoding="utf-8"), r"(?m)^history\s*:")

    def test_runtime_pins_every_catalog_and_callback_owner(self) -> None:
        source = (ROOT / "app/src/agents/runtime.c").read_text(encoding="utf-8")
        for fragment in (
            "MdoModelCatalogSnapshot()",
            "MdoModuleCatalogSnapshot()",
            "Owner->Skills = MdoSkillCatalogForWorkspace(",
            "MdoSkillCatalogRelease(Owner->Skills)",
            "MdoModuleCatalogAgentAcquire",
            "MdoModuleCatalogAgentRelease",
            "AgentOptions.OnOwnerRetain = MdoAgentsOwnerRetainCallback",
            "AgentOptions.OnOwnerRelease = MdoAgentsOwnerReleaseCallback",
            "MdoAgentSessionRef(Session)",
        ):
            self.assertIn(fragment, source)

    def test_effective_selection_is_reported_and_limits_fail_closed(self) -> None:
        source = (ROOT / "app/src/agents/runtime.c").read_text(encoding="utf-8")
        self.assertIn("Agent output limit exceeds the selected model profile", source)
        self.assertIn("Agent context override exceeds the selected model profile", source)
        self.assertIn("subagent context override exceeds its selected model profile", source)
        self.assertIn("selected Skill requires a tool outside the Agent allowlist", source)
        self.assertIn("selected Skill prompt exceeds the Agent context injection limit", source)
        self.assertIn("Info->ModelGeneration = Session->ModelGeneration", source)
        self.assertIn("Info->ModuleGeneration = Session->ModuleGeneration", source)
        self.assertIn("Info->SkillGeneration = Session->SkillGeneration", source)

    def test_dependency_lock_pins_agent_libraries_to_host_xrt(self) -> None:
        lock = json.loads((ROOT / "deps.lock").read_text(encoding="utf-8"))
        libraries = lock["libraries"]
        self.assertEqual({record["version"] for record in libraries.values()}, {"4.0.0"})
        self.assertEqual(libraries["xwork"]["abi_version"], 23)
        self.assertEqual(libraries["xwork"]["event_schema_version"], 4)
        self.assertEqual(libraries["xllm-session"]["abi_version"], 6)
        self.assertEqual(libraries["xllm-session"]["persistence_schema_version"], 7)
        patch = (ROOT / lock["sdk_overlay"]["path"]).read_text(encoding="utf-8")
        self.assertTrue(patch.startswith("# Compact XS base " + lock["xserver"]["commit"] + "\n"))
        self.assertNotRegex(patch, r"(?m)^(?:diff --git a/|--- a/|\+\+\+ b/)lib/(?:xllm(?:-session)?|xwork)/")
        self.assertNotRegex(patch, r"(?m)^\+\+\+ b/src/script/import_(?:xllm(?:_session)?|xwork)\.inc")
        self.assertEqual({value["source_commit"] for value in libraries.values()}, {lock["xrt"]["commit"]})
        for name in ("xllm", "xllm-session", "xwork"):
            self.assertRegex(libraries[name]["source_commit"], r"^[0-9a-f]{40}$")
            self.assertRegex(libraries[name]["production_tree_sha256"], r"^[0-9a-f]{64}$")


if __name__ == "__main__":
    unittest.main()

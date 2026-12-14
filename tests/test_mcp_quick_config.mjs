import assert from "node:assert/strict";
import test from "node:test";
import { mcpConnectionDraft, parseMcpConnectionImport } from "../app/web/js/features/settings/mcp-quick-config.js";

test("direct URL is a private input and enables OAuth only on challenge", () => {
  const draft = mcpConnectionDraft("", { url: "http://127.0.0.1:19999/mcp" }, "quick-fixture");
  assert.equal(draft.name, "127.0.0.1");
  assert.deepEqual(draft.template.variants[0].config.oauth, { enabled: true, on_challenge: true });
  assert.deepEqual(draft.values, { endpoint: "http://127.0.0.1:19999/mcp" });
  assert(!JSON.stringify(draft.template).includes("19999"));
  assert.throws(() => mcpConnectionDraft("", { url: "http://outside.invalid/mcp" }, "fixture"));
  assert.throws(() => mcpConnectionDraft("", { url: "https://u:password@outside.invalid/mcp" }, "fixture"));
});

test("imports common envelopes and keeps credentials outside the template", () => {
  const source = { remote: { type: "http", url: "https://example.invalid/mcp", headers: { Authorization: "Bearer fixture-only" } } };
  for (const envelope of [{ mcpServers: source }, { servers: source }, source]) {
    const [row] = parseMcpConnectionImport(JSON.stringify(envelope));
    const draft = mcpConnectionDraft(row.name, row.source, "fixture");
    assert(!JSON.stringify(draft.template).includes("fixture-only"));
    assert.equal(draft.secrets["header-1"], "Bearer fixture-only");
    assert.equal(draft.template.variants[0].config.oauth, undefined);
  }
});

test("stdio preserves argv and reports unsupported input on the affected entry", () => {
  const draft = mcpConnectionDraft("Local", { command: "C:\\Some Tools\\service.exe", args: ["--name", "a b", ""], env: { TOKEN: "fixture-token" } }, "fixture");
  assert.equal(draft.values.program, "C:\\Some Tools\\service.exe");
  assert.equal(draft.values["argument-2"], "a b");
  assert.equal(draft.values["argument-3"], "");
  assert(!JSON.stringify(draft.template).includes("fixture-token"));
  assert.equal(draft.secrets["env-1"], "fixture-token");
  assert.equal(mcpConnectionDraft("Old", { type: "sse", url: "https://example.invalid/events" }, "old").transport, "sse");
});

test("advanced protocol pin survives JSON import while ambiguous or mismatched pins fail early", () => {
  const config = fields => mcpConnectionDraft("fixture", fields, "fixture").template.variants[0].config;
  assert.equal(config({ command: "local" }).protocol_version, "auto");
  for (const key of ["protocolVersion", "protocol_version"]) {
    const raw = JSON.stringify({ mcpServers: { demo: { command: "local", [key]: "2026-07-28" } } });
    const [entry] = parseMcpConnectionImport(raw);
    assert.equal(config(entry.source).protocol_version, "2026-07-28");
  }
  assert.throws(() => config({ command: "local", protocolVersion: "latest" }));
  assert.throws(() => config({ command: "local", protocolVersion: "auto", protocol_version: "2025-06-18" }));
  assert.throws(() => config({ url: "http://localhost/sse", protocolVersion: "2026-07-28" }));
  assert.equal(config({ url: "http://localhost/sse", protocolVersion: "2024-11-05" }).protocol_version, "2024-11-05");
});

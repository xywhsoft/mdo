import assert from "node:assert/strict";
import test from "node:test";
import { settingsPatch, validateOutputLimits, validateSettingsProxy } from
  "../app/web/js/features/settings/settings-view.js";

function fixture() {
  const names = ["locale", "theme", "font_size", "density", "submit_mode", "completion_sound",
    "prevent_sleep", "permission_profile", "line_ending", "reasoning_effort", "user_instructions", "reply_language",
    "reply_language_custom", "web_search", "memory", "schedules", "async_compaction", "max_parallel_tools",
    "max_parallel_subagents", "max_turns", "max_task_model_calls", "max_task_tokens", "model_request_timeout_seconds", "recovery_retries", "ca_pem_path", "open_mode", "confirm_external_write", "proxy_kind",
    "process_preview_kib", "process_turn_kib", "process_capture_mib", "process_store_mib",
    "process_retention_days", "process_auto_save", "process_fold_warnings",
    "proxy_host", "proxy_port", "proxy_user", "proxy_secret_ref", "proxy_bypass", "proxy_clear_secret"];
  const elements = Object.fromEntries(names.map(name => [name, {
    value: "", checked: false, disabled: false, validity: { valid: true },
    setCustomValidity(message) { this.validity.valid = !message; this.message = message; },
  }]));
  return { elements };
}

test("agent line ending choices reach the saved settings patch", () => {
  const form = fixture();
  for (const value of ["system", "file", "crlf", "lf"]) {
    form.elements.line_ending.value = value;
    assert.equal(settingsPatch(form).agent.line_ending, value);
  }
});

test("process preview and log settings stay independent and preserve disabled switches", () => {
  const form = fixture(), f = form.elements;
  f.process_preview_kib.value = "32"; f.process_turn_kib.value = "16";
  f.process_capture_mib.value = "64"; f.process_store_mib.value = "32";
  assert.equal(validateOutputLimits(form), false);
  assert.ok(f.process_turn_kib.message && f.process_store_mib.message);
  f.process_turn_kib.value = "128"; f.process_store_mib.value = "1024";
  f.process_retention_days.value = "7"; f.process_auto_save.checked = true;
  assert.equal(validateOutputLimits(form), true);
  assert.equal(f.process_turn_kib.message + f.process_store_mib.message, "");
  const saved = settingsPatch(form).agent;
  assert.deepEqual(Object.fromEntries(Object.entries(saved).filter(([key]) => key.startsWith("process_"))), {
    process_preview_kib: 32, process_turn_kib: 128, process_capture_mib: 64,
    process_store_mib: 1024, process_retention_days: 7, process_auto_save: true, process_fold_warnings: false,
  });
});

test("system mode ignores invalid manual fields without clearing the saved manual proxy", () => {
  const form = fixture();
  const fields = form.elements;
  fields.proxy_kind.value = "system";
  fields.proxy_host.value = "retained-host";
  fields.proxy_port.value = "not a number";
  fields.proxy_port.validity.valid = false;
  fields.proxy_secret_ref.value = "file:unused-reference";
  fields.proxy_clear_secret.checked = true;
  assert.equal(validateSettingsProxy(form, { transport: { proxy: { credential_configured: true } } }), true);
  assert.deepEqual(settingsPatch(form).transport.proxy, { kind: "system" });
  assert.equal(fields.proxy_host.value, "retained-host");
  for (const name of ["proxy_host", "proxy_port", "proxy_user", "proxy_secret_ref",
    "proxy_clear_secret", "proxy_bypass"]) assert.equal(fields[name].disabled, true, name);
  assert.equal(fields.proxy_host.required, false);
});

test("switching back to manual restores validation and the retained values", () => {
  const form = fixture(), fields = form.elements;
  fields.proxy_kind.value = "system"; validateSettingsProxy(form, null);
  fields.proxy_kind.value = "socks5";
  fields.proxy_host.value = "127.0.0.1"; fields.proxy_port.value = "1080";
  fields.proxy_secret_ref.value = "env:PROXY_TEST_SECRET";
  assert.equal(validateSettingsProxy(form, null), false);
  assert.ok(fields.proxy_user.message);
  assert.equal(fields.proxy_host.required, true);
  assert.equal(fields.proxy_port.min, "1");
  fields.proxy_user.value = "tester";
  assert.equal(validateSettingsProxy(form, null), true);
  const proxy = settingsPatch(form).transport.proxy;
  assert.equal(proxy.host, "127.0.0.1"); assert.equal(proxy.port, 1080);
  assert.equal(proxy.credential.secret_ref, "env:PROXY_TEST_SECRET");
  assert.equal(fields.proxy_host.disabled, false);
});

test("Agent turn settings preserve unlimited zero and a finite integer in the save patch", () => {
  const form = fixture();
  form.elements.max_turns.value = "0";
  form.elements.max_task_model_calls.value = "128";
  form.elements.max_task_tokens.value = "55000";
  assert.equal(settingsPatch(form).agent.max_task_tokens, 55000);
  assert.equal(settingsPatch(form).agent.max_task_model_calls, 128);
  assert.equal(settingsPatch(form).agent.max_turns, 0);
  form.elements.max_turns.value = "512";
  form.elements.max_task_model_calls.value = "0";
  form.elements.max_task_tokens.value = "0";
  const saved = settingsPatch(form).agent;
  assert.equal(saved.max_turns, 512);
  assert.equal(saved.max_task_model_calls, 0);
  assert.equal(saved.max_task_tokens, 0);
});

test("recovery retries retain zero and configured counts in the settings form patch", () => {
  const form = fixture();
  for (const count of [0, 3, 100]) {
    form.elements.recovery_retries.value = String(count);
    assert.equal(settingsPatch(form).agent.recovery_retries, count);
  }
  delete form.elements.recovery_retries;
  assert.equal(settingsPatch(form).agent.recovery_retries, 10);
});

test("Agent model timeout is sent in seconds and the related controls are adjacent", async () => {
  const form = fixture();
  form.elements.model_request_timeout_seconds.value = "900";
  assert.equal(settingsPatch(form).agent.model_request_timeout_seconds, 900);
  const { readFile } = await import("node:fs/promises");
  const page = await readFile(new URL("../app/web/index.html", import.meta.url), "utf8");
  const agent = page.match(/<section [^>]*data-settings-panel="agent"[^>]*>([\s\S]*?)<\/section>/)[1];
  const fields = Array.from(agent.matchAll(/<(?:input|select|textarea) [^>]*\bname="([^"]+)"/g), match => match[1]);
  assert.equal(fields[fields.indexOf("max_parallel_tools") + 1], "max_parallel_subagents");
  assert.equal(fields[fields.indexOf("model_request_timeout_seconds") + 1], "recovery_retries");
});

test("multiline proxy bypass rules save as a comma-separated list without newline characters", () => {
  const form = fixture();
  form.elements.proxy_kind.value = "none";
  form.elements.proxy_bypass.value = " localhost\r\n\n *.internal, example.com \r 127.0.0.1\n";
  assert.equal(settingsPatch(form).transport.proxy.bypass, "localhost,*.internal,example.com,127.0.0.1");
  form.elements.proxy_bypass.value = " \n,\r\n ";
  assert.equal(settingsPatch(form).transport.proxy.bypass, "");
});

test("background compaction follows the opt-in checkbox", () => {
  const form = fixture();
  for (const enabled of [false, true]) {
    form.elements.async_compaction.checked = enabled;
    assert.equal(settingsPatch(form).agent.async_compaction, enabled);
  }
});

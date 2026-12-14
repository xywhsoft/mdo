import { uiMessage } from "../../i18n.js";
import { api } from "../../api/client.js";
import { targetState, subscribeTarget } from "../../api/target.js";
import { openLayer } from "../../components/layers.js";
import { element, errorMessage } from "../../utils/dom.js";
import { directoryManifest, directoryPath, readDirectoryEntry, saveDirectory } from "./directory-documents.js";
import { parseMcpEnv } from "./mcp-import.js";
import { mcpConnectionDraft, parseMcpConnectionImport, protocolRevisions } from "./mcp-quick-config.js";

const label = (key, fallback, args = {}) => uiMessage(`mcpQuick.${key}`, args, fallback);
const target = () => targetState().selected?.id || "local";
const canonicalName = name => String(name || "").normalize("NFC").trim().toLowerCase();

export function createMcpAdd({ onChange, onStore }) {
  let active;
  const close = () => active?.view.dispose();
  const unsubscribe = subscribeTarget(() => {
    if (active && target() !== active.target) close();
  });

  function open() {
    if (active?.busy) return;
    close();
    const state = { target: target(), busy: false };
    const view = openLayer({
      title: label("add", "添加 MCP"), icon: "globe", width: "40rem", height: "85%",
      beforeClose: () => !state.busy, onClosed: () => { if (active === state) active = null; }
    });
    state.view = view;
    active = state;
    view.element.classList.add("extension-authoring");
    const live = () => active === state && !view.signal.aborted && state.target === target();
    const options = { signal: view.signal };
    function assertCurrent() {
      if (!live()) throw new DOMException("MCP target changed", "AbortError");
    }
    const mode = element("select");
    for (const [value, text] of [
      ["url", label("pasteAddress", "粘贴地址")],
      ["json", label("pasteConfig", "粘贴或导入配置")],
      ["stdio", label("localProgram", "添加本地程序")],
      ["command", label("pasteCommand", "粘贴启动命令")]
    ]) mode.append(element("option", { text, attrs: { value } }));
    const form = element("div", { className: "extension-form" });
    const results = element("div", { className: "extension-form" });
    const status = element("p", { attrs: { role: "status", "aria-live": "polite" } });
    let entries = [];
    let getInput;
    function field(parent, text, attrs = {}, tag = "input") {
      const node = element(tag, { attrs: { autocomplete: "off", spellcheck: "false", ...attrs } });
      parent.append(element("label", { className: "extension-field" }, [element("span", { text }), node]));
      return node;
    }
    const modeRow = element("label", { className: "extension-field" }, [element("span", { text: label("method", "添加方式") }), mode]);
    const deviceName = targetState().selected?.name || uiMessage("devices.local", {}, "本机");
    const device = element("p", { className: "extension-help", text: label("device", "运行设备：{name}", { name: deviceName }) });
    view.body.append(device, modeRow, form, results, status);

    function button(text, action, primary = false) {
      const control = element("button", { text, className: primary ? "primary-button" : "secondary-button", attrs: { type: "button" } });
      control.addEventListener("click", () => void action());
      return control;
    }
    const submit = button(label("connect", "保存并连接"), submitDraft, true);
    const store = button(label("fromStore", "从商店安装"), () => { close(); onStore(); });
    const dismiss = button(uiMessage("context.close", {}, "关闭"), () => view.close());
    view.footer.append(store, submit, dismiss);

    function drawForm() {
      form.replaceChildren();
      if (mode.value === "command") {
        const line = field(form, label("pasteCommand", "粘贴启动命令"), { placeholder: "uvx example-mcp", maxlength: 16384 });
        getInput = () => parseMcpConnectionImport(line.value);
        return;
      }
      if (mode.value === "json") {
        const json = field(form, label("configuration", "MCP 配置（JSON、JSONC 或 Codex TOML）"), { rows: 8, maxlength: 131072 }, "textarea");
        const file = field(form, label("jsonFile", "选择配置文件"), { type: "file", accept: ".json,.jsonc,.toml,application/json" });
        file.addEventListener("change", async () => {
          const selected = file.files?.[0];
          if (!selected) return;
          try {
            if (selected.size > 131072) throw Error(label("importSize", "单次导入的配置最多 128 KiB。"));
            const text = await selected.text();
            if (live() && mode.value === "json" && json.isConnected) { json.value = text; resetReview(); }
          } catch (error) { if (live()) status.textContent = errorMessage(error); }
        });
        const advanced = element("details", {}, [element("summary", { text: label("importBindings", "导入变量和环境文件") })]);
        const vars = field(advanced, label("importVars", "变量值（JSON 对象，按变量名称填写）"), { type: "password" });
        const env = field(advanced, label("envFile", "为单个 envFile 配置选择 .env 文件"), { type: "file" });
        form.append(advanced);
        getInput = async () => {
          const inputs = parseMcpConnectionImport(json.value);
          const variables = vars.value.trim() ? JSON.parse(vars.value) : {};
          if (!variables || typeof variables !== "object" || Array.isArray(variables) ||
              Object.values(variables).some(value => typeof value !== "string"))
            throw Error(label("importVars", "变量值（JSON 对象，按变量名称填写）"));
          let envFile;
          const file = env.files?.[0];
          if (file) {
            if (file.size > 131072 || inputs.length !== 1 || !inputs[0].source?.envFile)
              throw Error(label("envFile", "为单个 envFile 配置选择 .env 文件"));
            envFile = parseMcpEnv(await file.text());
          }
          return inputs.map(entry => ({ ...entry, variables, envFile }));
        };
        return;
      }
      const name = field(form, label("name", "名称（选填）"), { maxlength: 128 });
      const http = mode.value === "url";
      const address = http ? field(form, label("address", "MCP 地址"), { maxlength: 4096, placeholder: "https://example.com/mcp", inputmode: "url" }) :
        field(form, label("program", "可执行程序"), { maxlength: 4096, placeholder: "uvx" });
      const advanced = element("details", {}, [element("summary", { text: label("advanced", "高级设置") })]);
      const args = http ? null : field(form, label("arguments", "参数（每行一个，路径中的空格保留）"), { rows: 3 }, "textarea");
      const cwd = http ? null : field(advanced, label("workingDirectory", "工作目录"), { maxlength: 4096 });
      const protocol = http ? field(advanced, label("connectionType", "连接方式"), {}, "select") : null;
      if (http) for (const [value, text] of [["", label("auto", "自动识别")], ["http", "Streamable HTTP"], ["sse", "SSE"]])
        protocol.append(element("option", { text, attrs: { value } }));
      const revision = field(advanced, label("revision", "MCP 协议版本"), {}, "select");
      for (const value of protocolRevisions)
        revision.append(element("option", { text: value === "auto" ? label("auto", "自动识别") : value, attrs: { value } }));
      const startup = field(advanced, label("startup", "启动超时（秒）"), { type: "number", min: "0.1", max: "300", step: "0.1", placeholder: "60" });
      const timeout = field(advanced, label("toolTimeout", "工具调用超时（秒）"), { type: "number", min: "0.1", max: "600", step: "0.1", placeholder: "120" });
      const lan = http ? field(advanced, label("lanOptIn", "允许内网明文 HTTP（仅私有 IPv4，不发送凭据，请确保网络可信）"), { type: "checkbox" }) : null;
      const token = http ? field(advanced, label("bearerToken", "API Key（Bearer）"), { type: "password", maxlength: 4096 }) : null;
      const vars = field(advanced, http ? label("headers", "请求头（JSON 对象）") : label("environment", "环境变量（JSON 对象）"), { rows: 3, maxlength: 65536 }, "textarea");
      form.append(advanced);
      getInput = () => {
        let pairs = vars.value.trim() ? JSON.parse(vars.value) : undefined;
        if (http && token.value.trim()) {
          if (pairs !== undefined && (!pairs || typeof pairs !== "object" || Array.isArray(pairs)))
            throw Error(label("objectRequired", "请填写 JSON 对象。"));
          if (Object.keys(pairs || {}).some(key => key.toLowerCase() === "authorization"))
            throw Error(label("duplicateAuthorization", "API Key 和自定义 Authorization 请求头只填写一处。"));
          const key = token.value.trim();
          pairs = { ...pairs, Authorization: /^Bearer\s/i.test(key) ? key : `Bearer ${key}` };
        }
        const source = http ? { url: address.value, headers: pairs } : {
          command: address.value, args: args.value.replaceAll("\r\n", "\n").split("\n").filter(line => line !== ""),
          cwd: cwd.value || undefined, env: pairs
        };
        if (http && protocol.value) source.type = protocol.value;
        if (revision.value && revision.value !== "auto") source.protocolVersion = revision.value;
        if (startup.value) source.startup_timeout_sec = Number(startup.value);
        if (timeout.value) source.tool_timeout_sec = Number(timeout.value);
        return [{ name: name.value, source, allowLan: lan?.checked }];
      };
    }

    function resetReview() {
      entries = [];
      results.replaceChildren();
      status.textContent = "";
      submit.textContent = ["json", "command"].includes(mode.value) ? label("review", "检查配置") : label("connect", "保存并连接");
      submit.disabled = false;
    }
    form.addEventListener("input", resetReview);
    mode.addEventListener("change", () => { drawForm(); resetReview(); });
    mode.value = "url";
    drawForm();

    function showResults() {
      results.replaceChildren();
      for (const entry of entries) {
        const message = entry.error || (entry.saved ? label("queued", "已保存，正在后台连接") :
          entry.transport === "stdio" ? label("stdioReview", "将在运行设备启动本地程序") : label("remoteReview", "将连接到 MCP 服务地址"));
        const row = element("div", { className: "extension-field" });
        const choice = element("input", { attrs: { type: "checkbox", "aria-label": entry.name } });
        choice.checked = entry.selected;
        choice.disabled = state.busy || !entry.template || entry.saved || entry.conflict;
        choice.addEventListener("change", () => { entry.selected = choice.checked; });
        row.append(element("label", { className: "extension-check" }, [choice, element("span", { text: entry.name || label("unnamed", "未命名服务") })]),
          element("small", { text: message }));
        if (entry.template && !entry.saved && !entry.conflict) {
          // Show destination or executable before authorizing. Avoid showing URL query and secrets.
          const destination = entry.transport === "stdio" ? entry.values.program : new URL(entry.values.endpoint).origin;
          const cfg = entry.template.variants[0].config;
          row.append(element("small", { text: destination }),
            element("small", { text: label("preview", "{transport} · 启动 {start} 秒 · 调用 {call} 秒", {
              transport: entry.transport + (cfg.protocol_version === "auto" ? "" : " · " + cfg.protocol_version), start: cfg.startup_timeout_ms / 1000, call: cfg.request_timeout_ms / 1000 }) }));
          if (entry.transport === "stdio" && cfg.transport.arguments.length)
            row.append(element("small", { text: label("argumentsCount", "启动参数共 {count} 项，请核对原始命令后再保存。", { count: cfg.transport.arguments.length }) }));
        }
        results.append(row);
      }
    }

    async function review() {
      const inputs = await getInput();
      assertCurrent();
      const catalog = (await api.get("/mcp/templates", options)).data.items;
      assertCurrent();
      const names = new Set(catalog.map(item => canonicalName(item.name)));
      const endpoints = new Set();
      const connections = (await api.get("/mcp/connections", options)).data;
      assertCurrent();
      for (const connection of connections)
        if (connection.values?.endpoint && !connection.project_id) endpoints.add(connection.values.endpoint);
      entries = inputs.map(({ name, source, variables, envFile, allowLan }) => {
        const seed = directoryManifest("mcp", "mcp");
        const id = seed.id.replace("mcp:local.", "connection-");
        try {
          const draft = mcpConnectionDraft(name, source, id, variables, envFile, allowLan);
          const key = canonicalName(draft.name);
          const duplicate = names.has(key) || (draft.values.endpoint && endpoints.has(draft.values.endpoint));
          names.add(key);
          if (draft.values.endpoint) endpoints.add(draft.values.endpoint);
          const error = duplicate ? label("conflict", "已有同名服务或相同地址，已保留现有连接。") : "";
          return { ...draft, id, manifest: { ...seed, name: draft.name, alias: id }, error, conflict: !!duplicate, selected: !duplicate && source.disabled !== true && source.enabled !== false };
        } catch (error) {
          return { name, error: errorMessage(error) };
        }
      });
      showResults();
    }

    async function save(entry) {
      const content = JSON.stringify(entry.template, null, 2);
      try {
        if (!entry.directorySaved) {
          await saveDirectory("mcp", entry.id, entry.manifest, [{ path: "mcp.json", text: content }], "", options);
          entry.directorySaved = true;
        }
        assertCurrent();
        if (!entry.connectionSaved) {
          const payload = { id: entry.id, extension_id: entry.manifest.id, variant: "default", name: entry.name,
            expected_revision: "", enabled: true, values: entry.values, secrets: entry.secrets };
          const preview = (await api.post("/mcp/connections", { ...payload, action: "preview" }, options)).data;
          assertCurrent();
          if (preview.target_changed) throw Error(label("changed", "连接目标已改变，请打开服务配置重新确认。"));
          await api.post("/mcp/connections", { ...payload, action: "save", approval_digest: preview.approval_digest }, options);
          entry.connectionSaved = true;
          entry.secrets = {};
        }
        assertCurrent();
        const directory = await readDirectoryEntry("mcp", entry.id, options);
        assertCurrent();
        if (directory?.manifest?.id !== entry.manifest.id || directory.content !== content)
          throw Error(label("changed", "连接目标已改变，请打开服务配置重新确认。"));
        if (!directory.enabled)
          await api.post(`${directoryPath("mcp", entry.id)}/enabled`, { enabled: true, expected_revision: directory.revision }, options);
        entry.saved = true;
      } catch (error) {
        assertCurrent();
        // A lost acknowledgement can leave either stage committed. Re-read the
        // exact identity before offering to retry, without replacing anything.
        if (!entry.directorySaved) {
          const directory = await readDirectoryEntry("mcp", entry.id, options).catch(() => null);
          entry.directorySaved = directory?.manifest?.id === entry.manifest.id && directory?.content === content;
        } else {
          const connection = (await api.get(`/mcp/connections/${entry.id}`, options).catch(() => null))?.data;
          entry.connectionSaved = connection?.extension_id === entry.manifest.id && connection.enabled === true;
          entry.saved = entry.connectionSaved && connection.extension?.enabled === true;
        }
        assertCurrent();
        if (!entry.saved) throw error;
      }
      entry.error = "";
      entry.selected = false;
      entry.secrets = {};
    }

    async function submitDraft() {
      if (state.busy || !live()) return;
      state.busy = true;
      mode.disabled = store.disabled = dismiss.disabled = submit.disabled = true;
      form.querySelectorAll("input, textarea, select").forEach(node => { node.disabled = true; });
      status.textContent = label("working", "正在处理…");
      try {
        if (!entries.length) {
          await review();
          if (["json", "command"].includes(mode.value)) { status.textContent = ""; return; }
        }
        const selected = entries.filter(entry => entry.selected && !entry.saved);
        for (const entry of selected) {
          assertCurrent();
          try { await save(entry); }
          catch (error) {
            if (!live()) return;
            entry.error = errorMessage(error);
          }
        }
        if (entries.some(entry => entry.directorySaved || entry.saved)) onChange();
        const saved = selected.filter(entry => entry.saved).length;
        status.textContent = selected.length ? label("result", "已保存 {saved} 项，需处理 {failed} 项。", { saved, failed: selected.length - saved }) : "";
        if (mode.value !== "json" && saved) close();
      } catch (error) {
        if (live()) status.textContent = errorMessage(error);
      } finally {
        state.busy = false;
        if (live()) {
          mode.disabled = store.disabled = dismiss.disabled = false;
          form.querySelectorAll("input, textarea, select").forEach(node => { node.disabled = false; });
          submit.textContent = entries.length ? label("connectSelection", "连接所选服务") :
            ["json", "command"].includes(mode.value) ? label("review", "检查配置") : label("connect", "保存并连接");
          submit.disabled = entries.length > 0 && !entries.some(entry => entry.template && !entry.saved && !entry.conflict);
          if (entries.length) showResults();
        }
      }
    }
  }
  return { open, hasPendingChanges: () => Boolean(active), destroy() { close(); unsubscribe(); } };
}

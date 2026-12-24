import { currentLocale, t as uiErrorText, setUiText as writeUiText, t as uiText, uiMessage, subscribeLocale, t } from "../../i18n.js";

import { mountIcons } from "../../components/icons.js";
import { api, ApiError } from "../../api/client.js";
import { loadModels } from "../../state/catalogs.js";
import { clear, element, errorMessage, isImeKey, toast } from "../../utils/dom.js";

import { providerPresets, presetVariant, presetProvider } from "./provider-presets.js";
import { normalizeMedia, outputLimit, outputPolicy } from "./model-policy.js";
import { recommendedOutputBudget } from "./model-parameters.js";
import { sameModelConfig } from "./model-config-state.js";
import { createModelHeadersEditor } from "./model-headers.js";
import { createModelProxyEditor } from "./model-proxy-editor.js";

const protocols = [
  ["openai-chat-completions", "Chat Completions", "chat_completions"],
  ["openai-responses", "Responses", "responses"],
  ["anthropic-messages", "Anthropic Messages", "anthropic_messages"],
];
const capabilities = [
  ["text-input", "文本输入"], ["tool-result-input", "工具结果"],
  ["text-output", "文本输出"], ["json-output", "JSON 输出"],
  ["tool-call-output", "工具调用"], ["reasoning-output", "思考输出"],
  ["streaming", "流式输出"], ["reasoning-control", "思考强度"],
  ["parallel-tool-calls", "并行工具"], ["max-completion-tokens", "max_completion_tokens"],
  ["developer-role", "Developer 角色"], ["reasoning-replay", "回传 reasoning_content（Chat）"],
];
const efforts = ["default", "none", "minimal", "low", "medium", "high", "xhigh", "max"];
const clone = (value) => structuredClone(value);

// Translate by stable form names and option values, never by display copy.
// The latter changes with the locale and makes new fields easy to miss.
const fieldKeys = Object.freeze({
  id: "modelConfig.id", name: "modelConfig.name",
  chat_completions: "modelConfig.chatUrl",
  responses: "modelConfig.responsesUrl",
  anthropic_messages: "modelConfig.anthropicUrl",
  secret_ref: "modelConfig.secretRef", timeout_ms: "modelConfig.timeout",
  verify_peer: "modelConfig.verifyTls", provider: "modelConfig.provider",
  wire_model: "modelConfig.wireModel",
  default_protocol: "modelConfig.defaultProtocol",
  default_reasoning_effort: "modelConfig.defaultEffort",
  billable: "modelConfig.billable", protocol: "modelConfig.protocols",
  capability: "modelConfig.capabilities", effort: "modelConfig.efforts",
  attachment: "modelConfig.inputSupport", output_budget_mode:"modelParameters.budgetMode", output_budget_tokens:"modelParameters.budget", window_mode: "modelConfig.windowMode",
  context_tokens: "modelConfig.contextTokens",
  max_input_tokens: "modelConfig.maxInputTokens",
  max_output_tokens: "modelConfig.maxOutputTokens",
  output_reserve_tokens: "modelConfig.outputReserveTokens",
  summary_tokens: "modelConfig.summaryTokens",
});
const optionKeys = Object.freeze({
  "shared-context": "modelConfig.sharedContext",
  "split-input-output": "modelConfig.splitWindow",
  "text-input": "modelConfig.textInput",
  "tool-result-input": "modelConfig.toolResultInput",
  "text-output": "modelConfig.textOutput",
  "json-output": "modelConfig.jsonOutput",
  "tool-call-output": "modelConfig.toolCallOutput",
  "reasoning-output": "modelConfig.reasoningOutput",
  "reasoning-control": "modelConfig.reasoningControl",
  streaming: "modelConfig.streaming",
  "parallel-tool-calls": "modelConfig.parallelTools",
  "max-completion-tokens": "modelConfig.maxCompletionTokens",
  "developer-role": "modelConfig.developerRole",
  "reasoning-replay": "modelConfig.reasoningReplay",
  "media-input": "modelConfig.mediaInput",
  recommended:"modelParameters.followRecommended",custom:"modelParameters.customBudget",legacy:"modelParameters.legacyBudgetMode",
  image: "modelConfig.imageUnderstanding", audio: "modelConfig.audio",
  file: "modelConfig.file",
  default: "reasoning.default", none: "settings.reasoningNone", minimal: "settings.reasoningMinimal",
  low: "settings.reasoningLow", medium: "settings.reasoningMedium",
  high: "settings.reasoningHigh", xhigh: "settings.reasoningXhigh",
  max: "settings.reasoningMax",
});

function copy(tag, key, fallback, params = {}, options = {}) {
  return element(tag, { ...options, text: uiMessage(key, params, fallback), attrs: {
    ...options.attrs, "data-model-copy-key": key,
    "data-model-copy-params": JSON.stringify(params),
    "data-model-copy-fallback": fallback,
  } });
}

function translateCopy(container) {
  for (const node of container.querySelectorAll("[data-model-copy-key]"))
    writeUiText(node, uiMessage(node.dataset.modelCopyKey,
      JSON.parse(node.dataset.modelCopyParams), node.dataset.modelCopyFallback));
  for (const node of container.querySelectorAll("[data-model-attr-key]"))
    node.setAttribute(node.dataset.modelAttrName,
      t(node.dataset.modelAttrKey, {}, node.dataset.modelAttrFallback));
}

function translatedAttribute(node, name, key, fallback) {
  node.setAttribute(name, t(key, {}, fallback));
  node.dataset.modelAttrName = name;
  node.dataset.modelAttrKey = key;
  node.dataset.modelAttrFallback = fallback;
  return node;
}

function input(label, name, value, options = {}) {
  const field = element("label", { className: "model-field" }, [
    fieldKeys[name] ? copy("span", fieldKeys[name], label) : element("span", { text: label }),
  ]);
  const control = element(options.kind === "select" ? "select" : "input", {
    attrs: { name, type: options.type || "text", required: options.required ? "" : null,
      min: options.min, max: options.max, maxLength: options.maxLength,
      pattern: options.pattern,
      readOnly: options.readOnly ? "" : null, placeholder: options.placeholder },
  });
  if (options.kind === "select") {
    for (const [key, text] of options.choices ?? []) {
      const optionKey = name === "default_reasoning_effort" || name === "window_mode" || name === "output_budget_mode"
        ? optionKeys[key] : null;
      control.append(optionKey
        ? copy("option", optionKey, text, {}, { attrs: { value: key } })
        : element("option", { text, attrs: { value: key } }));
    }
  }
  if (options.type === "checkbox") control.checked = Boolean(value);
  else control.value = value ?? "";
  field.append(control);
  return field;
}

function checks(title, name, values, choices) {
  const group = element("fieldset", { className: "model-checks" });
  group.append(fieldKeys[name] ? copy("legend", fieldKeys[name], title)
    : element("legend", { text: title }));
  for (const [key, label] of choices) {
    const line = element("label");
    const box = element("input", { attrs: { type: "checkbox", name, value: key } });
    box.checked = values?.includes(key) ?? false;
    line.append(box, optionKeys[key] ? copy("span", optionKeys[key], label)
      : element("span", { text: label }));
    group.append(line);
  }
  return group;
}

function modelIcon(name, className = "model-config-icon") {
  return element("span", { className, attrs: { "data-icon": name, "aria-hidden": "true" } });
}

function formSection(key, title, fields, className = "") {
  return element("section", { className: `model-section ${className}`.trim() }, [
    copy("h4", key, title), element("div", { className: "model-form-grid" }, fields),
  ]);
}

function infoValue(key, label, value) {
  return element("div", { className: "model-info-value" }, [
    copy("dt", key, label), element("dd", { text: value || "—" }),
  ]);
}

function formHeader(form, item, isModel) {
  const title = item.name ? element("h3", { text: item.name }) : copy("h3",
    isModel ? "modelConfig.newModel" : "modelConfig.newProvider",
    isModel ? uiText("modelConfig.newModel", {}, "新增模型") : uiText("ui.modelConfigAdvanced.addProvider", {}, "新增 供应商"));
  const note = item.builtin ? copy("p",
    isModel ? "modelConfig.builtinModelNote" : "modelConfig.builtinProviderNote",
    isModel ? uiText("modelConfig.builtinModelNote", {}, "此模型由在线服务提供，能力与可用范围以账号权益为准。") : uiText("ui.modelConfigAdvanced.builtInProvidersAreSuppliedByMdoAndCannot", {}, "内置 供应商 由 mdo 提供，配置不可更改。"))
    : copy("p", isModel ? "modelConfig.providerNote" : "modelConfig.secretNote",
      isModel ? uiText("ui.modelConfigAdvanced.modelsReferenceProvidersEachProtocolNeedsAMatchingProvider", {}, "模型引用 供应商；协议必须有对应的 供应商 URL。")
        : uiText("modelConfig.secretNote", {}, "使用凭据引用，不在页面或配置中保存 API Key 明文。"));
  form.append(element("header", { className: "model-editor-heading" }, [
    modelIcon(isModel ? "brain" : "code", "icon model-editor-icon"),
    element("div", {}, [title, note]),
  ]));
}

function selected(form, name) {
  return [...form.querySelectorAll(`input[name="${name}"]:checked`)]
    .map((control) => control.value);
}

function providerDefault() {
  return { id: "", name: "", builtin: false, editable: true,
    removable: true, verify_peer: true, timeout_ms: 120000,
    endpoints: { chat_completions: "" }, credential: { secret_ref: "" } };
}

function modelDefault(provider) {
  const protocol = protocols.find(([, , endpoint]) => provider?.endpoints?.[endpoint])?.[0]
    || "openai-chat-completions";
  return { id: "", name: "", provider: provider?.id || "", wire_model: "",
    builtin: false, free: false, editable: true, removable: true,
    protocols: [protocol], default_protocol: protocol,
    capabilities: ["text-input", "tool-result-input", "text-output",
      "tool-call-output", "streaming"],
    window: { mode: "shared-context", context_tokens: 128000,
      max_input_tokens: 112000, max_output_tokens: 16000,
      output_reserve_tokens: 8000, summary_tokens: 4000 },
    reasoning_efforts: ["none", "low", "medium", "high"],
    default_reasoning_effort: "medium", attachments: [] };
}

export function createAdvancedModelConfigPanel(container, options = {}) {
  let config = null;
  let etag = "";
  let kind = options.kind || "provider";
  let selectedId = options.id || "";
  let reading = false;
  let writing = false;
  let readGeneration = 0;
  let dirty = false;
  let editVersion = 0;
  const rebaseForm = new WeakMap();
  const proxyEditors = new WeakMap();
  const headerEditors = new WeakMap();

  function updateBusyState() {
    if (reading || writing) container.setAttribute("aria-busy", "true");
    else container.removeAttribute("aria-busy");
  }

  function renderReadState(cause = null, keepForm = false) {
    if (keepForm) container.querySelector("[data-model-read-status]")?.remove();
    else clear(container);
    const notice = element("div", { className: cause ? "resource-error" : "empty-state",
      attrs: { role: cause ? "alert" : "status", "data-model-read-status": "" } }, [cause
      ? element("p", { text: errorMessage(cause) })
      : copy("p", "resource.loading", uiText("resource.loading", {}, "正在读取…"))]);
    if (cause) {
      const retry = copy("button", "resource.retryLoad", uiText("resource.retryLoad", {}, "重新读取"), {},
        { className: "secondary-button", attrs: { type: "button" } });
      retry.addEventListener("click", async () => {
        if (reading || writing || !allowChange()) return;
        const applied = await load();
        if (applied && container.isConnected && container.getClientRects().length &&
            globalThis.document.activeElement === globalThis.document.body)
          container.querySelector("button")?.focus({ preventScroll: true });
      });
      notice.append(retry);
    }
    container.prepend(notice);
  }

  async function load(preferredKind = kind, preferredId = selectedId) {
    if (reading || writing) return false;
    const formAtRead = container.querySelector(".model-config-form");
    const versionAtRead = editVersion;
    const focusAtRead = globalThis.document.activeElement;
    const generation = ++readGeneration;
    reading = true;
    container.querySelector("[data-model-read-status]")?.remove();
    updateBusyState();
    if (!config) renderReadState();
    try {
      const response = await api.get("/models/config");
      // Save may start while this independent GET is pending. Its acknowledged
      // patch/ETag becomes the baseline; an older read cannot replace it.
      if (generation !== readGeneration) return false;
      // A refresh is not permission to discard later edits or a newly selected
      // editor. Retain its nodes, values, selection and original config/ETag.
      if (versionAtRead !== editVersion ||
          formAtRead !== container.querySelector(".model-config-form") ||
          (formAtRead?.contains(globalThis.document.activeElement) &&
            globalThis.document.activeElement !== focusAtRead)) {
        container.prepend(copy("p", "modelConfig.refreshKept",
          uiText("modelConfig.refreshKept", {}, "刷新期间的新输入已保留；保存或放弃修改后可再次刷新。"), {}, {
            className: "model-config-status", attrs: {
              role: "status", "data-model-read-status": "",
            },
          }));
        return false;
      }
      config = response.data;
      etag = response.etag;
      kind = preferredKind;
      selectedId = preferredId;
      if (selectedId && !collection().some((item) => item.id === selectedId))
        selectedId = "";
      if (!selectedId) selectedId = kind === "model" ? config.default_model :
        config.providers[0]?.id ?? "";
      dirty = false;
      render();
      return true;
    } catch (cause) {
      if (generation !== readGeneration) return false;
      renderReadState(cause, Boolean(config));
      return false;
    } finally {
      reading = false;
      updateBusyState();
    }
  }

  function collection() { return kind === "model" ? config.items : config.providers; }
  function current() { return collection().find((item) => item.id === selectedId) ?? null; }
  function allowChange() {
    if (!dirty) return true;
    toast(t("modelConfig.unsaved", {}, "当前表单有未保存的修改，请先保存或放弃。"), "error");
    return false;
  }

  async function transact(next, messageKey, messageFallback,
    focusKind = kind, focusId = selectedId, editableWhileSaving = false) {
    if (writing || !config || config.runtime_override) return;
    const form = container.querySelector(".model-config-form");
    const versionAtSave = editVersion;
    const focusAtSave = globalThis.document.activeElement;
    // Keep fields usable during Save, but serialize resource actions. Identity
    // stays fixed until creation is acknowledged so a later Save updates it.
    const locked = [...container.querySelectorAll(editableWhileSaving
      ? "button" : "button, input, select")].map((node) => ({
        node, disabled: node.disabled,
      }));
    const identity = form?.querySelector('input[name="id"]');
    const identityReadOnly = identity?.readOnly;
    for (const { node } of locked) node.disabled = true;
    if (identity) identity.readOnly = true;
    writing = true;
    ++readGeneration;
    updateBusyState();
    let committed = false;
    try {
      const patch = { default_model: next.default_model,
        providers: next.providers, items: next.items };
      const body = { schema_version: 1, patch };
      await api.post("/settings/models/preview", body);
      const latest = await api.get("/models/config");
      if (!sameModelConfig(config, latest.data)) throw new ApiError(uiErrorText("error.detail.modelSettingsChanged", {}, "Model settings changed"), { status: 412 });
      etag = latest.etag;
      const saved = await api.put("/settings/models", body, { ifMatch: etag });
      committed = true;
      // The acknowledged patch and revision are already a valid baseline even
      // if its follow-up read fails. Do not turn that failure into a failed Save.
      config = next;
      etag = saved.etag;
      let readError = null;
      try {
        const response = await api.get("/models/config");
        // Rebase on this acknowledged write, not another client's newer edit.
        // A later Save must still hit the server's revision precondition.
        if (response.etag === saved.etag) config = response.data;
      } catch (cause) { readError = cause; }
      await loadModels();
      const keepForm = editableWhileSaving && versionAtSave !== editVersion &&
        form === container.querySelector(".model-config-form");
      const focused = globalThis.document.activeElement;
      const keepFocus = form?.contains(focused) && focused.matches("input, select");
      const selection = keepFocus && typeof focused.selectionStart === "number"
        ? [focused.selectionStart, focused.selectionEnd, focused.selectionDirection] : null;
      kind = focusKind;
      selectedId = focusId;
      if (!collection().some((item) => item.id === selectedId))
        selectedId = kind === "model" ? config.default_model : config.providers[0]?.id ?? "";
      dirty = keepForm;
      if (keepForm) rebaseForm.get(form)?.();
      render(keepForm ? form : null);
      if (keepFocus && container.isConnected && container.getClientRects().length) {
        const target = keepForm ? focused :
          [...container.querySelectorAll(".model-config-form input, .model-config-form select")]
            .find((node) => node.name === focused.name && node.type === focused.type &&
              (node.type !== "checkbox" || node.value === focused.value));
        target?.focus({ preventScroll: true });
        if (selection) target?.setSelectionRange(...selection);
      } else if (container.isConnected && container.getClientRects().length &&
          globalThis.document.activeElement === globalThis.document.body) {
        container.querySelector('.model-config-item[aria-current="true"]')?.focus();
      }
      if (keepForm) container.prepend(copy("p", "modelConfig.savedKept",
        uiText("modelConfig.savedKept", {}, "本次保存已完成；后续输入仍未保存。"), {}, {
          className: "model-config-status", attrs: { role: "status" },
        }));
      if (readError) renderReadState(readError, true);
      options.onSaved?.();
      toast(t(messageKey, {}, messageFallback));
    } catch (cause) {
      toast(cause?.status === 412 ? t("modelConfig.conflictKept", {},
        "配置已在其他位置更新，当前输入已保留。放弃修改并刷新后可重新编辑。")
        : errorMessage(cause), "error");
    } finally {
      writing = false;
      for (const { node, disabled } of locked) node.disabled = disabled;
      if (identity && !committed) identity.readOnly = identityReadOnly;
      updateBusyState();
      if (!committed && focusAtSave?.isConnected && container.getClientRects().length &&
          globalThis.document.activeElement === globalThis.document.body)
        focusAtSave.focus({ preventScroll: true });
    }
  }

  function renderProvider(form, item) {
    formHeader(form, item, false);
    if (item.builtin) {
      form.append(element("section", { className: "model-section" }, [
        copy("h4", "modelConfig.endpoints", uiText("modelConfig.endpoints", {}, "协议接口")),
        element("div", { className: "model-summary-chips" }, protocols
          .filter(([, , endpoint]) => item.endpoints?.[endpoint])
          .map(([, label]) => element("span", { text: label }))),
        element("dl", { className: "model-info-grid" }, [
          infoValue("modelConfig.id", uiMessage("memory.id", {}, "标识"), item.id),
          infoValue("modelConfig.timeout", uiMessage("modelConfig.timeout", {}, "超时（毫秒）"), String(item.timeout_ms)),
        ]),
      ]));
      return;
    }
    form.append(formSection("modelConfig.basicInfo", uiMessage("modelConfig.basicInfo", {}, "基本信息"), [
      input(uiText("schedule.label", {}, "名称"), "name", item.name, { required: true, maxLength: 256 }),
      input(uiText("memory.id", {}, "标识"), "id", item.id, { required: true, readOnly: Boolean(selectedId), maxLength: 128,
        pattern: "[A-Za-z0-9_-][A-Za-z0-9._-]*" }),
    ]), formSection("modelConfig.endpoints", uiMessage("modelConfig.endpoints", {}, "协议接口"), [
      input("Chat Completions URL", "chat_completions", item.endpoints?.chat_completions || "", { maxLength: 2048, placeholder: "https://api.example.com/v1/chat/completions" }),
      input("Responses URL", "responses", item.endpoints?.responses || "", { maxLength: 2048, placeholder: "https://api.example.com/v1/responses" }),
      input("Anthropic Messages URL", "anthropic_messages", item.endpoints?.anthropic_messages || "", { maxLength: 2048, placeholder: "https://api.example.com/v1/messages" }),
    ], "model-section-wide"), formSection("modelConfig.connection", uiMessage("modelConfig.connection", {}, "连接设置"), [
      input(uiText("modelConfig.secretRef", {}, "凭据引用"), "secret_ref", item.credential?.secret_ref || "",
        { placeholder: "env:MY_MODEL_API_KEY", maxLength: 2048 }),
      input(uiText("modelConfig.timeout", {}, "超时（毫秒）"), "timeout_ms", item.timeout_ms,
        { type: "number", required: true, min: 1, max: 600000 }),
      input(uiText("modelConfig.verifyTls", {}, "验证 TLS 证书"), "verify_peer", item.verify_peer, { type: "checkbox" }),
    ]));
    const proxy = createModelProxyEditor(item.proxy);
    proxyEditors.set(form, proxy); form.append(proxy.element);
    const preset = providerPresets.find((entry) => entry.id === item.template_id);
    const variant = presetVariant(item.template_id, item.template_variant);
    const headers = createModelHeadersEditor(item,{defaults:preset && variant?.base ? presetProvider(preset,variant) : {}});
    headerEditors.set(form,headers); form.append(headers.element);
    if (preset && variant?.base) {
      const reset = copy("button", "modelSetup.restoreTemplate", uiText("modelSetup.restoreTemplate", {}, "恢复模板连接参数"), {},
        { className: "secondary-button", attrs: { type: "button" } });
      reset.addEventListener("click", () => {
        const defaults = presetProvider(preset, variant);
        for (const name of ["chat_completions", "responses", "anthropic_messages"])
          form.elements[name].value = defaults.endpoints[name] || "";
        headers.reset(defaults);
        form.elements.verify_peer.checked = true;
        form.elements.timeout_ms.value = defaults.timeout_ms;
        form.dispatchEvent(new Event("input", { bubbles: true }));
      });
      form.append(element("section", { className: "model-section" }, [reset]));
    }
  }

  function renderModel(form, item) {
    item = normalizeMedia(item);
    formHeader(form, item, true);
    if (item.builtin) {
      const provider = config.providers.find((entry) => entry.id === item.provider);
      form.append(element("section", { className: "model-section" }, [
        copy("h4", "modelConfig.basicInfo", uiText("modelConfig.basicInfo", {}, "基本信息")),
        element("dl", { className: "model-info-grid" }, [
          infoValue("modelConfig.provider", uiMessage("modelConfig.provider", {}, "供应商"), provider?.name || item.provider),
          infoValue("modelConfig.wireModel", uiMessage("modelConfig.wireModel", {}, "API 模型名"), item.wire_model),
          infoValue("modelConfig.contextTokens", uiMessage("modelConfig.contextTokens", {}, "上下文 token"), item.window.context_tokens.toLocaleString(currentLocale())),
          infoValue("modelConfig.maxOutputTokens", uiMessage("modelConfig.maxOutputTokens", {}, "最大输出 token"), item.window.max_output_tokens.toLocaleString(currentLocale())),
        ]),
        copy("h4", "modelConfig.protocols", uiText("modelConfig.protocols", {}, "支持的协议")),
        element("div", { className: "model-summary-chips" }, protocols
          .filter(([key]) => item.protocols.includes(key))
          .map(([, label]) => element("span", { text: label }))),
      ]));
      return;
    }
    form.append(formSection("modelConfig.basicInfo", uiMessage("modelConfig.basicInfo", {}, "基本信息"), [
      input(uiText("schedule.label", {}, "名称"), "name", item.name, { required: true, maxLength: 256 }),
      input(uiText("memory.id", {}, "标识"), "id", item.id, { required: true, readOnly: Boolean(selectedId), maxLength: 128,
        pattern: "[A-Za-z0-9_-][A-Za-z0-9._-]*" }),
      input(uiText("modelConfig.provider", {}, "供应商"), "provider", item.provider, { kind: "select", choices:
        config.providers.map((provider) => [provider.id, provider.name]) }),
      input(uiText("modelConfig.wireModel", {}, "API 模型名"), "wire_model", item.wire_model, { required: true, maxLength: 256 }),
    ]));
    const defaults = formSection("modelConfig.defaults", uiMessage("modelConfig.defaults", {}, "默认行为"), [
      input(uiText("modelConfig.defaultProtocol", {}, "默认协议"), "default_protocol", item.default_protocol,
        { kind: "select", choices: protocols.map(([key, label]) => [key, label]) }),
      input(uiText("modelConfig.defaultEffort", {}, "默认思考强度"), "default_reasoning_effort", item.default_reasoning_effort,
        { kind: "select", choices: efforts.map((value) => [value, value]) }),
      input(uiText("modelConfig.billable", {}, "计费模型"), "billable", !item.free, { type: "checkbox" }),
    ]);
    defaults.append(checks(uiText("modelConfig.protocols", {}, "支持的协议"), "protocol", item.protocols, protocols));
    form.append(defaults);
    const advanced = element("details", { className: "model-advanced" }, [
      copy("summary", "modelConfig.advanced", uiText("modelConfig.advanced", {}, "能力与上下文参数")),
      element("div", { className: "model-advanced-body" }, [
        checks(uiText("modelConfig.capabilities", {}, "能力"), "capability", item.capabilities, capabilities),
        checks(uiText("schedule.reasoning", {}, "思考强度"), "effort", item.reasoning_efforts,
          efforts.map((value) => [value, value])),
        checks(uiText("modelConfig.inputSupport", {}, "输入支持"), "attachment", item.attachments, [["image",uiText("modelConfig.imageUnderstanding",{},"图片理解")]]),
        input(uiText("modelParameters.budgetMode",{},"默认输出预算"),"output_budget_mode",outputPolicy(item).mode,{kind:"select",choices:[["recommended",uiText("modelParameters.followRecommended",{},"使用推荐预算")],["custom",uiText("modelParameters.customBudget",{},"自定义预算")],["legacy",uiText("modelParameters.legacyBudgetMode",{},"保留旧预算（来源未确认）")]]}),
        input(uiText("modelParameters.budget",{},"每次请求输出预算（tokens）"),"output_budget_tokens",outputPolicy(item).tokens,{type:"number",min:1,max:outputLimit(item),required:true}),
        element("div", { className: "model-form-grid" }, [
          input(uiText("modelConfig.windowMode", {}, "窗口模式"), "window_mode", item.window.mode,
            { kind: "select", choices: [["shared-context", uiText("modelConfig.sharedContext", {}, "共享上下文")],
              ["split-input-output", uiText("modelConfig.splitWindow", {}, "输入/输出分离")]] }),
          ...[["context_tokens", uiText("modelConfig.contextTokens", {}, "上下文 token")], ["max_input_tokens", uiText("modelConfig.maxInputTokens", {}, "最大输入 token")],
            ["max_output_tokens", uiText("modelConfig.maxOutputTokens", {}, "最大输出 token")], ["output_reserve_tokens", uiText("modelConfig.outputReserveTokens", {}, "输出预留 token")],
            ["summary_tokens", uiText("modelConfig.summaryTokens", {}, "摘要 token")]].map(([key, label]) =>
            input(label, key, key === "max_output_tokens" ? outputLimit(item) : item.window[key], { type: "number", required: true,
              min: key === "output_reserve_tokens" || key === "summary_tokens" ? 0 : 1 })),
        ]),
      ]),
    ]);
    form.append(advanced);
    const proxy = createModelProxyEditor(item.proxy, { allowProvider: true });
    proxyEditors.set(form, proxy); form.append(proxy.element);
    const providerSelect = form.elements.provider;
    const headers = createModelHeadersEditor(item,{model:true,
      provider:()=>config.providers.find(entry=>entry.id===providerSelect.value)});
    headerEditors.set(form,headers); form.append(headers.element);
    providerSelect.addEventListener("change",headers.refresh);
    const defaultProtocol = form.elements.default_protocol;
    const syncProtocols = () => {
      const provider = config.providers.find((entry) => entry.id === providerSelect.value);
      for (const [key, , endpoint] of protocols) {
        const allowed = Boolean(provider?.endpoints?.[endpoint]);
        const checkbox = form.querySelector(`input[name="protocol"][value="${key}"]`);
        checkbox.disabled = !allowed;
        if (!allowed) checkbox.checked = false;
        defaultProtocol.querySelector(`option[value="${key}"]`).disabled = !allowed;
      }
      const enabled = [...form.querySelectorAll('input[name="protocol"]:not(:disabled)')];
      if (enabled.length && !enabled.some((checkbox) => checkbox.checked))
        enabled[0].checked = true;
      if (defaultProtocol.selectedOptions[0]?.disabled)
        defaultProtocol.value = enabled.find((checkbox) => checkbox.checked)?.value || "";
    };
    const budgetMode=form.elements.output_budget_mode,budget=form.elements.output_budget_tokens;
    const syncBudget=()=>{budget.readOnly=budgetMode.value==="recommended";if(budget.readOnly){const record=clone(item.parameters||{fields:{}});record.fields||={};
      for(const key of ["context_tokens","max_output_tokens","window_mode"])record.fields[key]={value:key==="window_mode"?form.elements[key].value:Number(form.elements[key].value)};
      budget.value=recommendedOutputBudget(record,form.elements.default_reasoning_effort.value);}};
    for(const key of ["context_tokens","max_output_tokens","window_mode","default_reasoning_effort"])form.elements[key].addEventListener("change",syncBudget);
    budgetMode.addEventListener("change",syncBudget);budget.addEventListener("input",()=>{budgetMode.value="custom";budget.readOnly=false;});syncBudget();
    providerSelect.addEventListener("change", syncProtocols);
    syncProtocols();
  }

  function readProvider(form, old) {
    const data = new FormData(form);
    const endpoints = Object.fromEntries(["chat_completions", "responses", "anthropic_messages"]
      .map((name) => [name, String(data.get(name) || "").trim()])
      .filter(([, value]) => value));
    const secret = String(data.get("secret_ref") || "").trim();
    return { ...old, id: String(data.get("id") || "").trim(),
      name: String(data.get("name") || "").trim(), endpoints,
      credential: secret ? { secret_ref: secret } : undefined,
      proxy: proxyEditors.get(form).read(), ...headerEditors.get(form).read(),
      timeout_ms: Number(data.get("timeout_ms")),
      verify_peer: data.has("verify_peer") };
  }

  function readModel(form, old) {
    const data = new FormData(form);
    const window = { mode: data.get("window_mode") };
    for (const key of ["context_tokens", "max_input_tokens", "max_output_tokens",
      "output_reserve_tokens", "summary_tokens"]) window[key] = Number(data.get(key));
    const result = normalizeMedia({ ...old, id: String(data.get("id") || "").trim(),
      name: String(data.get("name") || "").trim(),
      output_budget:{mode:data.get("output_budget_mode"),tokens:Number(data.get("output_budget_tokens"))},
      provider: data.get("provider"), wire_model: String(data.get("wire_model") || "").trim(),
      proxy: proxyEditors.get(form).read(), ...headerEditors.get(form).read(),
      protocols: selected(form, "protocol"), default_protocol: data.get("default_protocol"),
      capabilities: selected(form, "capability"), window,
      reasoning_efforts: selected(form, "effort"),
      default_reasoning_effort: data.get("default_reasoning_effort"),
      attachments: selected(form, "attachment"), free: !data.has("billable") });
    if(old.parameters){result.parameters=clone(old.parameters);const fields=result.parameters.fields;
      const manual=(key,value)=>{fields[key]={value,source:"manual",checked_at:new Date().toISOString()};};
      for(const key of ["context_tokens","max_input_tokens","max_output_tokens","window_mode"])
        if(result.window[key] !== (key === "max_output_tokens" ? outputLimit(old) : old.window[key]))manual(key,result.window[key]);
      if(result.attachments.includes("image") !== normalizeMedia(old).attachments.includes("image")){
        const modalities=new Set(fields.input_modalities?.value||["text"]);
        if(result.attachments.includes("image"))modalities.add("image");else modalities.delete("image");manual("input_modalities",[...modalities]);
      }
    }
    return result;
  }

  function render(preservedForm = null) {
    if (!config) return;
    clear(container);
    const controls = element("div", { className: "model-config-controls" });
    const tabs = element("div", { className: "model-config-tabs" });
    for (const [value, key, label] of [
      ["model", "modelConfig.models", uiText("shell.model", {}, "模型")],
      ["provider", "modelConfig.providers", uiText("modelConfig.provider", {}, "供应商")],
    ]) {
      const button = copy("button", key, label, {}, { className: "secondary-button",
        attrs: { type: "button", "aria-pressed": kind === value } });
      button.addEventListener("click", () => {
        if (!allowChange()) return;
        kind = value; selectedId = collection()[0]?.id ?? ""; render();
        container.querySelector('.model-config-controls [aria-pressed="true"]')?.focus();
      });
      tabs.append(button);
    }
    const refresh = copy("button", "modelConfig.refresh", uiText("resource.refresh", {}, "刷新"), {},
      { className: "secondary-button", attrs: { type: "button" } });
    refresh.addEventListener("click", async () => {
      if (!allowChange()) return;
      const applied = await load();
      // A successful reload replaces the clicked button. Leave later user
      // focus alone if they moved to another part of the app meanwhile.
      if (applied && container.isConnected && container.getClientRects().length &&
          globalThis.document.activeElement === globalThis.document.body)
        container.querySelector('[data-model-copy-key="modelConfig.refresh"]')?.focus();
    });
    const add = copy("button", kind === "model" ? "modelConfig.newModel" :
      "modelConfig.newProvider", kind === "model" ? uiText("modelConfig.newModel", {}, "新增模型") : uiText("ui.modelConfigAdvanced.addProvider", {}, "新增 供应商"),
    {}, { className: "primary-button", attrs: { type: "button" } });
    add.disabled = config.runtime_override;
    add.addEventListener("click", () => {
      if (!allowChange()) return;
      selectedId = ""; render();
      container.querySelector('input[name="id"]')?.focus();
    });
    const defaultModel = config.items.find((item) => item.id === config.default_model);
    controls.append(tabs, copy("p", "modelConfig.status",
      uiText("ui.modelConfigAdvanced.defaultModelValue1", { value1: defaultModel?.name || config.default_model }, "默认模型：{value1}"),
      { model: defaultModel?.name || config.default_model },
      { className: "model-config-status" }),
      element("div", { className: "model-toolbar-actions" }, [refresh, add]));
    container.append(controls);
    if (config.runtime_override) container.append(copy("p", "modelConfig.runtimeOverride",
      uiText("modelConfig.runtimeOverride", {}, "当前配置含运行时覆盖；请移除启动覆盖后再用页面编辑模型。"),
      {}, { className: "resource-error" }));
    const layout = element("div", { className: "model-config-layout" });
    const list = translatedAttribute(element("div", { className: "model-config-list" }),
      "aria-label", kind === "model" ? "modelConfig.modelList" : "modelConfig.providerList",
      kind === "model" ? uiText("modelConfig.modelList", {}, "模型列表") : uiText("ui.modelConfigAdvanced.providers", {}, "供应商 列表"));
    list.append(element("div", { className: "model-list-heading" }, [
      copy("span", kind === "model" ? "modelConfig.models" : "modelConfig.providers",
        kind === "model" ? uiText("shell.model", {}, "模型") : uiText("modelConfig.provider", {}, "供应商")),
      element("span", { className: "model-list-count", text: collection().length }),
    ]));
    for (const item of collection()) {
      const badges = element("span", { className: "model-item-badges" }, [
        item.builtin ? copy("span", "modelConfig.builtinTag", uiText("modelConfig.builtinTag", {}, "内置")) : null,
        kind === "model" && item.id === config.default_model
          ? copy("span", "modelConfig.defaultTag", uiText("modelConfig.defaultTag", {}, "默认"), {}, { className: "model-default-badge" }) : null,
      ]);
      const providerName = kind === "model"
        ? config.providers.find((entry) => entry.id === item.provider)?.name || item.provider : item.id;
      const button = element("button", { className: "model-config-item",
        attrs: { type: "button", "aria-current": selectedId === item.id ? "true" : "false" } }, [
        modelIcon(kind === "model" ? "brain" : "code", "icon model-item-icon"),
        element("span", { className: "model-item-copy" }, [
          element("strong", { text: item.name || item.id }),
          element("small", { text: providerName }), badges,
        ]),
      ]);
      button.addEventListener("click", () => {
        if (!allowChange()) return;
        selectedId = item.id; render();
        container.querySelector('.model-config-item[aria-current="true"]')?.focus();
      });
      list.append(button);
    }
    if (preservedForm) {
      layout.append(list, preservedForm);
      container.append(layout);
      mountIcons(list);
      return;
    }
    let source = current();
    let item = clone(source ?? (kind === "model" ?
      modelDefault(config.providers.find((provider) => !provider.builtin) ||
        config.providers[0]) : providerDefault()));
    const form = element("form", { className: "model-config-form" });
    form.addEventListener("invalid", (event) => {
      for (let node=event.target; node; node=node.parentElement) if (node.tagName==="DETAILS") node.open=true;
    }, true);
    if (kind === "model") renderModel(form, item);
    else renderProvider(form, item);
    rebaseForm.set(form, () => {
      source = current();
      item = clone(source ?? item);
      proxyEditors.get(form)?.rebase(item.proxy);
      const id = form.querySelector('input[name="id"]');
      if (id) id.readOnly = Boolean(source);
      const title = form.querySelector("h3");
      if (source?.name && title) {
        writeUiText(title, source.name);
        for (const name of [...title.getAttributeNames()])
          if (name.startsWith("data-model-copy-")) title.removeAttribute(name);
      }
    });
    const actions = element("div", { className: "model-config-actions" });
    if (!source?.builtin && !config.runtime_override) {
      const save = copy("button", "modelConfig.save", uiText("sidebar.save", {}, "保存"), {},
        { className: "primary-button", attrs: { type: "submit" } });
      save.disabled = Boolean(source);
      const discard = copy("button", "modelConfig.discard", uiText("modelConfig.discard", {}, "放弃修改"), {},
        { className: "secondary-button", attrs: { type: "button" } });
      discard.hidden = true;
      discard.addEventListener("click", () => {
        dirty = false;
        render();
        // Replacing the form removes the activated button. Return keyboard
        // focus to the saved resource, or to Add for an unsaved new item.
        const target = source
          ? container.querySelector('.model-config-item[aria-current="true"]')
          : container.querySelector('.model-config-controls .primary-button');
        target?.focus();
      });
      form.addEventListener("input", () => { editVersion += 1; dirty = true; discard.hidden = false; save.disabled = writing; });
      form.addEventListener("change", () => { editVersion += 1; dirty = true; discard.hidden = false; save.disabled = writing; });
      form.addEventListener("submit", (event) => {
        event.preventDefault();
        if (writing) return;
        if (!form.reportValidity()) return;
        const next = clone(config);
        const value = kind === "model" ? readModel(form, item) : readProvider(form, item);
        if (kind === "provider" && !Object.keys(value.endpoints).length) {
          toast(t("modelConfig.endpointRequired", {},
            "至少填写一个协议接口 URL。"), "error");
          return;
        }
        if (kind === "model" && (!value.protocols.length ||
            !value.protocols.includes(value.default_protocol) ||
            !value.reasoning_efforts.includes(value.default_reasoning_effort))) {
          toast(t("modelConfig.selectionRequired", {},
            "选择至少一个协议和思考强度，并确认默认项属于所选范围。"), "error");
          return;
        }
        const key = kind === "model" ? "items" : "providers";
        if (source) next[key] = next[key].map((entry) => entry.id === source.id ? value : entry);
        else next[key].push(value);
        void transact(next, source ? "modelConfig.updated" : "modelConfig.added",
          source ? uiText("modelConfig.updated", {}, "配置已更新") : uiText("modelConfig.added", {}, "配置已添加"), kind, value.id, true);
      });
      actions.append(save, discard);
      if (kind === "model" && source?.removable) {
        const isDefault = source.id === config.default_model;
        const remove = copy("button", "modelConfig.remove", uiText("schedule.delete", {}, "删除"), {},
          { className: "danger-link", attrs: { type: "button" } });
        if (isDefault) translatedAttribute(remove, "title", "modelConfig.defaultInUse",
          uiText("modelConfig.defaultInUse", {}, "先设置其他默认模型"));
        remove.disabled = isDefault;
        const confirm = element("div", { className: "model-delete-confirm", attrs: { role: "group" } }, [
          copy("span", "modelConfig.removePrompt",
            uiText("ui.modelConfigAdvanced.deleteValue1ExistingConversationsUsingItMayNoLonger", { value1: source.name || source.id }, "删除“{value1}”？使用它的已有会话可能无法继续。"),
            { name: source.name || source.id }),
        ]);
        translatedAttribute(confirm, "aria-label", "modelConfig.removeGroup", uiText("modelConfig.removeGroup", {}, "确认删除"));
        const cancel = copy("button", "modelConfig.cancel", uiText("sidebar.cancel", {}, "取消"), {},
          { className: "secondary-button", attrs: { type: "button" } });
        const apply = copy("button", "modelConfig.confirmRemove", uiText("modelConfig.removeGroup", {}, "确认删除"), {},
          { className: "danger-button", attrs: { type: "button" } });
        const dismiss = () => { confirm.hidden = true; remove.focus(); };
        cancel.addEventListener("click", dismiss);
        confirm.addEventListener("keydown", (event) => {
          if (event.key !== "Escape" || isImeKey(event)) return;
          event.preventDefault();
          event.stopPropagation();
          dismiss();
        });
        apply.addEventListener("click", () => {
          const next = clone(config);
          next.items = collection().filter((entry) => entry.id !== source.id);
          confirm.hidden = true;
          void transact(next, "modelConfig.removed", uiText("modelConfig.removed", {}, "配置已删除"), kind, "");
        });
        confirm.append(cancel, apply);
        confirm.hidden = true;
        remove.addEventListener("click", () => { if (allowChange()) { confirm.hidden = false; cancel.focus(); } });
        actions.append(remove, confirm);
      }
    }
    if (kind === "model" && source && source.id !== config.default_model && !config.runtime_override) {
      const setDefault = copy("button", "modelConfig.setDefault", uiText("modelConfig.setDefault", {}, "设为默认模型"), {},
        { className: "secondary-button", attrs: { type: "button" } });
      setDefault.addEventListener("click", () => {
        if (!allowChange()) return;
        const next = clone(config); next.default_model = source.id;
        void transact(next, "modelConfig.defaultUpdated", uiText("modelConfig.defaultUpdated", {}, "默认模型已更新"));
      });
      actions.append(setDefault);
    }
    if (actions.childElementCount) form.append(actions);
    layout.append(list, form);
    container.append(layout);
    mountIcons(container);
  }

  const unsubscribe = subscribeLocale(() => translateCopy(container));
  return Object.freeze({
    ensureLoaded: () => config ? Promise.resolve() : load(),
    reload: () => load(),
    hasUnsaved: () => dirty || writing,
    destroy: unsubscribe,
  });
}

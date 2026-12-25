import { setUiText as writeUiText, setUiAttribute as writeUiAttribute, uiMessage, currentLocale, subscribeLocale, t } from "../../i18n.js";

import { clear, element, isImeKey } from "../../utils/dom.js";

import { findModel } from "../../utils/models.js";

export function estimateDraft(text, sizes) {
  // Match xllmEstimateTextTokens: ceil(ASCII / 4) + Unicode scalar count.
  let ascii = 0, other = 0, bytes = 0;
  for (const character of String(text || "")) {
    const scalar = character.codePointAt(0);
    if (scalar < 128) {
      ascii++;
      bytes += scalar === 34 || scalar === 92 ? 2 : scalar >= 32 ? 1 :
        [8, 9, 10, 12, 13].includes(scalar) ? 2 : 6;
    } else {
      other++;
      bytes += scalar < 2048 ? 2 : scalar <= 65535 ? 3 : 4;
    }
  }
  // Inline images use independently padded Base64 strings. This subtotal
  // excludes the conversation, tool schemas and provider-specific envelopes.
  let unknown = 0;
  for (const size of sizes) {
    if (!Number.isSafeInteger(size) || size < 1) unknown++;
    else bytes += 4 * Math.ceil(size / 3);
  }
  return { input: Math.ceil(ascii / 4) + other, bytes, unknown };
}

export function contextCheckpoint(events, target = null) {
  const boundary = events.findLastIndex(event => event.kind === "history_truncated");
  const retained = events.slice(boundary + 1).filter(event => !Number(event.agent_depth) && (target
    ? event.source?.namespace === target.namespace && event.source?.member === target.id
    : !event.source?.member));
  const latestCall = retained.findLast(event => event.kind === "model_done" &&
    event.success !== false);
  const contextEvent = retained.findLast(event => event.context &&
    ["estimated_input_tokens", "input_budget_tokens", "compact_threshold_tokens"].every(key =>
      Number.isSafeInteger(event.context[key]) && event.context[key] >= 0));
  return { latestCall, contextEvent };
}

export function executionCheckpoint(events, execution, running = false) {
  if (execution?.available === false) return {};
  const current = contextCheckpoint(events, execution?.target);
  const saved = execution?.target && execution.checkpoint;
  // A delegated turn need not have appeared in the main timeline. Its durable
  // native checkpoint is authoritative once this main conversation is idle.
  if (saved && !running) return { latestCall: saved.usage_available ? saved : undefined,
    contextEvent: saved.context ? saved : current.contextEvent };
  return current;
}

// Only this exact call can supply its input distribution. Older checkpoints
// and providers without a reported cache split must not imply a zero hit rate.
export function tokenBreakdown(call) {
  const usage = call?.model_usage;
  if (!usage || typeof usage !== "object") return null;
  const count = value => Number.isSafeInteger(value) && value >= 0;
  const input = call.input_tokens, cached = usage.cached_input_tokens;
  const written = usage.cache_write_tokens ?? 0;
  const split = count(input) && count(cached) && count(written) && cached <= input && written <= input - cached &&
    (usage.non_cached_input_tokens === undefined || usage.non_cached_input_tokens === input - cached - written);
  const sources = ["system", "user", "assistant", "results", "tools"].map(key =>
    ({ key, value: usage[key + "_estimate"] }));
  const total = sources.reduce((sum, part) => sum + (count(part.value) ? part.value : 0), 0);
  return {
    cached: split ? cached : null,
    uncached: split ? input - cached - written : null,
    written: count(usage.cache_write_tokens) ? usage.cache_write_tokens : null,
    reasoning: count(usage.reasoning_tokens) ? usage.reasoning_tokens : null,
    sources: total > 0 && count(total) && sources.every(part => count(part.value))
      ? sources.map(part => ({ ...part, fraction: part.value / total })) : [],
  };
}

function appendBreakdown(panel, call, number) {
  const usage = tokenBreakdown(call);
  if (!usage) return;
  const group = element("section", { className: "context-meter-breakdown" });
  const actual = element("dl");
  const row = (label, value) => actual.append(element("dt", { text: label }), element("dd", { text: value }));
  row(t("token.cached"), usage.cached === null ? t("token.unreported") : number(usage.cached));
  if (usage.uncached !== null) row(t("token.uncached"), number(usage.uncached));
  if (usage.written !== null) row(t("token.written"), number(usage.written));
  if (usage.reasoning !== null) row(t("token.reasoning"), number(usage.reasoning));
  group.append(element("h4", { text: t("token.callUsage") }), actual);
  if (usage.sources.length) {
    const parts = element("dl", { className: "context-meter-sources" });
    const labels = {
      system: t("token.source.system"), user: t("token.source.user"),
      assistant: t("token.source.assistant"), results: t("token.source.results"), tools: t("token.source.tools"),
    };
    for (const { key, value, fraction } of usage.sources) {
      parts.append(element("dt", { text: labels[key] }),
        element("dd", {}, [
          element("meter", { attrs: { min: 0, max: 1, value: fraction, "aria-hidden": "true" } }),
          element("span", { text: "~" + number(value) }),
        ]));
    }
    group.append(element("h4", { text: t("token.inputSources") }), parts,
      element("p", { text: t("token.sourceNote") }));
  }
  panel.append(group);
}

export function createTokenMeter({ root, trigger, ring, panel, estimate, prompt,
  modelSelect, sessionStore, timelineStore, modelsStore, runsStore,
  attachments = () => [], attachmentSize = () => undefined, text = () => prompt.value }) {
  let open = false;
  let closeButton = null;

  function update() {
    const number = (value) => value.toLocaleString(currentLocale());
    const ids = attachments();
    const { input, bytes, unknown } = estimateDraft(text(), ids.map(attachmentSize));
    const imageCount = ids.length;
    const hasImages = imageCount > 0;
    const draft = input + imageCount * 4096 + (input || hasImages ? 12 : 0);
    writeUiText(estimate, hasImages
      ? uiMessage("token.textEstimateWithImages", { count: number(input), images: number(imageCount * 4096) },
        `文字 ~${number(input)} tok · 图片 ~${number(imageCount * 4096)} tok`)
      : input ? uiMessage("token.inputEstimate", { count: number(input) },
        `输入 ~${number(input)} tok`) : "");
    writeUiAttribute(estimate, "title", hasImages
      ? uiMessage("token.imageEstimateTitle", {}, "图片按每张 4,096 token 估算；实际用量由模型返回")
      : uiMessage("token.estimateTitle", {}, "按输入文本粗略估算"));
    const session = sessionStore.get().data;
    const models = modelsStore.get().data?.models ?? [];
    const execution = session?.execution;
    const unavailable = execution?.available === false;
    const target = !unavailable && execution?.target;
    const model = unavailable ? null : findModel(models, target ? execution.model_id : modelSelect.value || session?.model_id);
    const timeline = timelineStore.get().data;
    const events = session && timeline?.projectId === session.project_id &&
      timeline?.sessionId === session.id ? timeline.events ?? [] : [];
    const calls = events.filter((event) =>
      event.kind === "model_done" && (event.input_tokens || event.output_tokens));
    const running = (runsStore?.get().data?.items ?? []).some(run => run.project_id === session?.project_id &&
      run.session_id === session?.id && !run.terminal && !["succeeded", "failed", "cancelled", "timed_out"].includes(run.state));
    const { latestCall, contextEvent } = executionCheckpoint(events, execution, running);
    const reference = contextEvent || latestCall;
    const latestInput = Number(latestCall?.input_tokens || 0);
    const latestOutput = Number(latestCall?.output_tokens || 0);
    const eventModelId = reference?.model_id || "";
    const lastRun = reference && !eventModelId && session &&
      (runsStore?.get().data?.items ?? []).find((run) =>
        run.project_id === session.project_id && run.session_id === session.id &&
        Number(run.agent_run_id) === Number(reference.run_id));
    const historicalModelId = eventModelId || lastRun?.model_id || "";
    const matchingModels = models.filter((item) => reference?.model &&
      (item.id === reference.model || item.wire_model === reference.model));
    const latestModel = historicalModelId
      ? findModel(models, historicalModelId)
      : matchingModels.length === 1 ? matchingModels[0] : null;
    const lastModelName = latestModel?.name || historicalModelId ||
      reference?.model || "—";
    const totalInput = calls.reduce((sum, item) => sum + Number(item.input_tokens || 0), 0);
    const totalOutput = calls.reduce((sum, item) => sum + Number(item.output_tokens || 0), 0);
    const windowTokens = Number(target && execution.checkpoint?.context_window_tokens || model?.context_window_tokens || 0);
    const lastWindowTokens = Number(reference?.context_window_tokens || 0) ||
      Number(latestModel?.context_window_tokens || 0) || (!reference ? windowTokens : 0);
    const base = contextEvent ? contextEvent.context.estimated_input_tokens : latestInput + latestOutput;
    const nextInput = base + draft;
    const compactThreshold = Number(contextEvent?.context.compact_threshold_tokens || 0);
    const budget = Number(contextEvent?.context.input_budget_tokens || 0);
    const same = (!latestModel || latestModel.id === model?.id) &&
      (!historicalModelId || historicalModelId === model?.id || latestModel?.id === model?.id);
    const compactSoon = same && compactThreshold > 0 && nextInput >= compactThreshold;
    const mediaPressure = model?.requires_login && bytes >= 30 * 1024 * 1024;
    ring.setAttribute("data-pressure", mediaPressure ? "bytes" : compactSoon ? "context" : "normal");
    const percent = lastWindowTokens
      ? Math.min(100, Math.round(nextInput / lastWindowTokens * 100)) : 0;
    ring.style.setProperty("--meter-percent", `${percent}%`);
    writeUiAttribute(trigger, "title", lastWindowTokens
      ? uiMessage("token.tooltip", { model: reference ? lastModelName : model?.name || model?.id || "—",
        input: number(nextInput), limit: number(lastWindowTokens) },
        `${lastModelName} 预计下次输入 ~${number(nextInput)} / 上下文上限 ${number(lastWindowTokens)} tokens`)
      : uiMessage("token.view", {}, "查看 token 用量"));
    const scrollTop = panel.scrollTop;
    const closeFocused = document.activeElement === closeButton;
    clear(panel);
    closeButton = element("button", { className: "context-meter-close", text: "×",
      attrs: { type: "button", "aria-label": uiMessage("token.close", {}, "关闭 token 用量") } });
    closeButton.addEventListener("click", () => setOpen(false));
    const heading = element("div", { className: "context-meter-heading" }, [
      element("h3", { text: uiMessage("token.title", {}, "Token 用量"),
        attrs: { id: "context-meter-title" } }), closeButton,
    ]);
    const details = element("dl");
    const rows = [
      ...(target ? [[t("token.mainSpeaker", {}, "当前主讲"), `${target.id} · ${execution.agent_id}`]] : []),
      [t("token.model", {}, "输入区模型"), model?.name || model?.id || "—"],
      [t("token.contextLimit", {}, "输入区上下文上限"),
        windowTokens ? number(windowTokens) : "—"],
      ...(reference && latestModel?.id !== model?.id ? [
        [t("token.lastModel", {}, "上次调用模型"), lastModelName],
        [t("token.lastContextLimit", {}, "上次调用上下文上限"),
          lastWindowTokens ? number(lastWindowTokens) : "—"],
      ] : []),
      [t("token.lastInput", {}, "上次模型输入"), Number.isSafeInteger(latestCall?.input_tokens) ? number(latestInput) : "—"],
      [t("token.lastOutput", {}, "上次模型输出"), Number.isSafeInteger(latestCall?.output_tokens) ? number(latestOutput) : "—"],
      [t("token.nextInput", {}, "预计下次输入"), `~${number(nextInput)}`],
      ...(bytes || unknown ? [[t("token.draftBytes"), (unknown ? "≥ " : "~") +
        number(Math.ceil(bytes / 1024)) + " KiB"]] : []),
      ...(budget && same ? [[t("token.available"), "~" + number(Math.max(0, budget - nextInput))]] : []),
      ...(contextEvent ? [
        [t("token.usageBase", {}, "服务端用量基准"), contextEvent.context.exact
          ? number(contextEvent.context.fill_tokens) : t("token.estimatedBase", {}, "历史内容估算")],
        [t("token.contextGrowth", {}, "基准后新增估算"), `~${number(contextEvent.context.growth_tokens + draft)}`],
        [t("token.compactThreshold", {}, "自动压缩阈值"), number(compactThreshold)],
      ] : []),
      [t(hasImages ? "token.currentTextEstimate" : "token.currentEstimate", {},
        hasImages ? "本次文字估算" : "本次输入估算"), `~${number(input)}`],
      [t("token.visibleInput", {}, "可见调用累计输入"), number(totalInput)],
      [t("token.visibleOutput", {}, "可见调用累计输出"), number(totalOutput)],
    ];
    for (const [label, value] of rows)
      details.append(element("dt", { text: label }), element("dd", { text: value }));
    panel.append(heading, details);
    if (open) appendBreakdown(panel, latestCall, number);
    panel.append(element("p", { text: uiMessage("token.note", {},
        "预计输入与自动压缩共用上下文检查点：上次服务端输入与输出，加上此后新增内容及草稿估算。输出预留与安全余量已计入压缩阈值；累计用量只包含可见调用。") }));
    if (compactSoon) panel.append(element("p", { text: t("token.compactSoon") }));
    if (hasImages || bytes > 1024 * 64) panel.append(element("p", { text: t("token.bytesNote") }));
    if (mediaPressure) panel.append(element("p", { text: t("token.uploadPressure") }));
    if (unavailable) panel.append(element("p", { text: execution.message || uiMessage("token.targetUnavailable", {}, "当前主讲配置无法读取，未使用其他上下文的用量替代。") }));
    if (hasImages)
      panel.append(element("p", { text: uiMessage("token.imageEstimateNote", {},
        "图片按每张 4,096 token 估算，实际用量取决于模型。") }));
    if (!contextEvent && latestCall)
      panel.append(element("p", { text: uiMessage("token.legacyCheckpoint", {},
        "此会话暂无新的上下文检查点，当前使用上次用量估算；继续运行后刷新。") }));
    if (reference && !lastWindowTokens)
      panel.append(element("p", { text: uiMessage("token.unknownContext", {},
        "上次调用的模型配置无法确定，暂不显示上下文占比。") }));
    panel.scrollTop = scrollTop;
    if (closeFocused) closeButton.focus({ preventScroll: true });
  }

  function setOpen(value) {
    const focusWasInside = panel.contains(document.activeElement);
    open = value;
    panel.hidden = !open;
    trigger.setAttribute("aria-expanded", String(open));
    if (open) { update(); panel.scrollTop = 0; panel.focus({ preventScroll: true }); }
    else if (focusWasInside) trigger.focus({ preventScroll: true });
  }
  function onTriggerClick() { setOpen(!open); }
  function onOutsideClick(event) {
    if (open && !root.contains(event.target)) setOpen(false);
  }
  function onEscape(event) {
    if (!open || event.key !== "Escape" || event.defaultPrevented || isImeKey(event) ||
        document.querySelector("dialog[open]")) return;
    // The same key must not reach the workspace's Escape-to-stop shortcut.
    event.preventDefault();
    event.stopImmediatePropagation();
    setOpen(false);
  }
  trigger.addEventListener("click", onTriggerClick);
  document.addEventListener("click", onOutsideClick);
  document.addEventListener("keydown", onEscape);
  prompt.addEventListener("input", update);
  const unsubscribers = [sessionStore.subscribe(update), timelineStore.subscribe(update),
    modelsStore.subscribe(update), runsStore?.subscribe(update), subscribeLocale(update)]
    .filter(Boolean);
  update();
  return Object.freeze({
    refresh: update,
    destroy() {
      trigger.removeEventListener("click", onTriggerClick);
      document.removeEventListener("click", onOutsideClick);
      document.removeEventListener("keydown", onEscape);
      prompt.removeEventListener("input", update);
      unsubscribers.forEach((unsubscribe) => unsubscribe());
    },
  });
}

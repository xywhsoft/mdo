import { setUiText as writeUiText, uiMessage, subscribeLocale, t } from "../../i18n.js";

import { loadRecovery } from "../../state/recovery.js";
import { runRecoveryAction } from "./recovery-action.js";
import { clear, element, errorMessage, toast } from "../../utils/dom.js";

import { renderToolPreview, renderToolArguments } from "../approvals/tool-preview.js";
import { createRecoveryDecisions, defaultRecoveryAction } from "../approvals/recovery-decisions.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { createAutomaticRecovery } from "./automatic-recovery.js";
import { modelErrorMessage } from "../../utils/model-errors.js";

export function createRecoveryDock({ container, summary, store, onResume, onStateChange, canAutoResume,
  onContinue, canContinue = () => true,
  isContinuing = () => false }) {
  let state = store.get();
  const decisions = createRecoveryDecisions();
  const argumentsOpen = new Map();
  const automatic = createAutomaticRecovery();
  function action() {
    const data = state.data;
    if (!data?.resume_required || data.unavailable || isContinuing(data)) return null;
    return { busy: decisions.isBusy(data) || decisions.isSubmitted(data),
      ready: state.status === "ready" && decisions.ready(data) };
  }

  function choose(data, item, action) {
    if (decisions.choose(data, item.tool_call_id, action)) render();
  }

  async function submitRecovery(data, expectedProfile, automaticAttempt = false) {
    const current = action();
    if (!current?.ready || current.busy || !decisions.isCurrent(data)) return;
    const operation = decisions.begin(data);
    if (!operation) return;
    let accepted = false;
    render();
    onStateChange?.();
    try {
      const run = await runRecoveryAction({ data: operation.data,
        choices: operation.choices, expectedProfile });
      accepted = true;
      onResume?.(run, operation.data);
      if (decisions.isCurrent(data)) await loadRecovery({ retry: true });
      return run;
    } catch (error) {
      accepted ||= error?.recoveryActionUncertain === true;
      if (error?.name !== "AbortError" && decisions.isCurrent(data)) {
        if (!automaticAttempt || error?.code !== "recovery_state_conflict")
          toast(errorMessage(error), "error");
        if (error?.code === "recovery_state_conflict") await loadRecovery({ retry: true });
      }
    } finally {
      decisions.finish(operation, accepted);
      render();
      onStateChange?.();
    }
  }

  function optionButton(data, item, action, label) {
    const id = String(item.tool_call_id);
    const selected = decisions.choice(id) === action;
    const button = element("button", {
      className: selected ? "recovery-option selected" : "recovery-option",
      text: label,
      attrs: { type: "button", "aria-pressed": String(selected),
        "aria-disabled": String(decisions.isBusy(data) || decisions.isSubmitted(data)),
        "data-recovery-focus": `${id}/${action}` },
    });
    button.disabled = action === "retry" && !item.tool_available;
    button.addEventListener("click", () => choose(data, item, action));
    return button;
  }

  function renderCard(data, item) {
    const id = String(item.tool_call_id);
    const tool = item.tool || t("decision.unknownTool", {}, "工具");
    const card = element("article", { className: "recovery-card" });
    const argumentsView = renderToolArguments(item, {
      "data-recovery-arguments": id, open: argumentsOpen.get(id) ? "" : null,
    }, { "data-recovery-focus": `${id}/arguments` });
    card.append(
      renderToolPreview(item),
      element("p", {
        className: "recovery-warning",
        text: item.tool_available
          ? uiMessage(decisions.choice(id) === "retry" ? "recovery.retryWarning" : "recovery.unknownResult")
          : uiMessage("recovery.toolUnavailable"),
      }),
      argumentsView,
    );
    if (item.tool_available) card.append(
      element("div", { className: "recovery-options", attrs: { role: "group",
        "aria-label": uiMessage("recovery.group", { tool },
          `${tool} 的处理方式`) } }, [
        optionButton(data, item, "record_uncertain", t("recovery.recordUncertain")),
        optionButton(data, item, "retry", t("recovery.retry")),
      ]),
    );
    const details = card.querySelector("details");
    details.addEventListener("toggle", () => argumentsOpen.set(id, details.open));
    return card;
  }

  function restoreFocus(focused) {
    if (!focused) return;
    const replacement = [...container.querySelectorAll("[data-recovery-focus]")]
      .find((node) => node.dataset.recoveryFocus === focused);
    (replacement && !replacement.disabled ? replacement
      : document.querySelector("#recovery-title") ?? document.querySelector("#prompt"))?.focus({ preventScroll: true });
  }

  function render() {
    const focused = container.contains(document.activeElement)
      ? document.activeElement?.dataset.recoveryFocus : "";
    for (const details of container.querySelectorAll("details[data-recovery-arguments]"))
      argumentsOpen.set(details.dataset.recoveryArguments, details.open);
    const data = state.data ?? {};
    const items = data.items ?? [];
    decisions.select(data);
    const activeIds = new Set(items.map((item) => String(item.tool_call_id)));
    for (const id of argumentsOpen.keys()) if (!activeIds.has(id)) argumentsOpen.delete(id);
    clear(summary);
    clear(container);
    if (isContinuing(data)) return;
    if (state.status === "error" && isTransientReadError(state.error)) {
      writeUiText(summary, ["model_profile_login_pending", "model_profile_login_unavailable"].includes(state.error?.code)
        ? modelErrorMessage(state.error.code.slice(6), state.error.message)
        : uiMessage("shell.connecting", {}, "正在连接本地服务…"));
      restoreFocus(focused);
      return;
    }
    if (state.status === "error") {
      writeUiText(summary, uiMessage("recovery.unavailable", {}, "恢复状态不可用"));
      container.append(element("div", { className: "resource-error", text: errorMessage(state.error) }));
      const retry = element("button", { className: "secondary-button",
        text: uiMessage("task.detail.retry", {}, "重试读取"), attrs: { type: "button" } });
      retry.addEventListener("click", () => void loadRecovery({ retry: true }));
      container.append(retry);
      restoreFocus(focused);
      return;
    }
    if (data.unavailable) {
      writeUiText(summary, uiMessage("recovery.checkPaused", {}, "会话运行期间暂不检查恢复状态"));
      restoreFocus(focused);
      return;
    }
    if (!data.resume_required) {
      writeUiText(summary, state.status === "loading"
        ? uiMessage("recovery.checking", {}, "正在检查中断状态…")
        : uiMessage("recovery.notRequired", {}, "当前会话不需要恢复"));
      restoreFocus(focused);
      return;
    }
    if (decisions.isSubmitted(data)) {
      writeUiText(summary, uiMessage("recovery.syncing"));
      restoreFocus(focused);
      return;
    }
    const safeCalls = [], uncertainCalls = [];
    for (const item of items)
      (defaultRecoveryAction(item) === "retry" ? safeCalls : uncertainCalls).push(item);
    writeUiText(summary, uiMessage(uncertainCalls.length ? "recovery.pendingSummary" :
      safeCalls.length ? "recovery.safeSummary" : "recovery.noPendingCalls", { count: items.length }));
    if (state.status === "ready" && !decisions.isBusy(data) &&
        automatic.claim(data, canAutoResume?.(data))) {
      queueMicrotask(() => { if (canAutoResume?.(data)) void submitRecovery(data, undefined, true); });
    }
    for (const item of uncertainCalls) container.append(renderCard(data, item));
    if (safeCalls.length && uncertainCalls.length) container.append(element("p", {
      className: "interaction-hint", text: uiMessage("recovery.safeSummary", { count: safeCalls.length }),
    }));
    const resume = element("button", {
      className: "primary-button",
      text: uiMessage(decisions.isBusy(data) ? "recovery.continuing" :
        uncertainCalls.length ? "recovery.resumeWithChoices" : "recovery.resume"),
      attrs: { type: "button", "data-recovery-focus": "continue" },
    });
    resume.disabled = !action()?.ready || decisions.isBusy(data) || !canContinue(data);
    resume.addEventListener("click", () => {
      if (canContinue(data) && decisions.isCurrent(data)) void onContinue?.();
    });
    container.append(resume);
    restoreFocus(focused);
  }

  const unsubscribeStore = store.subscribe((next) => {
    state = next;
    render();
  });
  const unsubscribeLocale = subscribeLocale(render);
  return { action, refresh: render, resume: expectedProfile => submitRecovery(state.data, expectedProfile),
    destroy() { unsubscribeStore(); unsubscribeLocale(); } };
}

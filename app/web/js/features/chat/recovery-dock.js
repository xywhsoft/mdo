import { setUiText as writeUiText, uiMessage, subscribeLocale } from "../../i18n.js";

import { loadRecovery, pauseTurnRetry } from "../../state/recovery.js";
import { runRecoveryAction } from "./recovery-action.js";
import { clear, element, errorMessage } from "../../utils/dom.js";

import { createRecoveryDecisions } from "../approvals/recovery-decisions.js";
import { isTransientReadError } from "../../api/read-recovery.js";

const actions = new Set(["check_account", "check_allowance", "check_request", "check_model",
  "check_storage", "repair_context", "retry_model", "reconcile", "extend_budget", "extend_tokens",
  "review_limit", "revise_plan", "continue", "continue_text", "review_filter"]);

export function turnRecoveryDetails(data) {
  const unknown = [...new Set((data?.items ?? []).filter(item => !item.tool_available ||
    !item.automatic_retry_safe).map(item => item.tool || item.tool_call_id))];
  return {
    action: actions.has(data?.recovery_action) ? data.recovery_action : "reconcile",
    retry: Number.isSafeInteger(data?.turn_retry_at) && data.turn_retry_at > 0 &&
      !!data.turn_run_id && data.automatic_resume === true && !unknown.length,
    unknown,
  };
}

export function createRecoveryDock({ container, summary, store, onResume, onStateChange, onError,
  isContinuing = () => false }) {
  let state = store.get();
  const decisions = createRecoveryDecisions();
  let pausing = null;
  function action() {
    const data = state.data;
    if (!data?.resume_required || data.unavailable || isContinuing(data)) return null;
    return { busy: !!pausing || decisions.isBusy(data) || decisions.isSubmitted(data),
      ready: state.status === "ready" && decisions.ready(data) };
  }

  async function submitRecovery(data, expectedProfile) {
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
        onError?.(error);
        if (["recovery_state_conflict", "session_runtime_busy"].includes(error?.code))
          await loadRecovery({ retry: true });
      }
    } finally {
      decisions.finish(operation, accepted);
      render();
      onStateChange?.();
    }
  }

  async function pause(data) {
    if (pausing || !decisions.isCurrent(data) || decisions.isBusy(data) || isContinuing(data)) return;
    pausing = data;
    render();
    onStateChange?.();
    try {
      await pauseTurnRetry(data);
    } catch (error) {
      if (decisions.isCurrent(data) && error?.name !== "AbortError") onError?.(error);
    } finally {
      pausing = null;
      if (decisions.isCurrent(data)) await loadRecovery({ retry: true });
      render();
      onStateChange?.();
    }
  }

  function renderTurn(data) {
    const details = turnRecoveryDetails(data);
    writeUiText(summary, uiMessage("turnRecovery." + details.action));
    if (data.turn_call_limit > 0) container.append(element("div", {
      text: uiMessage("turnRecovery.calls", { used: data.turn_calls, limit: data.turn_call_limit }),
    }));
    if (data.turn_token_limit > 0) container.append(element("div", {
      text: uiMessage("turnRecovery.tokens", { used: data.turn_tokens.toLocaleString(), limit: data.turn_token_limit.toLocaleString() }),
    }));
    if (details.unknown.length) container.append(element("div", {
      text: uiMessage("turnRecovery.unknown", { tools: details.unknown.join(", ") }),
    }));
    if (details.retry) {
      const time = new Date(data.turn_retry_at / 1000).toLocaleString();
      const button = element("button", { className: "secondary-button",
        text: uiMessage("turnRecovery.pause"), attrs: { type: "button" } });
      button.disabled = !!pausing || decisions.isBusy(data) || decisions.isSubmitted(data);
      button.addEventListener("click", () => void pause(data));
      container.append(element("div", { text: uiMessage("turnRecovery.scheduled", { time }) }), button);
    }
  }

  function render() {
    decisions.select(state.data ?? {});
    clear(summary);
    clear(container);
    if (state.status === "ready" && state.data?.resume_required && state.data.recovery_action)
      renderTurn(state.data);
    else if (state.status === "error" && !isTransientReadError(state.error)) {
      writeUiText(summary, uiMessage("recovery.unavailable", {}, "恢复状态不可用"));
      container.append(element("div", { className: "resource-error", text: errorMessage(state.error) }));
      const retry = element("button", { className: "secondary-button",
        text: uiMessage("task.detail.retry", {}, "重试读取"), attrs: { type: "button" } });
      retry.addEventListener("click", () => void loadRecovery({ retry: true }));
      container.append(retry);
    }
  }

  const unsubscribeStore = store.subscribe((next) => {
    state = next;
    render();
  });
  const unsubscribeLocale = subscribeLocale(render);
  return { action, resume: expectedProfile => submitRecovery(state.data, expectedProfile),
    destroy() { unsubscribeStore(); unsubscribeLocale(); } };
}

import { setUiText as writeUiText, uiMessage, subscribeLocale } from "../../i18n.js";

import { loadRecovery } from "../../state/recovery.js";
import { runRecoveryAction } from "./recovery-action.js";
import { clear, element, errorMessage, toast } from "../../utils/dom.js";

import { createRecoveryDecisions } from "../approvals/recovery-decisions.js";
import { isTransientReadError } from "../../api/read-recovery.js";

export function createRecoveryDock({ container, summary, store, onResume, onStateChange,
  isContinuing = () => false }) {
  let state = store.get();
  const decisions = createRecoveryDecisions();
  function action() {
    const data = state.data;
    if (!data?.resume_required || data.unavailable || isContinuing(data)) return null;
    return { busy: decisions.isBusy(data) || decisions.isSubmitted(data),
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
        toast(errorMessage(error), "error");
        if (["recovery_state_conflict", "session_runtime_busy"].includes(error?.code))
          await loadRecovery({ retry: true });
      }
    } finally {
      decisions.finish(operation, accepted);
      render();
      onStateChange?.();
    }
  }

  function render() {
    decisions.select(state.data ?? {});
    clear(summary);
    clear(container);
    if (state.status === "error" && !isTransientReadError(state.error) && !isContinuing(state.data)) {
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

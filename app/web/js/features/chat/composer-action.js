import { uiMessage, setUiAttribute } from "../../i18n.js";

// Scope all inputs to the selected session before calling. A stopped turn
// owns the composer ahead of a paused queue or an unrelated suspended goal.
export function composerContinuation({ run, released, data, turn, goal, queue, submitting, inspecting }) {
  const busy = { ready: false, busy: true };
  const ready = { ready: true, busy: false };
  if (run) {
    if (!run.user_stopped) return null;
    const owned = run.goal_continuation || run.goal_owned;
    const pending = submitting || run.continue_pending || owned && (goal?.saving || goal?.resume_pending);
    return { ...(pending ? busy : ready), schedule: true, goal: !!owned };
  }
  if (submitting || released?.continue_pending || data?.continue_pending) return busy;
  if (inspecting) return { ...busy, checking: true };
  const fresh = !released || data?.inspection_id > released.inspection && !data.unavailable;
  const unfinished = fresh ? data?.resume_required : released.resume;
  if (unfinished) {
    const goalTurn = fresh ? data.goal_owned : released.goal_continuation || released.goal_owned;
    if (goalTurn && !["none", "complete"].includes(goal?.status)) {
      return { ...(goal?.saving || goal?.resume_pending ? busy : ready), goal: true };
    }
    if (!fresh || turn && !turn.ready && !turn.busy) return { ...ready, inspect: true };
    return turn;
  }
  // A held queue is only resumable on its own once the ledger has ruled out
  // an unfinished turn. Never release uncertain sends or drafts held for edit.
  if (!fresh || !data || data.unavailable) return null;
  if (goal?.resume_pending) return busy;
  const first = queue?.items?.find(item => item.state !== "cancelled");
  if (queue?.managed && queue.paused && queue.error === "queue_stopped" &&
      first?.state === "pending" && !first.hold_for_edit) return { ...ready, queue: true };
  if (["paused", "blocked", "waiting", "budget_limited"].includes(goal?.status))
    return { ...(goal.saving ? busy : ready), goal: true };
  return null;
}

// An empty editor does not trigger Stop or Continue through form submission.
export function renderComposerAction(button, { running, hasDraft, sendDisabled,
  stopDisabled, stopBusy, queue, resume, resumeDisabled, resumeBusy,
  stopLabel = uiMessage("shell.stop") }) {
  const stopping = Boolean(running && !hasDraft);
  const continuing = Boolean(!running && resume && !hasDraft);
  button.dataset.action = stopping ? "stop" : continuing ? "resume" : "send";
  button.type = stopping || continuing ? "button" : "submit";
  button.classList.toggle("send-button", !stopping);
  button.classList.toggle("stop-button", stopping);
  button.disabled = Boolean(stopping ? stopDisabled : continuing ? resumeDisabled : sendDisabled);
  if (stopping || continuing) button.setAttribute("aria-disabled", String(Boolean(stopping ? stopBusy : resumeBusy)));
  else button.removeAttribute("aria-disabled");
  const label = stopping ? stopLabel : continuing ? uiMessage(resumeBusy ? "recovery.continuing" : "recovery.resume")
    : resume ? uiMessage("composer.sendAfterStop", {}, "放弃上一轮，发送新消息") : queue
    ? uiMessage("composer.queue", {}, "加入待发送队列")
    : uiMessage("shell.send", {}, "发送任务");
  setUiAttribute(button, "title", label);
  setUiAttribute(button, "aria-label", label);
}

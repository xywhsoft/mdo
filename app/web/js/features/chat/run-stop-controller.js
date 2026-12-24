import { t as uiErrorText } from "../../i18n.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { ApiError } from "../../api/client.js";
import { createRequestRecovery } from "../../api/request-recovery.js";

// A later, authoritative state resolves only the error for that exact run.
// Other conversation errors must remain visible.
function stopSettled(run) {
  return run?.terminal === true || run?.cancel_requested === true || run?.finishing === true;
}

export function resolvesRunStopError(error, run) {
  const owner = error?.runStopOwner;
  return Boolean(owner && run?.id === owner.id && run.project_id === owner.project_id &&
    run.session_id === owner.session_id && stopSettled(run));
}

// A queue head can become visible before recovery publishes its active run.
// Its bubble stays mounted, but Stop must follow the running attempt.
export function composerStopTarget(run, submissions) {
  if (run) return { run };
  const submission = submissions?.find(row => !row.error &&
    !["queued", "cancelled", "completed", "failed"].includes(row.displayPhase));
  return { submission };
}

// Cancellation is idempotent for one exact run. Keep that intent through a
// connection loss, then inspect its acknowledgement before repeating DELETE.
// This deliberately does not retry new runs, tools or other mutations.
export function createRunStopController({ cancel, read, canWrite = () => true,
  onChange = () => {}, onAccepted = () => {}, onError = () => {},
  setTimer = setTimeout, clearTimer = clearTimeout, random = Math.random, now = Date.now }) {
  const pending = new Map();
  let disposed = false;
  const current = entry => !disposed && pending.get(entry.owner.id) === entry;
  const matches = (run, owner) => run?.id === owner.id &&
    run.project_id === owner.project_id && run.session_id === owner.session_id &&
    typeof run.terminal === "boolean" && typeof run.cancel_requested === "boolean";
  function remove(entry) {
    clearTimer(entry.timer);
    pending.delete(entry.owner.id);
    entry.recovery?.dispose();
    onChange();
  }
  function waitForConnection(entry) {
    clearTimer(entry.timer); entry.timer = 0;
    entry.recovery?.dispose(); entry.recovery = null;
    entry.inspect = true; entry.waitingConnection = true; entry.phase = "waiting";
  }
  function unconfirmed(entry, cause) {
    const error = new ApiError(uiErrorText("error.detail.stoppingTheRunCouldNotBeConfirmed", {}, "Stopping the run could not be confirmed"), { code: "run_stop_unconfirmed" });
    error.cause = cause; remove(entry); onError(error, entry.owner);
  }
  function request(entry, operation) {
    return entry.recovery.request(signal => {
      if (!current(entry) || !canWrite() || signal.aborted)
        throw new DOMException("Stop request cancelled", "AbortError");
      return operation(signal);
    }, { retry: false });
  }
  function accept(entry, run) {
    remove(entry);
    onAccepted(run, entry.owner);
  }
  function check(run, owner) {
    if (!matches(run, owner)) throw Object.assign(new Error(uiErrorText("error.detail.invalidRunStopResponse", {}, "Invalid run stop response")),
      { code: "run_stop_invalid_response" });
  }
  async function attempt(entry) {
    if (!current(entry) || entry.busy) return;
    if (!canWrite()) {
      waitForConnection(entry);
      onChange(); return;
    }
    // Known offline time waits for reconnect. Once connected, all reads,
    // writes and backoff share one minute; each HTTP attempt has eight seconds.
    if (!entry.recovery) {
      entry.retries = 0;
      entry.deadline = now() + 60000;
      entry.recovery = createRequestRecovery({ now, random, setTimer, clearTimer, eventTarget: null });
    }
    clearTimer(entry.timer); entry.timer = 0;
    entry.busy = true; entry.waitingConnection = false;
    entry.phase = entry.inspect ? "checking" : "sending";
    onChange();
    try {
      if (entry.inspect) {
        const run = await request(entry, signal => read(entry.owner.id, { signal }));
        if (!current(entry)) return;
        check(run, entry.owner);
        if (stopSettled(run)) { accept(entry, run); return; }
      }
      // A restart or target change can occur while the read is in flight.
      if (!canWrite()) { waitForConnection(entry); return; }
      const run = await request(entry, signal => cancel(entry.owner.id, { signal }));
      if (!current(entry)) return;
      check(run, entry.owner);
      if (!stopSettled(run))
        throw Object.assign(new Error(uiErrorText("error.detail.invalidRunStopAcknowledgement", {}, "Invalid run stop acknowledgement")),
          { code: "run_stop_invalid_response" });
      accept(entry, run);
    } catch (error) {
      if (!current(entry)) return;
      if (error?.name === "AbortError" && !canWrite()) { waitForConnection(entry); return; }
      if (isTransientReadError(error) ||
          ["remote_result_unconfirmed", "invalid_response"].includes(error?.code)) {
        entry.inspect = true;
        if (!canWrite()) { waitForConnection(entry); return; }
        if (now() >= entry.deadline) { unconfirmed(entry, error); return; }
        const delay = Math.min(1000 * 2 ** Math.min(entry.retries++, 4), 15000);
        entry.timer = setTimer(() => { entry.timer = 0; void attempt(entry); },
          Math.min(delay + Math.floor(delay * .2 * random()), entry.deadline - now()));
      } else { remove(entry); onError(error, entry.owner); }
    } finally {
      entry.busy = false;
      if (current(entry)) {
        entry.phase = entry.waitingConnection ? "waiting" : "retrying";
        onChange();
      }
    }
  }
  function clear() {
    const entries = [...pending.values()];
    pending.clear(); onChange();
    for (const entry of entries) { clearTimer(entry.timer); entry.recovery?.dispose(); }
  }
  return Object.freeze({
    request(run, returnFocus = false) {
      if (disposed || !run?.id || stopSettled(run) || pending.has(run.id)) return false;
      const owner = Object.freeze({ id: run.id, project_id: run.project_id,
        session_id: run.session_id, returnFocus });
      const entry = { owner, phase: "waiting", retries: 0, timer: 0,
        busy: false, inspect: !canWrite(), waitingConnection: !canWrite() };
      pending.set(owner.id, entry); onChange(); void attempt(entry); return true;
    },
    has: id => pending.has(id),
    phase: id => pending.get(id)?.phase ?? "",
    hasSession: (projectId, sessionId) => [...pending.values()].some(({ owner }) =>
      owner.project_id === projectId && owner.session_id === sessionId),
    observe(run) {
      const entry = pending.get(run?.id);
      if (entry && matches(run, entry.owner) && stopSettled(run)) accept(entry, run);
    },
    resume() {
      for (const entry of pending.values())
        if (entry.waitingConnection) void attempt(entry);
    },
    clear,
    forget(id) { const entry = pending.get(id); if (entry) remove(entry); },
    dispose() { disposed = true; clear(); },
  });
}

// A message stopped before native admission has no run ID. Its cancellation
// cannot change another run that happens to use the same conversation.
export function applySubmissionCancellation(run, submission, receipt) {
  if (!run?.id || receipt?.cancel_requested !== true || receipt.run_id !== run.id ||
      submission.projectId !== run.project_id || submission.sessionId !== run.session_id) return run;
  const state = receipt.terminal === true &&
    ({ completed: "succeeded", failed: "failed", cancelled: "cancelled" })[receipt.phase];
  return { ...run, cancel_requested: true, ...(state ? { terminal: true, state } : {}) };
}
// Reads issued before Stop may arrive after its acknowledgement. Positive
// cancellation/terminal facts cannot be rolled back within a runtime epoch.
export function createRunObservation(scope) {
  let owner = scope(); const facts = new Map(), retired = new Set();
  const keyOf = run => `${run.project_id}/${run.session_id}/${run.id}`;
  function check() { if (owner !== scope()) { facts.clear(); retired.clear(); owner = scope(); } }
  const observe = run => {
    check();
    if (!run?.id) return run;
    const key = keyOf(run), previous = facts.get(key);
    const intent = (previous?.continue_revision ?? 0) > (run.continue_revision ?? 0) ? previous : run;
    let next = previous?.terminal
      ? { ...previous, ...(typeof run.resume_required === "boolean" &&
          previous.resume_required === undefined && { resume_required: run.resume_required }) }
      : previous ? { ...run, cancel_requested: previous.cancel_requested || run.cancel_requested,
        user_stopped: previous.user_stopped || run.user_stopped,
        ...(previous.goal_owned && { goal_owned: true }),
        finishing: !run.terminal && (previous.finishing || run.finishing) } : run;
    if (intent.continue_revision !== undefined) next = { ...next,
      continue_revision: intent.continue_revision, continue_pending: intent.continue_pending,
      continue_blocked: intent.continue_blocked };
    if (stopSettled(next)) facts.set(key, next);
    while (facts.size > 128) facts.delete(facts.keys().next().value);
    return next;
  };
  observe.retire = run => { check(); if (!run?.id) return;
    retired.add(keyOf(run)); while (retired.size > 128) retired.delete(retired.values().next().value); };
  observe.isRetired = run => { check(); return Boolean(run?.id && retired.has(keyOf(run))); };
  return observe;
}

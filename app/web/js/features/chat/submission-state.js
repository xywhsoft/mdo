// One identity and lifecycle for the outbox, queue and conversation. This
// model contains no DOM and never submits/replays a run while reconciling.
export function submissionHistoryIds(events = []) {
  const ids = new Set();
  for (const event of events) {
    for (const input of [event, event.action_prompt])
      if (input?.kind === "agent_start" && !(input.agent_depth > 0) && input.queue_item_id)
        ids.add(input.queue_item_id);
  }
  return ids;
}

const terminal = new Set(["cancelled", "failed", "completed"]);
export function createSubmissionState(scope) {
  const rows = new Map(), consumed = new Map();
  let owner = scope(), serial = 0;
  const key = state => `${state.projectId}/${state.sessionId}`;
  function check() {
    if (owner === scope()) return;
    rows.clear(); consumed.clear(); owner = scope();
  }
  function put(value, projectId, sessionId) {
    let row = rows.get(value.id);
    if (row && (row.projectId !== projectId || row.sessionId && row.sessionId !== sessionId)) row = null;
    if (!row) { row = { ...value, projectId, sessionId, order: ++serial }; rows.set(value.id, row); }
    else Object.assign(row, value, { projectId, sessionId });
    return row;
  }
  function reconcile(state) {
    check();
    const sessionKey = key(state);
    let seen = consumed.get(sessionKey);
    if (!seen) { seen = new Set(); consumed.set(sessionKey, seen); }
    for (const id of submissionHistoryIds(state.events)) seen.add(id);
    // Bounded in-memory knowledge is independent of transcript pagination.
    while (consumed.size > 32) consumed.delete(consumed.keys().next().value);
    while (seen.size > 2048) seen.delete(seen.values().next().value);
    for (const id of seen) rows.delete(id);
    for (const item of state.entries ?? []) {
      if (seen.has(item.id)) continue;
      const row = put({ ...item, durable: true }, state.projectId, state.sessionId);
      if (row.phase === "unconfirmed" && !row.cancelRequested && !row.receipt?.executed &&
          ["pending", "staged"].includes(item.state) && !item.start_claimed && !item.run_id) row.phase = "";
      if (item.state === "cancelled") {
        row.cancelRequested = true;
        if (!row.receipt?.terminal) row.phase = "stopping";
      }
    }
    const queued = new Set((state.entries ?? []).map(item => item.id));
    for (const [id, row] of rows) {
      if (row.projectId !== state.projectId || row.sessionId !== state.sessionId) continue;
      row.missing = row.durable && !queued.has(id);
      if (row.missing && !row.entered) rows.delete(id);
    }
    const current = [...rows.values()].filter(row => row.projectId === state.projectId &&
      (row.sessionId === state.sessionId || !row.sessionId && !state.sessionId)).sort((a, b) => a.order - b.order);
    const head = (state.entries ?? []).find(item => !seen.has(item.id) && item.state !== "cancelled")?.id ??
      current.find(row => row.state !== "cancelled" && !terminal.has(row.phase))?.id;
    // Queue snapshots can arrive before the running attempt. Being first is
    // only a preview, never proof that this input belongs to that attempt.
    const blocked = state.awaitingPredecessor || state.active?.resume ||
      (state.paused && (!state.error || state.error === "queue_stopped"));
    const canPrepare = !state.active && !blocked;
    for (const row of current) {
      // An ordinary start can acknowledge the preview before the next queue
      // snapshot. Keep its anchor through a missing row until status confirms.
      if (row.preview && !row.missing && (row.id !== head || blocked || row.state === "cancelled" || row.hold_for_edit)) {
        row.entered = row.preview = row.anchoredBeforeCancellation = false;
      }
    }
    for (const row of current) {
      // A cancelled queue item may only be a retained, unsent draft. Wait
      // for its receipt before restoring a stopped message after a reload.
      // Legacy receipts do not distinguish retained drafts from stopped inputs.
      const legacyStop = row.state === "cancelled" && row.receipt?.terminal && row.receipt.retained_input === undefined;
      const admitted = row.edit || row.error || row.state === "sending" || row.start_claimed || row.run_id ||
        row.receipt?.run_id || row.receipt?.executed ||
        legacyStop;
      const preparing = row.id === head && canPrepare && !row.hold_for_edit && row.state !== "cancelled" &&
        !current.some(other => other !== row && other.entered && !terminal.has(other.phase));
      if (admitted) row.preview = false;
      if (!row.entered && (admitted || preparing)) {
        row.entered = true;
        row.preview = !admitted && row.durable && row.state === "pending" && !row.priority;
        row.anchoredBeforeCancellation = row.state !== "cancelled" && !row.cancelRequested;
        row.afterEventId = row.receipt?.after_event_id ??
          (state.events ?? []).reduce((id, event) => Math.max(id, Number(event.event_id) || 0), 0);
      }
      row.displayPhase = row.phase || (row.hold_for_edit ? "edit_saved" : row.error ? "failed" : !row.durable ? "saving" :
        row.missing ? "unconfirmed" : row.state === "sending" || preparing ? "preparing" : "queued");
    }
    return { rows: current, visible: current.filter(row => row.entered), seen, head, owner };
  }
  return {
    reconcile, put, get: id => rows.get(id),
    values: () => [...rows.values()],
    consume(id, state) {
      const sessionKey = key(state); let seen = consumed.get(sessionKey);
      if (!seen) { seen = new Set(); consumed.set(sessionKey, seen); }
      seen.add(id); rows.delete(id);
    },
    begin(value) {
      check();
      const pending = [...rows.values()].find(row => !row.durable && !terminal.has(row.phase) &&
        row.projectId === value.projectId && row.sessionId === value.sessionId && Boolean(row.edit) === Boolean(value.edit) &&
        row.editSourceEventId === value.editSourceEventId && row.text === value.text &&
        JSON.stringify(row.attachments) === JSON.stringify(value.attachments));
      if (pending && !pending.error) {
        if (!value.rapid || !pending.rapid || pending.id === value.id) return null;
        return put(value, value.projectId, value.sessionId);
      }
      return put({ ...value, id: pending?.id || value.id, error: "", phase: value.phase || "" }, value.projectId, value.sessionId);
    },
    status(id, value) {
      const row = rows.get(id); if (!row) return;
      if (terminal.has(row.phase) && !terminal.has(value.phase)) return;
      if (row.cancelRequested && ["preparing", "running", "accepted"].includes(value.phase) && !value.terminal) return;
      row.receipt = value; row.phase = value.phase || value.state;
      if (value.cancel_requested || value.run_id || value.executed) row.preview = false;
      if (!row.anchoredBeforeCancellation && Number.isSafeInteger(value.after_event_id) && value.after_event_id >= 0)
        row.afterEventId = value.after_event_id;
      if (value.cancel_requested) row.cancelRequested = true;
    },
    delete: id => rows.delete(id),
    clear() { rows.clear(); consumed.clear(); owner = scope(); },
  };
}

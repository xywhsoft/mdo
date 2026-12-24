import { ApiError } from "../../api/client.js";
import { createRequestRecovery } from "../../api/request-recovery.js";
import { isTransientReadError } from "../../api/read-recovery.js";

const MAX_READS = 8;

// All asynchronous results are scoped to the original device and message.
// A missing ACK causes reads; it is never permission to resend a user input.
export function createSubmissionCoordinator({ scope, rows, status, read, cancel,
  prepareCancel = async () => {},
  changed = () => {}, failure = () => {},
  setTimer = setTimeout, clearTimer = clearTimeout, now = Date.now,
  createRecovery = createRequestRecovery }) {
  const reading = new Map(), stopping = new Map(), checked = new Map(), recoveries = new Set();
  let owner = scope(), timer = 0, destroyed = false;
  function check() {
    if (owner === scope()) return;
    for (const recovery of recoveries) recovery.dispose();
    recoveries.clear(); reading.clear(); stopping.clear(); checked.clear(); owner = scope();
  }
  const identity = row => `${row.projectId}/${row.sessionId}/${row.id}`;
  function current(row, origin) { return !destroyed && scope() === origin && rows().some(item => identity(item) === identity(row)); }
  function observe(row, value, origin) {
    if (!current(row, origin) || !value) return;
    if (JSON.stringify(row.receipt) === JSON.stringify(value)) return;
    status(row.id, value); changed(row, value);
  }
  async function inspect(row) {
    const id = identity(row), origin = owner, ticket = {};
    reading.set(id, ticket); checked.set(id, now());
    try {
      const value = await read(row);
      if (ticket.stale || reading.get(id) !== ticket) return;
      if (value) {
        observe(row, value, origin);
      } else if (row.missing) observe(row, { state: "starting", phase: "unconfirmed" }, origin);
    } catch (error) {
      if (error?.name !== "AbortError" && !ticket.stale && reading.get(id) === ticket)
        observe(row, { state: "starting", phase: "unconfirmed" }, origin);
    } finally { if (reading.get(id) === ticket) { reading.delete(id); schedule(); } }
  }
  function schedule(delay = 750) {
    if (destroyed) return;
    check();
    if (timer) return;
    timer = setTimer(() => { timer = 0; tick(); }, delay);
  }
  function tick() {
    if (destroyed) return;
    check();
    const values = rows().filter(row => row.durable && row.sessionId && !row.error &&
      !["failed", "completed"].includes(row.displayPhase) &&
      !(row.displayPhase === "cancelled" && row.receipt?.terminal && !row.missing));
    if (!values.length) { checked.clear(); return; }
    const live = new Set(values.map(identity));
    for (const id of checked.keys()) if (!live.has(id)) checked.delete(id);
    // Serve unobserved and oldest items first. A restored outbox may hold
    // 256 receipts, all contending for the same native queue lock.
    if (values.length > MAX_READS) values.sort((a, b) =>
      (checked.get(identity(a)) ?? 0) - (checked.get(identity(b)) ?? 0));
    const free = reading.size < MAX_READS;
    const time = now();
    for (const row of values) {
      const id = identity(row);
      if (reading.has(id) || stopping.has(id)) continue;
      // Unconfirmed reads remain recoverable, but never spin the UI or run.
      if (checked.has(id) && time - checked.get(id) < (row.displayPhase === "unconfirmed" ? 10000 : 2000)) continue;
      if (reading.size >= MAX_READS) { schedule(free ? 75 : 750); return; }
      void inspect(row);
    }
    schedule();
  }
  async function stop(row) {
    check(); const id = identity(row), origin = owner;
    if (stopping.has(id)) return stopping.get(id);
    // Invalidate earlier observations even after this stop finishes.
    const earlier = reading.get(id);
    if (earlier) earlier.stale = true;
    const recovery = createRecovery(); recoveries.add(recovery);
    // History may take ownership while Stop is in flight. That handoff must
    // not cancel the cancellation itself; only a device epoch change may.
    const assert = () => { recovery.assertActive(); if (destroyed || scope() !== origin) throw new DOMException("Message target changed", "AbortError"); };
    const operation = Promise.resolve().then(async () => {
      status(row.id, { state: "starting", phase: "stopping", cancel_requested: true });
      assert(); await prepareCancel(row, assert); assert();
      let value = await cancel(row); assert(); observe(row, value, origin);
      if (!value.terminal) value = await recovery.request(async () => {
        assert(); const next = await read(row); assert();
        if (!next?.terminal) throw new ApiError("Waiting for message cancellation", { code: "session_runtime_busy", status: 409 });
        return next;
      }, { retryable: error => isTransientReadError(error) || error?.code === "session_runtime_busy" });
      assert(); observe(row, value, origin);
      if (!current(row, origin)) changed(row, value);
      // Stop leaves the message in the conversation, just like a recorded
      // input. Editing is a separate user action, never an automatic restore.
      return value;
    }).catch(error => {
      if (error?.name !== "AbortError" && current(row, origin)) {
        observe(row, { state: "starting", phase: "unconfirmed", cancel_requested: true }, origin);
        failure(row, error);
      }
    }).finally(() => {
      recovery.dispose(); recoveries.delete(recovery);
      if (scope() === origin) { stopping.delete(id); checked.set(id, now()); schedule(); }
    });
    stopping.set(id, operation); return operation;
  }
  return {
    schedule, stop,
    busy: row => stopping.has(identity(row)),
    hasSession(projectId, sessionId) { check(); return [...stopping.keys()].some(id => id.startsWith(`${projectId}/${sessionId}/`)); },
    destroy() { destroyed = true; if (timer) clearTimer(timer);
      for (const recovery of recoveries) recovery.dispose(); recoveries.clear(); stopping.clear(); reading.clear(); checked.clear(); },
  };
}

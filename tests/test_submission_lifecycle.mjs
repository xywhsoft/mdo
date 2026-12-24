import assert from "node:assert/strict";
import test from "node:test";
import { createSubmissionState } from "../app/web/js/features/chat/submission-state.js";
import { createSubmissionCoordinator } from "../app/web/js/features/chat/submission-coordinator.js";

const input = (id = "a") => ({ id, projectId: "p", sessionId: "s", text: "same text", attachments: [] });
const snapshot = () => ({ projectId: "p", sessionId: "s", events: [], entries: [], active: false });
test("resuming an existing turn cannot consume a waiting input or replay retained cancellations", () => {
  const model = createSubmissionState(() => "local"), state = snapshot();
  const waiting = Array.from({ length: 35 }, (_, index) => ({ ...input(String(index)), state: "pending" }));
  state.entries = [...waiting, ...Array.from({ length: 4 }, (_, i) => ({ ...input("old" + i), state: "cancelled" }))];
  state.paused = true; state.error = "queue_stopped";
  assert.deepEqual(model.reconcile(state).visible, []);
  state.paused = false; state.error = ""; state.awaitingPredecessor = true;
  assert.deepEqual(model.reconcile(state).visible, [], "queue may arrive before the run list");
  state.events.push({ kind: "agent_start", event_id: 44, user_message_sequence: 0, schema_version: 3 });
  state.active = true;
  for (let i = 0; i < 4; i++) model.status("old" + i, {
    state: "cancelled", phase: "cancelled", terminal: true, cancel_requested: true,
    after_event_id: 40 + i, executed: false, retained_input: true, ...(i === 1 ? { run_id: "previous" } : {}),
  });
  const result = model.reconcile(state);
  assert.deepEqual(result.visible.map(row => [row.id, row.afterEventId]), [["old1", 41]]);
  assert.deepEqual(result.rows.filter(row => !row.entered && row.state === "pending").map(row => row.id),
    waiting.map(row => row.id));
  state.active = state.awaitingPredecessor = false;
  assert.equal(model.reconcile(state).visible[0].id, "0");
  state.entries[0].start_claimed = true; state.active = true;
  assert.equal(model.reconcile(state).visible[0].id, "0", "a real claim promotes the queued message");
  state.events.push({ kind: "agent_start", queue_item_id: "0", event_id: 45 });
  assert.deepEqual(model.reconcile(state).visible.map(row => row.id), ["old1"]);
});

test("a speculative queue preview yields to a pause, reorder, or a different running attempt", () => {
  const model = createSubmissionState(() => "local"), state = snapshot();
  state.entries = ["a", "b"].map(id => ({ ...input(id), state: "pending" }));
  const visible = () => model.reconcile(state).visible.map(row => row.id);
  assert.deepEqual(visible(), ["a"]);
  state.entries.reverse(); assert.deepEqual(visible(), ["b"]);
  state.paused = true; assert.deepEqual(visible(), []);
  state.paused = false; assert.deepEqual(visible(), ["b"]);
  state.active = { resume: true }; assert.deepEqual(visible(), []);
  state.entries[0].state = "cancelled";
  assert.deepEqual(visible(), []);
});

test("only deliberate rapid sends can repeat identical pending text", () => {
  const model = createSubmissionState(() => "device");
  model.begin({ ...input(), rapid: true });
  assert.equal(model.begin(input("b")), null);
  assert.equal(model.begin({ ...input(), rapid: true }), null);
  assert.equal(model.begin({ ...input("b"), rapid: true }).id, "b");
  assert.deepEqual(model.values().map(v => v.id), ["a", "b"]);
});
test("pre-start cancellation has a terminal state and cannot be rolled back by stale queue reads", () => {
  const model = createSubmissionState(() => "device"), state = snapshot();
  model.begin(input()); state.entries = [{ ...input(), state: "sending" }]; model.reconcile(state);
  model.status("a", { state: "cancelled", phase: "cancelled", terminal: true, cancel_requested: true, executed: false });
  const row = model.reconcile(state).visible[0];
  assert.equal(row.displayPhase, "cancelled");
  model.status("a", { state: "starting", phase: "preparing" });
  assert.equal(model.reconcile(state).visible[0].displayPhase, "cancelled");
  assert.equal(model.begin(input("b")).id, "b", "a deliberate resend uses a new identity even for identical text");
});

test("missing queue input becomes a recoverable confirmation state instead of preparing forever", () => {
  const model = createSubmissionState(() => "local"), state = snapshot();
  model.begin(input()); state.entries = [{ ...input(), state: "sending" }]; model.reconcile(state);
  state.entries = [];
  assert.equal(model.reconcile(state).visible[0].displayPhase, "unconfirmed");
  state.events = [{ kind: "agent_start", queue_item_id: "b", event_id: 30 }]; state.active = true;
  assert.equal(model.reconcile(state).visible[0].displayPhase, "unconfirmed");
});

test("reply anchors and prior history knowledge prevent duplicate inputs after paging or reload", () => {
  const model = createSubmissionState(() => "local"), state = snapshot();
  state.entries = [{ ...input(), state: "sending" }]; model.reconcile(state);
  state.events = [{ kind: "model_text_delta", event_id: 12,
    action_prompt: { kind: "agent_start", agent_depth: 0, queue_item_id: "a", event_id: 10 } }];
  assert.equal(model.reconcile(state).visible.length, 0);
  state.events = [];
  assert.equal(model.reconcile(state).visible.length, 0, "a lagging queue cannot resurrect a previously handed-off input");
});

test("a stopped input retains its insertion anchor when a newer run starts", () => {
  const model = createSubmissionState(() => "local"), state = snapshot();
  state.events = [{ event_id: 9 }]; model.begin(input()); model.reconcile(state);
  state.entries = [{ ...input(), state: "sending" }]; model.reconcile(state);
  state.entries = []; state.events.push({ kind: "agent_start", event_id: 20, queue_item_id: "b" });
  assert.equal(model.reconcile(state).visible[0].afterEventId, 9);
  model.status("a", { state: "cancelled", phase: "cancelled", terminal: true, after_event_id: 20 });
  assert.equal(model.reconcile(state).visible[0].afterEventId, 9);
  const recovered = createSubmissionState(() => "local");
  state.entries = [{ ...input(), state: "cancelled" }]; recovered.reconcile(state);
  recovered.status("a", {state:"cancelled",phase:"cancelled",terminal:true,after_event_id:9});
  assert.equal(recovered.reconcile(state).visible[0].afterEventId,9,"a reloaded cancelled input uses its durable server anchor");
});

test("device changes clear both pending messages and old history ownership", () => {
  let scope = "one"; const model = createSubmissionState(() => scope), state = snapshot();
  model.begin(input()); model.reconcile(state); scope = "two";
  assert.equal(model.reconcile(state).visible.length, 0);
  model.status("a", { phase: "cancelled" }); assert.equal(model.get("a"), undefined);
});

function coordinatorFixture(overrides = {}) {
  let owner = "one", values = [{ ...input(), durable: true, displayPhase: "preparing" }];
  const observations = [], errors = [], calls = { cancel: 0, read: 0 };
  const stopped = { id: "a", state: "cancelled", phase: "cancelled", terminal: true, cancel_requested: true, executed: false };
  const timer = () => 1;
  const recovery = () => { let disposed = false; return {
    dispose() { disposed = true; }, assertActive() { if (disposed) throw new DOMException("Disposed", "AbortError"); },
    async request(fn, options = {}) { for (let n = 0; ; n++) try { return await fn(); }
      catch (error) { if (n > 3 || !options.retryable?.(error)) throw error; } },
  }; };
  const coordinator = createSubmissionCoordinator({ scope: () => owner, rows: () => values,
    status(id, value) { observations.push(value); const row = values.find(x => x.id === id);
      if (row) { row.receipt = value; row.displayPhase = value.phase; } },
    async cancel() { calls.cancel++; return stopped; },
    async read() { calls.read++; return stopped; },
    failure(_row, error) { errors.push(error); },
    setTimer: timer, clearTimer() {}, createRecovery: recovery, ...overrides,
  });
  return { coordinator, observations, errors, calls, row: values[0], stopped,
    changeScope() { owner = "two"; values = [{ ...input(), durable: true }]; },
    handoff() { values = []; } };
}

test("two Stop clicks cancel once and leave the original message for an explicit edit", async () => {
  const f = coordinatorFixture();
  await Promise.all([f.coordinator.stop(f.row), f.coordinator.stop(f.row)]);
  assert.equal(f.calls.cancel, 1); assert.equal(f.row.text,"same text");
  assert.equal(f.observations[0].phase, "stopping"); assert.equal(f.observations.at(-1).phase, "cancelled");
  f.coordinator.destroy();
});

test("a status read started before Stop cannot undo its confirmation", async () => {
  let tick, answer;
  const f = coordinatorFixture({
    setTimer(fn) { tick = fn; return 1; },
    read: () => new Promise(resolve => { answer = resolve; }),
  });
  f.coordinator.schedule(); tick();
  await f.coordinator.stop(f.row);
  answer({ state: "accepted", phase: "running" });
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(f.observations.at(-1).phase, "cancelled");
  f.coordinator.destroy();
});

test("settled stops stop polling, but a removed retained input is rechecked", async () => {
  let tick, time = 10000;
  const f = coordinatorFixture({ now: () => time, setTimer(fn) { tick = fn; return 1; } });
  await f.coordinator.stop(f.row);
  time += 3000; tick();
  assert.equal(f.calls.read, 0);
  f.row.missing = true;
  f.coordinator.schedule(); tick();
  assert.equal(f.calls.read, 1);
  f.coordinator.destroy();
});

test("a full queue checks every receipt with bounded parallelism", async () => {
  let tick, time = 10000, active = 0, peak = 0;
  const seen = new Set(), pending = [];
  const values = Array.from({ length: 256 }, (_, i) => ({ ...input(String(i)), durable: true }));
  const f = coordinatorFixture({
    rows: () => values, now: () => time,
    setTimer(fn, delay) { tick = () => { time += delay; fn(); }; return 1; },
    read: row => new Promise(resolve => {
      peak = Math.max(peak, ++active); seen.add(row.id);
      pending.push(() => { active--; resolve(null); });
    }),
  });
  f.coordinator.schedule(); tick(); tick();
  assert(peak <= 8, String(peak));
  for (let i = 0; i < 40 && seen.size < values.length; i++) {
    pending.splice(0).forEach(finish => finish());
    await new Promise(resolve => setImmediate(resolve));
    tick();
  }
  assert.equal(seen.size, 256);
  assert(peak <= 8);
  f.coordinator.destroy();
  pending.splice(0).forEach(finish => finish());
});

test("late cancellation acknowledgements cannot restore text or mutate the next device", async () => {
  let resolve; const waiting = new Promise(done => resolve = done);
  const f = coordinatorFixture({ cancel: () => waiting });
  const operation = f.coordinator.stop(f.row); await new Promise(done => setImmediate(done));
  f.changeScope(); resolve(f.stopped); await operation;
  assert.equal(f.observations.length, 1); assert.deepEqual(f.errors, []);
  f.coordinator.destroy();
});

test("cancellation racing actual execution never duplicates an input into the composer", async () => {
  const f = coordinatorFixture({ cancel: async () => ({ id: "a", state: "accepted", phase: "cancelled",
    terminal: true, cancel_requested: true, executed: true }) });
  await f.coordinator.stop(f.row);
  assert.equal(f.observations.at(-1).executed, true);
  f.coordinator.destroy();
});

test("an unconfirmed stop retains identity without starting a replacement run", async () => {
  const f = coordinatorFixture({ cancel: async () => { throw new Error("connection lost"); } });
  await f.coordinator.stop(f.row);
  assert.equal(f.observations.at(-1).phase, "unconfirmed");
  assert.equal(f.errors.length, 1); f.coordinator.destroy();
});

test("history handoff does not abandon the cancellation of the original message", async () => {
  let release; const preparing = new Promise(resolve => release = resolve);
  const f = coordinatorFixture({ prepareCancel: () => preparing });
  const operation = f.coordinator.stop(f.row); await new Promise(resolve => setImmediate(resolve));
  f.handoff(); release(); await operation;
  assert.equal(f.calls.cancel,1,"the original ID is still cancelled after its provisional row disappears");
  f.coordinator.destroy();
});

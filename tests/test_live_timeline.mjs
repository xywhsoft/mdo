import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import test, { after, beforeEach } from "node:test";

const previous = { window: globalThis.window, document: globalThis.document };
const timers = new Map();
let timerId = 0;
const flush = () => new Promise(resolve => setImmediate(resolve));
async function settleReads(operation) {
  let finished = false;
  const result = Promise.resolve(operation).finally(() => { finished = true; });
  await flush();
  // Drive the real quiet recovery budget; do not wait on wall-clock timers.
  for (let i = 0; i < 16 && !finished; ++i) {
    const [id, timer] = [...timers][0] ?? [];
    assert(timer, "missing read recovery timer");
    timers.delete(id); timer.fn(); await flush();
  }
  assert(finished, "timeline read failed to settle");
  return result;
}
globalThis.window = Object.assign(new EventTarget(), {
  setTimeout(fn, delay) { timers.set(++timerId, { fn, delay }); return timerId; },
  clearTimeout(id) { timers.delete(id); },
});
globalThis.document = Object.assign(new EventTarget(), { hidden: false });
const { timelineStore, applyLiveTimeline, refreshSelectedTimeline, clearTimeline,
  selectTimeline, clearTimelineCache, isTransientTimelineError, watchTimelineRun } =
  await import("../app/web/js/features/chat/timeline-store.js");
const { liveConnection } = await import("../app/web/js/api/live.js");
const event = (id, fields = {}) => ({ event_id: id, kind: "model_text_delta", text: `part ${id}`, ...fields });
function packet(items, fields = {}) {
  return { type: "events", project_id: "qa", session_id: "a", items,
    next_cursor: items.at(-1)?.event_id ?? 0, latest_event_id: items.at(-1)?.event_id ?? 0, ...fields };
}
beforeEach(() => {
  clearTimeline(); clearTimelineCache(); timers.clear();
  timelineStore.setData({ projectId: "qa", sessionId: "a", cursor: 1,
    latestEventId: 1, historyLost: false, events: [event(1)] });
});
after(() => { clearTimeline(); Object.assign(globalThis, previous); });

const running = { id: "resume", project_id: "qa", session_id: "a", resume: true };
const quietTimer = () => [...timers].find(([, timer]) => timer.delay === 8000);
const epoch = "a".repeat(64);
function delta(items, cursor) {
  const json = JSON.stringify(items.map(item => ({ ...item, node_id: `a:${epoch}:${item.event_id}`,
    projection_epoch: epoch, aggregate_end_id: 0, content_hash: "0".repeat(64) })));
  return Response.json({ ok: true, data: { project_id: "qa", session_id: "a", epoch, delta: true,
    latest_event_id: cursor, next_cursor: cursor, next_before: 0, has_more: false, items_json: json,
    items_hash: createHash("sha256").update(json).digest("hex") } });
}

test("a silent connected subscription catches up during the run without waiting for completion", async t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  const select = t.mock.method(liveConnection, "select", () => {});
  timelineStore.setData({ ...timelineStore.get().data, epoch });
  watchTimelineRun({ ...running, id: "other", session_id: "b" });
  assert.equal(quietTimer(), undefined);
  watchTimelineRun(running);
  const [first] = quietTimer();
  applyLiveTimeline(packet([event(2, { kind: "compaction_start" })], { after: 1 }));
  assert.equal(timers.has(first), false);
  const [id, timer] = quietTimer();
  watchTimelineRun({ ...running });
  assert.equal(quietTimer()[0], id, "run list polling must not postpone the check");
  const fetch = t.mock.method(globalThis, "fetch", async (path, options) => {
    assert.match(path, /conversation\?after=2&epoch=/);
    assert.equal(options.method, "GET");
    return delta([event(3, { kind: "compaction_done" }), event(4, { kind: "tool_start" })], 4);
  });
  timers.delete(id); await timer.fn();
  assert.equal(fetch.mock.callCount(), 1);
  assert.equal(timelineStore.get().data.events.at(-1).kind, "tool_start");
  applyLiveTimeline(packet([event(4), event(5, { kind: "tool_done" })], { after: 3 }));
  assert.deepEqual(timelineStore.get().data.events.map(item => item.event_id), [1, 2, 3, 4, 5]);
  applyLiveTimeline(packet([event(7)], { after: 6 }));
  assert.equal(timelineStore.get().data.cursor, 5, "a missing batch must be replayed");
  assert.equal(select.mock.calls.at(-1).arguments[2](), 5);
  watchTimelineRun(null);
  assert.equal(quietTimer(), undefined);
});

test("a quiet check keeps newer volatile progress, including across hide and resume", async t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  timelineStore.setData({ ...timelineStore.get().data, epoch });
  watchTimelineRun(running);
  applyLiveTimeline(packet([event(6, {stream_first_id: 2, stream_volatile: true})]));
  document.hidden = true; document.dispatchEvent(new Event("visibilitychange"));
  assert.equal(quietTimer(), undefined);
  document.hidden = false; document.dispatchEvent(new Event("visibilitychange"));
  const [id, timer] = quietTimer();
  const fetch = t.mock.method(globalThis, "fetch", async () => delta([], 1));
  timers.delete(id); await timer.fn();
  assert.match(fetch.mock.calls[0].arguments[0], /conversation\?after=1&epoch=/);
  assert.equal(timelineStore.get().data.cursor, 6);
  assert.equal(timelineStore.get().data.events.at(-1).stream_volatile, true);
  assert.equal(timelineStore.get().data.syncError, null);
});

test("replay/live overlap is deduplicated without rewinding the cursor", () => {
  applyLiveTimeline(packet([event(1), event(2), event(3)]));
  applyLiveTimeline(packet([event(1), event(2)]));
  assert.deepEqual(timelineStore.get().data.events.map((item) => item.event_id), [1, 2, 3]);
  assert.equal(timelineStore.get().data.cursor, 3);
});

for (const hidden of [false, true])
test(`terminal run recovers a silent final batch (hidden=${hidden})`, async t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  t.mock.method(liveConnection, "select", () => {});
  timelineStore.setData({ ...timelineStore.get().data, epoch });
  watchTimelineRun(running);
  if (hidden) { document.hidden = true; document.dispatchEvent(new Event("visibilitychange")); }
  watchTimelineRun(null);
  if (hidden) {
    assert.equal(timers.size, 0);
    document.hidden = false; document.dispatchEvent(new Event("visibilitychange"));
  }
  // An acknowledgement at the old cursor does not contain the final reply.
  applyLiveTimeline(packet([], { after: 1, next_cursor: 1, latest_event_id: 1 }));
  const [id, check] = [...timers][0] ?? [];
  assert.ok(check && check.delay <= 2500, "lost the terminal reconciliation");
  const fetch = t.mock.method(globalThis, "fetch", async () => delta([event(2),
    event(3, { kind: "agent_done", success: true })], 3));
  timers.delete(id); await check.fn();
  assert.equal(fetch.mock.callCount(), 1);
  assert.equal(timelineStore.get().data.cursor, 3);
  assert.equal(timers.size, 0, "must not keep polling an idle conversation");
});

test("an already visible terminal event keeps the connected timeline idle", t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  t.mock.method(liveConnection, "select", () => {});
  watchTimelineRun({ ...running, terminal: false, agent_run_id: 9, started_at: 3 });
  applyLiveTimeline(packet([event(2, { kind: "agent_done", run_id: 9, time: 6 })]));
  watchTimelineRun(null);
  assert.equal(timers.size, 0);
});

test("an abandoned preview does not pin the final cursor or keep polling forever", async t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  t.mock.method(liveConnection, "select", () => {});
  timelineStore.setData({ ...timelineStore.get().data, epoch });
  watchTimelineRun(running);
  applyLiveTimeline(packet([event(6, { stream_first_id: 2, stream_volatile: true })]));
  watchTimelineRun(null);
  t.mock.method(globalThis, "fetch", async () => delta([], 1));
  const [id, check] = [...timers][0];
  timers.delete(id); await check.fn();
  assert.equal(timelineStore.get().data.cursor, 1);
  assert.deepEqual(timelineStore.get().data.events.map(e => e.event_id), [1]);
  assert.equal(timers.size, 0);
});

test("a duplicate live frame cannot abort gap recovery or hide known outstanding events", async t => {
  t.mock.method(liveConnection, "isConnected", () => true);
  timelineStore.setData({ ...timelineStore.get().data, epoch });
  applyLiveTimeline(packet([event(2)], { after: 1, latest_event_id: 5 }));
  const [id, check] = [...timers][0];
  let finish;
  t.mock.method(globalThis, "fetch", () => new Promise(resolve => { finish = resolve; }));
  timers.delete(id);
  const pending = check.fn(); await flush();
  const old = timelineStore.get().data;
  applyLiveTimeline(packet([event(2)], { after: 1 }));
  assert.equal(timelineStore.get().data, old);
  finish(delta([event(3), event(4), event(5)], 5));
  await pending;
  assert.equal(timelineStore.get().data.cursor, 5);
  assert.equal(timelineStore.get().data.syncing, false);
});

test("partial live batches retain the known end of this epoch", () => {
  applyLiveTimeline(packet([event(2)], { after: 1, latest_event_id: 5 }));
  applyLiveTimeline(packet([event(3)], { after: 2 }));
  assert.equal(timelineStore.get().data.latestEventId, 5);
  assert.equal(timelineStore.get().data.syncing, true);
});

test("temporary background read failures retain messages and back off without error cards", async () => {
  const oldFetch = globalThis.fetch;
  globalThis.fetch = async () => { throw new TypeError("offline"); };
  try {
    await settleReads(refreshSelectedTimeline());
    assert.equal(timelineStore.get().status, "ready");
    assert.equal(timelineStore.get().error, null);
    assert.equal(timelineStore.get().data.events[0].text, "part 1");
    const first = [...timers.values()].find(timer => timer.delay === 5000);
    assert.ok(first); await settleReads(first.fn());
    assert.ok([...timers.values()].some(timer => timer.delay === 10000));
  } finally { globalThis.fetch = oldFetch; }
});

test("an unchanged successful replay clears a previous read error", async () => {
  const oldFetch = globalThis.fetch;
  timelineStore.setError(new Error("previous read failed"));
  globalThis.fetch = async () => Response.json({ ok: true,
    data: { items: [], next_cursor: 1, latest_event_id: 1 } });
  try {
    await refreshSelectedTimeline();
    assert.equal(timelineStore.get().status, "ready");
    assert.equal(timelineStore.get().error, null);
    assert.equal(timelineStore.get().data.events.length, 1);
  } finally { globalThis.fetch = oldFetch; }
});

for (const code of ["network_error", "remote_timeout"])
test(`cold timeline loading recovers ${code} and then restores its history`, async () => {
  const oldFetch = globalThis.fetch;
  let offline = true;
  globalThis.fetch = async path => {
    if (offline) throw code === "network_error" ? new TypeError("offline")
      : Object.assign(new Error("Remote request deadline exceeded"), { code });
    if (path.includes("/conversation?")) return Response.json({ ok: false,
      error: { code: "route_not_found" } }, { status: 404 });
    return Response.json({ ok: true, data: path.includes("/turns?")
      ? { items: [{ first_event_id: 1, end_event_id: 1 }], latest_event_id: 1, has_more: false }
      : { items: path.includes("after=0") ? [event(1)] : [], next_cursor: 1, latest_event_id: 1 } });
  };
  try {
    await settleReads(selectTimeline("qa", "cold"));
    assert.equal(timelineStore.get().status, "ready");
    assert.equal(timelineStore.get().data.initializing, true);
    const retry = [...timers.values()].find(timer => timer.delay === 5000);
    assert.ok(retry);
    offline = false; await retry.fn();
    assert.equal(timelineStore.get().data.initializing, false);
    assert.equal(timelineStore.get().data.cursor, 1);
    assert.equal(timelineStore.get().data.events[0].text, "part 1");
  } finally { globalThis.fetch = oldFetch; }
});

test("permanent permission failures remain visible instead of being retried silently", async () => {
  const oldFetch = globalThis.fetch;
  globalThis.fetch = async () => Response.json({ ok: false,
    error: { code: "access_denied", message: "No permission" } }, { status: 403 });
  try {
    await selectTimeline("qa", "denied");
    assert.equal(timelineStore.get().status, "error");
    assert.equal(timelineStore.get().error.code, "access_denied");
    assert.equal(timers.size, 0);
    assert.equal(isTransientTimelineError({ status: 429 }), true);
    assert.equal(isTransientTimelineError({ status: 403 }), false);
  } finally { globalThis.fetch = oldFetch; }
});

test("a newer push prevents an in-flight HTTP fallback overwriting it", async () => {
  let resolve;
  const oldFetch = globalThis.fetch;
  globalThis.fetch = () => new Promise((done) => { resolve = done; });
  try {
    const request = refreshSelectedTimeline();
    await flush();
    applyLiveTimeline(packet([event(2)]));
    resolve(Response.json({ ok: true, data: { items: [event(2, { text: "stale" })],
      next_cursor: 2, latest_event_id: 2 } }));
    await request;
    assert.equal(timelineStore.get().data.events.at(-1).text, "part 2");
  } finally { globalThis.fetch = oldFetch; }
});

test("intentional clear removes its range but additional streaming never evicts earlier messages", () => {
  applyLiveTimeline(packet([event(2, { kind: "history_truncated", source_event_id: 1 }), event(3)]));
  assert.deepEqual(timelineStore.get().data.events.map((item) => item.event_id), [2, 3]);
  applyLiveTimeline(packet(Array.from({ length: 650 }, (_, i) => event(i + 4))));
  assert.equal(timelineStore.get().data.events.length, 652);
  assert.equal(timelineStore.get().data.historyLost, false);
});

test("wrong session and malformed cursors cannot mutate the timeline", () => {
  applyLiveTimeline(packet([event(2)], { session_id: "b" }));
  applyLiveTimeline(packet([event(2)], { next_cursor: -1 }));
  applyLiveTimeline(packet([event(2)], { latest_event_id: 1 }));
  assert.equal(timelineStore.get().data.cursor, 1);
});

import assert from "node:assert/strict";
import test from "node:test";

import { createDraftStore } from "../app/web/js/features/chat/draft-store.js";
import { createSubmissionController } from "../app/web/js/features/chat/submission-controller.js";

function slowSession() {
  const input = [], requests = [], confirmed = [], reviews = [], gates = [];
  let target = "one";
  const controller = createSubmissionController({
    draftStore: { submissions: () => [] },
    promptQueue: {
      stamp: () => target,
      admit(_project, _session, item) {
        requests.push([item.id, item.profile.model_id]);
        return new Promise((resolve, reject) => gates.push({ resolve, reject }));
      },
    },
    onBuffered: (_key, item) => input.push(item.id),
    onPersisted: (_key, item) => confirmed.push(item.id),
    onPromoted() {},
    onReview: (_key, item) => reviews.push(item.id),
  });
  const profile = { model_id: "original" };
  return { input, requests, confirmed, gates, reviews, controller, profile,
    switchTarget: () => { target = "two"; },
    send: id => controller.submit("p/s", "next", [], false, profile, id, true) };
}

test("rapid text sends release immediately and preserve order and frozen profiles across slow receipts", async () => {
  const f = slowSession();
  const sends = ["a", "b", "c"].map(f.send);
  f.profile.model_id = "changed";
  assert.deepEqual(f.input, ["a", "b", "c"]);
  assert.deepEqual(f.controller.buffered("p/s").map(item => item.id), f.input);
  for (const [i, id] of f.input.entries()) {
    assert.equal(f.requests.length, i + 1);
    assert.deepEqual(f.requests[i], [id, "original"]);
    f.gates[i].resolve();
    assert.equal(await sends[i], true);
  }
  assert.deepEqual(f.confirmed, f.input);
  assert.equal(f.controller.hasInFlight(), false);
});

test("lost admission holds later sends and review keeps the original id", async () => {
  const f = slowSession();
  const first = f.send("a"), second = f.send("b");
  f.gates[0].reject(Object.assign(new Error("lost"), { queueAdmissionUncertain: true }));
  assert.equal(await first, false);
  await assert.rejects(second, { notQueued: true });
  assert.deepEqual(f.reviews, ["a"]);
  assert.equal(f.controller.needsReview("p/s"), true);
  const review = f.controller.review("p/s");
  assert.deepEqual(f.requests.map(row => row[0]), ["a", "a"]);
  f.gates[1].resolve();
  assert.equal(await review, true);
  assert.deepEqual(f.confirmed, ["a"]);
});

test("pending text cannot be sent to a replacement device or overtake a rejected message", async () => {
  for (const changed of [true, false]) {
    const f = slowSession();
    const result = Promise.allSettled([f.send("a"), f.send("b")]);
    if (changed) {
      f.switchTarget();
      assert.deepEqual(f.controller.buffered("p/s"), []);
      f.gates[0].resolve();
    } else f.gates[0].reject(Object.assign(new Error("full"), { status: 422 }));
    const [a, b] = await result;
    assert.equal(a.status, "rejected");
    assert.equal(b.reason.notQueued, true);
    assert.equal(f.requests.length, 1);
    assert.equal(f.confirmed.length, 0);
    assert.equal(f.controller.hasInFlight(), false);
  }
});

test("a fresh send goes straight to the queue with its original priority and profile", async () => {
  let finish;
  const calls = [];
  const controller = createSubmissionController({
    draftStore: { submissions: () => [] },
    promptQueue: {
      admit(project, session, item) {
        calls.push([project, session, structuredClone(item)]);
        return new Promise(resolve => { finish = resolve; });
      },
    },
    onPersisted: () => calls.push("accepted"),
    onPromoted: () => calls.push("queued"),
  });
  const profile = { model_id: "first", reasoning_effort: "high", permission_profile: "balanced" };
  const result = controller.submit("p/s", "ordinary message", [], false, profile, "fixed-id");
  assert.equal(calls.length, 1);
  profile.model_id = "second";
  finish();
  assert.equal(await result, true);
  assert.equal(calls[0][2].interrupt, false);
  assert.equal(calls[0][2].profile.model_id, "first");
  assert.deepEqual(calls.slice(1), ["accepted", "queued"]);
});

test("a full queue rejects the send immediately without any capacity wait", async () => {
  const error = Object.assign(new Error("queue full"), { status: 422, code: "queue_full" });
  const controller = createSubmissionController({
    draftStore: { submissions: () => [] },
    promptQueue: { admit: async () => { throw error; } },
  });
  await assert.rejects(controller.submit("p/s", "keep this text", [], false, null, "fixed-id"), error);
  assert.equal(controller.hasCapacityWaits(), false);
});

test("an uncertain send retries with the same ID and priority", async () => {
  const attempts = [];
  const controller = createSubmissionController({
    draftStore: { submissions: () => [] },
    promptQueue: {
      async admit(_project, _session, item) {
        attempts.push([item.id, item.interrupt]);
        if (attempts.length === 1) throw new Error("connection closed");
      },
      async select() {},
      find: () => null,
      receipt: async () => null,
    },
    onPersisted() {},
    onPromoted() {},
    onReview() {},
  });
  assert.equal(await controller.submit("p/s", "ordinary message", [], false, null, "fixed-id"), false);
  assert.equal(await controller.review("p/s"), true);
  assert.deepEqual(attempts, [["fixed-id", false], ["fixed-id", false]]);
});

test("a queued ID with a changed profile cannot acknowledge a draft intent", async () => {
  const profile = { model_id: "ornith-1.5-35b",
    reasoning_effort: "high", permission_profile: "balanced" };
  const intent = { id: "c".repeat(32), text: "profiled prompt",
    attachments: [], interrupt: false, state: "posting", profile };
  const reviews = [];
  let removed = false;
  const controller = createSubmissionController({
    draftStore: {
      ensureLoaded: async () => true,
      refreshSessionSubmissions: async () => true,
      submissions: () => [intent],
      removeSessionSubmission: async () => { removed = true; return true; },
    },
    promptQueue: {
      find: () => ({ id: intent.id, text: intent.text,
        attachments: [], priority: false, state: "pending",
        profile: { ...profile, reasoning_effort: "low" } }),
    },
    onPersisted() {}, onPromoted() {}, onConsumed() {},
    onReview(_key, item) { reviews.push(item.id); },
    onRestored() {}, onChange() {},
  });
  assert.equal(await controller.reconcile("default/profiled"), false);
  assert.deepEqual(reviews, [intent.id]);
  assert.equal(removed, false);
});

test("a new send cannot overtake an older intent awaiting review", async () => {
  const legacy = { id: "e".repeat(32), text: "previous", attachments: [],
    interrupt: false, state: "posting" };
  let posts = 0, reviews = 0;
  const controller = createSubmissionController({
    draftStore: { submissions: () => [legacy], refreshSessionSubmissions: async () => true },
    promptQueue: { newId: () => "f".repeat(32), hasStaged: () => false,
      admit: async () => { ++posts; } },
    onChange() {}, onReview: () => { ++reviews; },
  });
  await assert.rejects(controller.submit("default/thread", "new", [], false));
  assert.equal(posts, 0);
  assert.equal(reviews, 1);
});

test("a legacy draft read adopts a peer claim without posting again", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const key = "default/peer-observed";
  const item = { id: "9".repeat(32), text: "peer saved",
    attachments: [], interrupt: false, state: "prepared" };
  let remote = { revision: 0, text: "", attachments: [],
    run_admission_uncertain: false, submissions: [] };
  let posts = 0;
  globalThis.window = { setTimeout: () => 0, clearTimeout() {},
    addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "POST") posts += 1;
    return Response.json({ ok: true, data: structuredClone(remote) });
  };
  try {
    const draftStore = createDraftStore({ onRestore() {}, onError() {},
      onSaved() {} });
    draftStore.select(key);
    assert.equal(await draftStore.ensureLoaded(key), true);
    assert.equal(draftStore.appendSubmission(key, item), true);
    remote = { ...remote, revision: 1,
      submissions: [{ ...item, state: "posting" }] };
    assert.equal(await draftStore.refreshSessionSubmissions(key), true);
    assert.equal(draftStore.submissions(key)[0]?.state, "posting");
    assert.equal(posts, 0);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("an in-flight composer clear is not undone by an older draft response", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const key = "default/inflight-clear";
  const item = { id: "8".repeat(32), text: "already submitted",
    attachments: [], interrupt: false, state: "prepared" };
  const oldDraft = { revision: 1, text: item.text, attachments: [],
    run_admission_uncertain: false, submissions: [item] };
  let resolvePut;
  let putStarted;
  const started = new Promise((resolve) => { putStarted = resolve; });
  let displayed = "";
  globalThis.window = { setTimeout: () => 0, clearTimeout() {},
    addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: structuredClone(oldDraft) });
    assert.equal(options.method, "PUT");
    putStarted();
    return new Promise((resolve) => { resolvePut = resolve; });
  };
  try {
    const draftStore = createDraftStore({ onRestore(text) { displayed = text; },
      onError() {}, onSaved() {} });
    draftStore.select(key);
    assert.equal(await draftStore.ensureLoaded(key), true);
    draftStore.edit(key, "", [], true);
    displayed = "";
    const saving = draftStore.flush(key);
    await started;
    const refreshing = draftStore.refreshSessionSubmissions(key);
    assert.equal(draftStore.text(key), "");
    assert.equal(displayed, "");
    resolvePut(Response.json({ ok: true, data: {
      ...oldDraft, revision: 2, text: "" } }));
    assert.equal(await saving, true);
    await refreshing;
    assert.equal(draftStore.text(key), "");
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("an accepted receipt confirms a submitter after its draft intent was consumed", async () => {
  const key = "default/consumed-before-ack";
  const item = { id: "a".repeat(32), text: "already accepted",
    attachments: [], interrupt: false, state: "prepared" };
  let persisted = 0;
  let reviewed = 0;
  const controller = createSubmissionController({
    draftStore: {
      capture() {}, appendSubmission() { return true; },
      async flush() { return false; },
      async refreshSessionSubmissions() { return true; },
      submissions() { return []; },
    },
    promptQueue: {
      newId() { return item.id; },
      async select() {}, find() { return null; },
      async receipt() { return { id: item.id, state: "accepted",
        run_id: "run-accepted" }; },
    },
    onPersisted() { persisted += 1; }, onPromoted() {},
    onReview() { reviewed += 1; }, onRestored() {}, onChange() {},
  });
  assert.equal(await controller.submit(key, item.text, [], false), true);
  assert.equal(persisted, 1);
  assert.equal(reviewed, 0);
});

test("a late receipt clears the original input after an initially uncertain submit", async () => {
  const key = "default/late-receipt";
  const id = "b".repeat(32);
  let accepted = false;
  let persisted = 0;
  let reviewed = 0;
  const controller = createSubmissionController({
    draftStore: {
      capture() {}, appendSubmission() { return true; },
      async flush() { return false; },
      async ensureLoaded() { return true; },
      async refreshSessionSubmissions() { return true; },
      isSubmissionDurable() { return false; },
      submissions() { return []; },
    },
    promptQueue: {
      newId() { return id; }, async select() {},
      find() { return null; },
      async receipt() { return accepted ? { id, state: "accepted",
        run_id: "run-late" } : null; },
    },
    onPersisted() { persisted += 1; }, onPromoted() {},
    onReview() { reviewed += 1; }, onRestored() {}, onChange() {},
  });
  assert.equal(await controller.submit(key, "late acknowledgement", [], false), false);
  assert.equal(persisted, 0);
  assert.equal(reviewed, 1);
  await assert.rejects(controller.submit(key, "late acknowledgement", [], false));
  accepted = true;
  assert.equal(await controller.reconcile(key), true);
  assert.equal(persisted, 1);
  assert.equal(await controller.reconcile(key), true);
  assert.equal(persisted, 1);
});

test("review restores text after removing an uncertain submission", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const key = "default/review-restore";
  const item = { id: "e".repeat(32), text: "restore me", attachments: [],
    interrupt: false, state: "posting" };
  let remote = { revision: 1, text: item.text, attachments: [],
    run_admission_uncertain: false, submissions: [item] };
  let restored;
  globalThis.window = { setTimeout: () => 0, clearTimeout() {},
    addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "DELETE") {
      remote = { ...remote, revision: remote.revision + 1, text: "",
        submissions: [] };
    } else if (options.method === "PUT") {
      const body = JSON.parse(options.body);
      assert.equal(body.revision, remote.revision);
      remote = { ...remote, ...body, revision: remote.revision + 1 };
    }
    return Response.json({ ok: true, data: structuredClone(remote) });
  };
  try {
    const draftStore = createDraftStore({ onRestore() {}, onError() {},
      onSaved() {} });
    draftStore.select(key);
    assert.equal(await draftStore.ensureLoaded(key), true);
    const controller = createSubmissionController({ draftStore,
      promptQueue: { async select() {}, find() { return null; },
        async receipt() { return null; } },
      onPersisted() {}, onPromoted() {}, onReview() {},
      onRestored(_key, value) { restored = value; }, onChange() {},
    });
    assert.equal(await controller.review(key), true);
    assert.equal(restored.text, item.text);
    assert.equal(draftStore.text(key), item.text);
    assert.equal(await draftStore.flush(key), true);
    assert.equal(remote.text, item.text);
    assert.deepEqual(remote.submissions, []);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("a recovered staged predecessor holds later submissions until continued", async () => {
  const key = "default/recovered";
  const later = { id: "2".repeat(32), text: "later", attachments: [],
    interrupt: false, state: "prepared" };
  const saved = [later];
  const queue = [{ id: "1".repeat(32), text: "earlier", attachments: [],
    priority: false, state: "staged" }];
  let posts = 0;
  const draftStore = {
    submissions() { return [...saved]; },
    async ensureLoaded() { return true; },
    async refreshSessionSubmissions() { return true; },
    async changeSessionSubmissionState(_key, id, state) {
      const item = saved.find((candidate) => candidate.id === id);
      if (!item) return false;
      item.state = state;
      return true;
    },
    async removeSessionSubmission(_key, id) {
      const index = saved.findIndex((item) => item.id === id);
      if (index < 0) return false;
      saved.splice(index, 1);
      return true;
    },
  };
  const promptQueue = {
    hasStaged() { return queue.some((item) => item.state === "staged"); },
    receipt() { return null; },
    find(_project, _session, id) {
      return queue.find((item) => item.id === id);
    },
    async admit(_project, _session, item) {
      posts += 1;
      queue.push({ id: item.id, text: item.text,
        attachments: item.attachments, priority: item.interrupt,
        state: "pending" });
      return item.id;
    },
  };
  const controller = createSubmissionController({ draftStore, promptQueue,
    onPersisted() {}, onPromoted() {}, onReview() {},
    onRestored() {}, onChange() {},
  });
  await controller.reconcile(key);
  assert.equal(posts, 0);
  assert.deepEqual(saved, [later]);
  queue[0].state = "pending";
  await controller.pump(key);
  assert.equal(posts, 1);
  assert.deepEqual(queue.map((item) => item.text), ["earlier", "later"]);
  assert.deepEqual(queue.map((item) => item.state), ["pending", "pending"]);
  assert.deepEqual(saved, []);
});

test("polling an uncertain queue admission asks for review only once", async () => {
  const first = { id: "a".repeat(32), text: "uncertain", attachments: [],
    interrupt: false, state: "posting" };
  let reviews = 0;
  const controller = createSubmissionController({
    draftStore: {
      async ensureLoaded() { return true; },
      async refreshSessionSubmissions() { return true; },
      submissions() { return [first]; },
    },
    promptQueue: { find() { return null; }, receipt() { return null; } },
    onPersisted() {}, onPromoted() {}, onReview() { reviews += 1; },
    onRestored() {}, onChange() {},
  });
  assert.equal(await controller.reconcile("default/uncertain"), false);
  assert.equal(await controller.reconcile("default/uncertain"), false);
  assert.equal(reviews, 1);
});

test("a second tab does not warn or enqueue while another tab claims the intent", async () => {
  const key = "default/claimed-elsewhere";
  const prepared = { id: "f".repeat(32), text: "one intent",
    attachments: [], interrupt: false, state: "prepared" };
  let current = prepared;
  let posts = 0;
  let reviews = 0;
  const controller = createSubmissionController({
    draftStore: {
      async refreshSessionSubmissions() { return true; },
      submissions() { return [current]; },
      async changeSessionSubmissionState() {
        current = { ...prepared, state: "posting" };
        return false;
      },
    },
    promptQueue: {
      hasStaged() { return false; },
      async admit() { posts += 1; },
    },
    onPersisted() {}, onPromoted() {}, onReview() { reviews += 1; },
    onRestored() {}, onChange() {},
  });
  await controller.pump(key);
  assert.equal(posts, 0);
  assert.equal(reviews, 0);
});

test("a consumed queue receipt releases only its matching saved intent", async () => {
  const key = "default/consumed";
  const items = [
    { id: "a".repeat(32), text: "already run", attachments: [],
      interrupt: false, state: "posting" },
    { id: "b".repeat(32), text: "next", attachments: [],
      interrupt: false, state: "prepared" },
  ];
  const staged = [];
  const consumed = [];
  let done;
  const promoted = new Promise((resolve) => { done = resolve; });
  const draftStore = {
    async ensureLoaded() { return true; },
    async refreshSessionSubmissions() { return true; },
    submissions() { return [...items]; },
    async removeSessionSubmission(_key, id) {
      const index = items.findIndex((item) => item.id === id);
      if (index < 0) return false;
      items.splice(index, 1);
      return true;
    },
    async changeSessionSubmissionState(_key, id, state) {
      const item = items.find((candidate) => candidate.id === id);
      if (!item) return false;
      item.state = state;
      return true;
    },
  };
  const promptQueue = {
    find(_project, _session, id) {
      return staged.find((item) => item.id === id) ?? null;
    },
    receipt(_project, _session, id) {
      return id === "a".repeat(32)
        ? { id, state: "accepted", run_id: "run-accepted" } : null;
    },
    hasStaged() { return false; },
    async admit(_project, _session, item) {
      staged.push({ id: item.id, text: item.text,
        priority: item.interrupt, attachments: item.attachments,
        state: "pending" });
      return item.id;
    },
  };
  const controller = createSubmissionController({ draftStore, promptQueue,
    onConsumed(_key, receipt) { consumed.push(receipt.run_id); },
    onPromoted() { done(); }, onReview() { throw new Error("unexpected review"); },
    onChange() {},
  });
  assert.equal(await controller.reconcile(key), true);
  await promoted;
  assert.deepEqual(consumed, ["run-accepted"]);
  assert.deepEqual(staged.map((item) => item.text), ["next"]);
  assert.deepEqual(items, []);
});

test("receipt read failure cannot turn review into a duplicate queue POST", async () => {
  const first = { id: "c".repeat(32), text: "possibly run", attachments: [],
    interrupt: false, state: "posting" };
  const second = { id: "d".repeat(32), text: "later", attachments: [],
    interrupt: false, state: "prepared" };
  let retries = 0;
  let reviews = 0;
  const controller = createSubmissionController({
    draftStore: { submissions() { return [first, second]; } },
    promptQueue: {
      async select() {}, find() { return null; },
      async receipt() { throw { status: 503, code: "queue_unavailable" }; },
      async admit() { retries += 1; },
    },
    onReview() { reviews += 1; }, onChange() {},
  });
  assert.equal(await controller.review("default/uncertain"), false);
  assert.equal(retries, 0);
  assert.equal(reviews, 1);
});

for (const modern of [false, true]) test(modern
  ? "confirmed capacity wait survives reload and drains in order when space opens"
  : "older peers keep the explicit review path for queue rejection", async () => {
  const key = "default/rejected";
  const items = [
    { id: "a".repeat(32), text: "first", attachments: [],
      interrupt: false, state: "prepared" },
    { id: "b".repeat(32), text: "second", attachments: [],
      interrupt: false, state: "prepared" },
  ];
  const queue = [];
  const reviews = [];
  let posts = 0;
  let capacity = modern ? true : null;
  let completed;
  const done = new Promise((resolve) => { completed = resolve; });
  const draftStore = {
    submissions() { return [...items]; },
    async ensureLoaded() { return true; },
    async refreshSessionSubmissions() { return true; },
    async changeSessionSubmissionState(_key, id, state) {
      const item = items.find((candidate) => candidate.id === id);
      if (!item) return false;
      item.state = state;
      return true;
    },
    async removeSessionSubmission(_key, id) {
      const index = items.findIndex((item) => item.id === id);
      if (index < 0) return false;
      items.splice(index, 1);
      return true;
    },
  };
  const promptQueue = {
    async select() {},
    capacityFor() { return capacity; },
    hasStaged() { return false; },
    receipt() { return null; },
    find(_project, _session, id) {
      return queue.find((item) => item.id === id);
    },
    async admit(_project, _session, item) {
      posts += 1;
      if (posts === 1) {
        if (modern) capacity = false;
        throw { status: 422, code: "queue_full" };
      }
      queue.push({ id: item.id, text: item.text, attachments: [],
        priority: item.interrupt, state: "pending" });
      return item.id;
    },
  };
  const options = { draftStore, promptQueue,
    onPersisted() {}, onPromoted() {
      if (queue.length === 2) completed();
    },
    onReview(_key, item) { reviews.push(item.state); },
    onRestored() {}, onChange() {},
  };
  const controller = createSubmissionController(options);
  await controller.pump(key);
  assert.deepEqual(items.map((item) => item.state),
    [modern ? "waiting_capacity" : "rejected", "prepared"]);
  assert.deepEqual(reviews, modern ? [] : ["rejected"]);
  const reloaded = createSubmissionController(options);
  assert.equal(await reloaded.reconcile(key), modern);
  assert.equal(posts, 1);
  if (modern) {
    assert.equal(reloaded.hasCapacityWaits(), true);
    await reloaded.refreshCapacityWaits("default/another-session");
    assert.equal(posts, 1);
    capacity = true;
    await reloaded.refreshCapacityWaits("default/another-session");
  } else assert.equal(await reloaded.review(key), true);
  await done;
  assert.equal(posts, 3);
  assert.deepEqual(queue.map(({ id, text }) => [id, text]),
    [["a".repeat(32), "first"], ["b".repeat(32), "second"]]);
  assert.deepEqual(items, []);
});

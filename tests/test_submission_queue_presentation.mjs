import assert from "node:assert/strict";
import test from "node:test";
import { TestElement, testDocument } from "./helpers/extension-dom.mjs";
import { createSubmissionTimeline } from "../app/web/js/features/chat/submission-timeline.js";
import { createPromptQueue } from "../app/web/js/features/chat/prompt-queue.js";

const id = char => char.repeat(32);
const message = (char, text = char) => ({ id: id(char), text, state: "pending", attachments: [], priority: false });
const tick = () => new Promise(resolve => setImmediate(resolve));
class QueueElement extends TestElement {
  matches(selector) {
    return selector.startsWith("#") ? this.id === selector.slice(1) : super.matches(selector);
  }
  get lastElementChild() { return this.children.at(-1); }
  insertBefore(node, before) {
    if (before == null) this.append(node);
    else {
      assert(this.children.includes(before), "insertBefore must target a connected child");
      super.insertBefore(node, before);
    }
  }
}
function fixture(context) {
  globalThis.document = testDocument();
  document.createElement = tag => new QueueElement(tag);
  globalThis.window = Object.assign(new EventTarget(), { setTimeout, clearTimeout });
  const host = new QueueElement("section"), conversation = new QueueElement("ol"), pending = new QueueElement("div");
  pending.ownerDocument = document;
  host.append(conversation); document.body.append(host, pending);
  let view, active = false, route = { projectId: "default", sessionId: "one" }, drafts = [], events = [], retries = 0;
  let storageWaitKey = "";
  const data = { items: [], managed: true, paused: false, error: "", revision: 1, actions: [] }, writes = [];
  context.mock.method(globalThis, "fetch", async (url, options) => {
    if (options.method === "DELETE") {
      writes.push(options.method);
      data.items = data.items.filter(item => item.id !== url.split("/").at(-1));
      data.revision++;
    } else assert.equal(options.method, "GET", "presentation must not submit messages");
    return Response.json({ ok: true, data });
  });
  const queue = createPromptQueue({ container: pending,
    navigation: { get: () => route, subscribe() {} },
    isRunActive: () => active, stagedEntries: () => drafts.map(item => ({ ...item, staged: true })),
    storageWaitKey: () => storageWaitKey,
    isMessagePresented: value => view?.isPresented(value) ?? false,
    onUpdated: () => view?.render(), onRetry: () => { retries++; },
    onRemoved: (_key, item) => view.forget(item.id),
  });
  view = createSubmissionTimeline({ container: conversation, host, scope: () => "local",
    onPresentationChange: () => queue.render(),
    snapshot: () => ({ ...route, active, entries: [...queue.snapshot(route.projectId, route.sessionId).items ?? [], ...drafts],
      events, paused: data.paused, error: data.error, storageWaitKey }),
  });
  context.after(() => view.destroy());
  return { queue, view, conversation, pending, data, writes,
    active(value) { active = value; view.render(); queue.render(); },
    storageWait(value) { storageWaitKey = value; view.render(); queue.render(); },
    drafts(value) { drafts = value; view.render(); queue.render(); },
    events(value) { events = value; view.render(); },
    route(value) { route = value; }, retries: () => retries,
    async load() { await queue.select(route.projectId, route.sessionId); },
    shown() { return pending.querySelectorAll("li").map(node => node.dataset.queueItemId); } };
}

test("refresh and removing the head reuse and renumber the surviving controls", async context => {
  const f = fixture(context);
  f.active(true);
  f.data.items = [message("a"), message("b"), message("c")];
  await f.load();
  const before = f.pending.querySelectorAll("li");
  assert.equal(before.length, 3);
  const create = document.createElement;
  let rebuilt = 0;
  document.createElement = tag => { if (tag === "li") rebuilt++; return create(tag); };
  f.queue.render();
  f.data.items.shift();
  f.data.revision++;
  await f.load();
  const after = f.pending.querySelectorAll("li");
  assert.equal(after[0], before[1]);
  assert.equal(after[1], before[2]);
  assert.equal(after[0].querySelectorAll("button").at(-1).dataset.queueIndex, "0");
  assert.equal(rebuilt, 0);
});

test("the first message leaves the pending view before and after queue admission", async context => {
  const f = fixture(context), first = message("a", "first prompt");
  f.view.begin({ ...first, projectId: "default", sessionId: "one" });
  f.drafts([first]);
  assert.equal(f.conversation.children.length, 2);
  assert.equal(f.pending.hidden, true);
  f.data.items = [first]; f.drafts([]); await f.load();
  assert.equal(f.pending.hidden, true);
  assert.equal(f.queue.snapshot("default", "one").items.length, 1, "durable dispatch state is retained");
  assert.deepEqual(f.writes, []);
});

test("a stopped message already in chat does not leave a paused pending-message panel", async context => {
  const f=fixture(context),first={...message('a','stopped first prompt'),state:'cancelled'};
  f.data.items=[first];f.data.paused=true;f.data.error='queue_stopped';await f.load();
  f.view.status(first.id,{state:'cancelled',phase:'cancelled',terminal:true,cancel_requested:true,executed:false});
  f.queue.render();
  assert.equal(f.conversation.children.length,2);
  assert.equal(f.pending.hidden,true);
  assert.equal(f.queue.peek("default","one"),null);
  assert.equal(f.queue.hasUnsettled("default","one"),false);
  assert.equal(f.queue.find("default","one",first.id).state,"cancelled");
  assert.deepEqual(f.writes,[]);
});

test("new-session draft migration keeps the initial prompt in just one place", async context => {
  const f = fixture(context), first = message("a", "new session prompt");
  f.route({ projectId: "default", sessionId: "" });
  f.view.begin({ ...first, projectId: "default", sessionId: "" });
  f.drafts([first]);
  assert.equal(f.pending.hidden, true);
  f.route({ projectId: "default", sessionId: "created" });
  f.data.items = [first]; f.drafts([]); await f.load();
  f.view.bindProject("default", "created");
  assert.equal(f.view.isPresented(first.id), true);
  assert.equal(f.conversation.children.length, 2);
  assert.equal(f.pending.hidden, true);
  assert.deepEqual(f.writes, []);
});

test("steering preparation describes the new instruction instead of waiting for the old answer", async context => {
  const f = fixture(context), input = { ...message("a", "New instruction"), priority: true };
  f.data.items = [input]; await f.load(); f.active(true);
  assert.equal(f.view.isPresented(input.id), true);
  assert.equal(f.pending.hidden, true);
  assert.match(f.conversation.querySelector(".submission-status").textContent, /正在应用新指令/);
  assert.deepEqual(f.writes, []);
});

test("the remaining queue describes a steering handoff while cancellation settles", async context => {
  const f = fixture(context); f.active(true);
  f.data.items = [{ ...message("a"), priority: true }, message("b")]; await f.load();
  assert.equal(f.pending.querySelector(".prompt-queue-waiting").textContent, "submission.steering");
  assert.deepEqual(f.writes, []);
});

test("a disk-full wait replaces the steering label without sending again", async context => {
  const f = fixture(context);
  f.data.items = [{ ...message("a"), state: "sending", priority: true }, message("b")];
  await f.load();
  f.active(true);
  f.storageWait("recovery.waiting.diskFull");
  const status = f.conversation.querySelector(".submission-status");
  assert.equal(status.textContent, "recovery.waiting.diskFull");
  assert.equal(f.pending.querySelector(".prompt-queue-waiting").textContent, "recovery.waiting.diskFull");
  f.storageWait("");
  assert.match(status.textContent, /正在应用新指令/);
  assert.deepEqual(f.writes, []);
});

test("capacity waits and drafts behind them have distinct statuses without duplicating chat rows", async context => {
  const f = fixture(context);
  const first = { ...message("a"), state: "waiting_capacity" };
  const later = { ...message("b"), state: "prepared", waitingPredecessor: true };
  f.active(true);
  f.drafts([first, later]);
  assert.deepEqual(f.pending.querySelectorAll(".prompt-queue-state").map(node => node.textContent),
    ["queue.waitingCapacity", "queue.waitingPredecessor"]);
  f.active(false);
  assert.deepEqual(f.shown(), [later.id]);
  assert.equal(f.conversation.querySelector(".submission-status").textContent, "queue.waitingCapacity");
  assert.deepEqual(f.writes, []);
});

test("later messages stay editable in the queue and move into chat on their own turn", async context => {
  const f = fixture(context); f.data.items = [message("a"), message("b"), message("c")];
  await f.load();
  assert.equal(f.view.isPresented(id("a")), true);
  assert.deepEqual(f.shown(), [id("b"), id("c")]);
  f.active(true); f.data.items[0].state = "sending"; await f.load();
  f.events([{ kind: "agent_start", queue_item_id: id("a") }]);
  assert.deepEqual(f.shown(), [id("b"), id("c")], "a lagging queue read cannot repeat durable history");
  f.data.items.shift(); await f.load(); f.active(false);
  assert.equal(f.view.isPresented(id("b")), true);
  assert.deepEqual(f.shown(), [id("c")]);
  assert.equal(f.queue.snapshot("default", "one").items.length, 2);
  assert.deepEqual(f.writes, []);
});

test("an orphaned claim shows one review notice and only permits removal", async context => {
  const f = fixture(context);
  f.data.items = [{ ...message("a"), state: "sending", start_claimed: true }];
  f.data.paused = true; f.data.error = "queue_confirmation_pending";
  await f.load();
  assert.equal(f.pending.hidden, false);
  assert.equal(f.pending.querySelectorAll(".prompt-queue-warning").length, 1);
  assert.equal(f.pending.querySelector('[data-queue-focus="retry"]'), null);
  assert.equal(f.conversation.children[1].dataset.state, "error");
  f.pending.querySelector('[data-queue-focus="review-remove"]').click(); await tick(); await tick();
  assert.deepEqual(f.writes, ["DELETE"]);
  assert.equal(f.pending.hidden, true);
});

test("restored paused delivery retains retry and removal without repeating the prompt", async context => {
  const f = fixture(context); f.data.items = [message("a", "recoverable input")];
  f.data.paused = true; f.data.error = "profile_model_missing";
  await f.load();
  assert.equal(f.conversation.children.length, 2);
  assert.equal(f.conversation.children[1].dataset.state, "error");
  assert.deepEqual(f.shown(), []);
  assert.equal(f.pending.hidden, false);
  assert(!f.pending.textContent.includes("recoverable input"));
  f.pending.querySelector('[data-queue-focus="retry"]').click(); await tick();
  assert.equal(f.retries(), 1);
  f.pending.querySelector('[data-queue-focus="review-remove"]').click(); await tick(); await tick();
  assert.deepEqual(f.writes, ["DELETE"]);
  assert.equal(f.queue.snapshot("default", "one").items.length, 0);
  assert.equal(f.pending.hidden, true);
  assert.equal(f.conversation.hidden, true);
});

test("presentation ownership cannot hide a pending message in another session", async context => {
  const f = fixture(context); f.data.items = [message("a")]; await f.load();
  f.active(true); f.route({ projectId: "default", sessionId: "two" });
  assert.equal(f.view.isPresented(id("a")), false);
  await f.load();
  assert.equal(f.view.isPresented(id("a")), false);
  assert.deepEqual(f.shown(), [id("a")]);
});

test("identical prompts with different submission IDs remain distinct", async context => {
  const f = fixture(context); f.data.items = [message("a", "same text"), message("b", "same text")];
  await f.load();
  assert.equal(f.view.isPresented(id("a")), true);
  assert.deepEqual(f.shown(), [id("b")]);
  assert.equal(f.queue.snapshot("default", "one").items.length, 2);
});

test("a pending message withdrawn by another client cannot reappear as a sent bubble", async context => {
  const f = fixture(context); f.active(true); f.data.items = [message("b")]; await f.load();
  assert.deepEqual(f.shown(), [id("b")]);
  f.data.items = []; await f.load(); f.active(false);
  assert.equal(f.view.isPresented(id("b")), false);
  assert.equal(f.conversation.hidden, true);
  assert.equal(f.pending.hidden, true);
});

test("a failed queued submission still exposes its error in the conversation", context => {
  const f = fixture(context), queued = message("b", "failed queued input"); f.active(true);
  f.view.begin({ ...queued, projectId: "default", sessionId: "one" });
  f.drafts([queued]);
  assert.deepEqual(f.shown(), [queued.id]);
  f.view.fail(queued.id, new Error("Queue is full"));
  assert.equal(f.view.isPresented(queued.id), true);
  assert.equal(f.conversation.children[1].dataset.state, "error");
  assert.equal(f.pending.hidden, true);
});

test("a paused later message cannot label an earlier visible submission as failed", async context => {
  const f = fixture(context); f.data.items = [message("a")]; await f.load();
  f.active(true); f.data.items = [message("b")];
  f.data.paused = true; f.data.error = "profile_model_missing"; await f.load();
  assert.equal(f.view.isPresented(id("a")), true);
  assert.equal(f.conversation.children[1].dataset.state, "unconfirmed", "an absent input is confirmed independently of the next head");
  assert.deepEqual(f.shown(), [id("b")]);
});

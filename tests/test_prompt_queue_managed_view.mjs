import assert from "node:assert/strict";
import test from "node:test";
import { TestElement, testDocument } from "./helpers/extension-dom.mjs";
import { createPromptQueue } from "../app/web/js/features/chat/prompt-queue.js";

test("out-of-order removals cannot skip a revision or suppress the newer full snapshot", async context => {
  globalThis.document = testDocument();
  globalThis.window = Object.assign(new EventTarget(), { setTimeout, clearTimeout });
  const container = new TestElement("div");
  container.ownerDocument = document;
  document.body.append(container);
  const session = ["default", "one"];
  const queue = createPromptQueue({ container, isRunActive: () => false,
    navigation: { get: () => ({projectId:session[0],sessionId:session[1]}), subscribe() {} } });
  const row = letter => ({ id: letter.repeat(32), text: letter, attachments: [], state: "pending", priority: false });
  const remove = (letter, revision) => ({ previous_revision: revision - 1, revision,
    action: {id: "f".repeat(32), kind: "remove", item: row(letter).id, before: ""},
    remaining_items: 10, managed: true });
  const response = (revision, items) => Response.json({ok:true, data:{ revision, items, managed:true }});
  let finish, calls = 0;
  context.mock.method(globalThis, "fetch", async (_url, options) => {
    assert.equal(options.method, "GET");
    return ++calls === 1 ? response(1, [row("a"), row("b")]) : new Promise(resolve => { finish = resolve; });
  });
  await queue.select(...session);
  queue.applyDelta(remove("b", 3));
  assert.equal(queue.snapshot(...session).revision, 1);
  queue.applyDelta(remove("a", 2));
  assert.equal(queue.snapshot(...session).revision, 2);
  await new Promise(resolve => setImmediate(resolve));
  finish(response(3, []));
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(queue.snapshot(...session).revision, 3);
  assert.equal(queue.snapshot(...session).items.length, 0);
  assert.equal(calls, 2);
});

test("native worker progress is not an uncertain write; paused or unmanaged dispatch still requires review", async context => {
  globalThis.document = testDocument();
  globalThis.window = Object.assign(new EventTarget(), { setTimeout, clearTimeout });
  const container = new TestElement("div");
  container.ownerDocument = document;
  document.body.append(container);
  let data, revision = 0;
  context.mock.method(globalThis, "fetch", async (_url, options) => {
    assert.equal(options.method, "GET", "rendering progress must never repeat a submission");
    return Response.json({ ok: true, data });
  });
  const queue = createPromptQueue({ container,
    navigation: { get: () => ({ projectId: "default", sessionId: "one" }), subscribe() {} },
    isRunActive: () => false });
  async function show(flags, managed = true, paused = false) {
    data = { items: [{ id: "a".repeat(32), text: "Local fixture", attachments: [], priority: false, ...flags }],
      managed, paused, error: "", revision: ++revision, actions: [] };
    await queue.select("default", "one");
    return container.querySelectorAll(".prompt-queue-warning");
  }
  for (const flags of [{ state: "pending" }, { state: "sending" },
    { state: "sending", start_claimed: true },
    { state: "sending", start_claimed: true, run_id: "run-fixture" }])
    assert.equal((await show(flags)).length, 0);
  assert((await show({ state: "sending" }, true, true)).length > 0);
  assert((await show({ state: "sending" }, false)).length > 0);
});

test("a page dispatches only for an explicit legacy owner in the current target epoch", async context => {
  globalThis.document = testDocument();
  globalThis.window = Object.assign(new EventTarget(), { setTimeout, clearTimeout });
  const container = new TestElement("div");
  container.ownerDocument = document;
  document.body.append(container);
  let target = "one", data;
  context.mock.method(globalThis, "fetch", async () => Response.json({ ok: true, data }));
  const queue = createPromptQueue({ container, stamp: () => target,
    navigation: { get: () => ({ projectId: "default", sessionId: "one" }), subscribe() {} },
    isRunActive: () => false });
  const legacy = () => queue.allowsLegacyDispatch("default", "one");
  const load = (revision, native_dispatch) => {
    data = { revision, items: [], managed: false, native_dispatch };
    return queue.select("default", "one");
  };
  assert.equal(legacy(), false);
  await load(1, undefined);
  assert.equal(legacy(), false);
  await load(2, false);
  assert.equal(legacy(), true);
  const invalid = load(3, "false");
  assert.equal(legacy(), false);
  await assert.rejects(invalid);
  assert.equal(legacy(), false);
  await load(4, true);
  await load(5, false);
  assert.equal(legacy(), false);
  assert.equal(queue.usesNativeDispatch("default", "one"), true);
  target = "two";
  assert.equal(queue.usesNativeDispatch("default", "one"), false);
  assert.equal(legacy(), false);
  await load(1, false);
  assert.equal(legacy(), true);
  target = "three";
  assert.equal(legacy(), false);
});

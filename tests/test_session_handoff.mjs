import test from "node:test";
import assert from "node:assert/strict";
import { handoffText, prepareHandoff } from "../app/web/js/features/sessions/handoff.js";

const session = { project_id: "default", id: "session1", title: "Example" };

test("handoff contains bounded user-facing snapshots, never pending input or raw tool output", () => {
  const goal = { objective: "build", evidence: "compiled", next_step: "test", criteria: "green" };
  const todo = { items: [{ done: true, text: "done" }, { done: false, text: "remaining" }] };
  const page = { items: [{ kind: "model_text_delta", text: "public result" },
    { kind: "model_text_delta", agent_depth: 1, text: "child" },
    ...["tool_done","agent_start","model_reasoning_delta"].map(kind => ({ kind, text: "private" }))] };
  const draft = handoffText({ session, goal, todo, page });
  for (const value of ["default/session1","build","compiled","test","green","public result","[ ] remaining","[x] done"])
    assert.ok(draft.includes(value));
  assert.doesNotMatch(draft, /child|private/);
  assert.ok(draft.indexOf("remaining") < draft.indexOf("[x]"));
  const huge = "中".repeat(8192);
  const bounded = handoffText({ session: { ...session, title: huge }, goal: { objective: huge,
    criteria: huge, next_step: huge, evidence: huge }, todo: { items: Array(99).fill({ text: huge }) },
    page: { items: [{ kind: "model_text_delta", text: huge }] } });
  assert.ok(Buffer.byteLength(bounded) < 65536);
});
test("preparation is read-only, tolerates missing fragments and drops a stale device result", async () => {
  const controller = new AbortController();
  const sources = { api: { get: async path => {
    assert.match(path, /^\/projects\/default\/sessions\/session1\/(todo|goal)$/);
    if (path.endsWith("todo")) throw Error("read failed");
    return { data: { objective: "continue" } };
  } }, read: async () => ({ items: [] }), signal: controller.signal };
  assert.match(await prepareHandoff(session, sources), /continue/);
  controller.abort();
  assert.equal(await prepareHandoff(session, sources), null);
});

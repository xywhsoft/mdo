import assert from "node:assert/strict";
import test from "node:test";
import { scanHistory, historySources } from "../app/web/js/features/chat/history-scan.js";

const sessions = ["a", "b", "c"].map((id, i) => ({ project_id: i ? "p" : "q", id, status: "active" }));
const page = (id, more = false, other = {}) => ({ epoch: "first", next_before: id, has_more: more,
  items: [{ kind: "model_text_delta", event_id: id, text: "a+B 项目" }], ...other });

test("selection is first and isolated by project, archived conversations stay out", () => {
  const sources = scope => historySources([...sessions, { project_id: "p", id: "z", status: "archived" }],
    { projectId: "p", sessionId: "c" }, scope).map(row => row.id);
  assert.deepEqual(sources("current"), ["c"]);
  assert.deepEqual(sources("project"), ["c", "b"]);
  assert.deepEqual(sources("all"), ["c", "a", "b"]);
});
test("older pages use native epoch and byte cursor, searched serially across sessions", async () => {
  const calls = [], matches = [], controller = new AbortController();
  const state = await scanHistory({ sessions, signal: controller.signal, query: "A+b",
    read: async (owner, params) => {
      calls.push([owner.sessionId, params]);
      if (owner.sessionId === "b") throw Error("unavailable");
      return calls.length === 1 ? page(7, true, { next_scan_before: 700 }) : page(2);
    }, onMatch: item => matches.push([item.id, item.match]) });
  assert.deepEqual(calls.map(c => c[0]), ["a","b","c","a"]);
  assert.equal(calls.at(-1)[1], "limit=4&before=7&scan_before=700&epoch=first");
  assert.deepEqual(matches, [[7,"a+B"],[2,"a+B"],[2,"a+B"]]);
  assert.equal(state.partial, 1); assert.equal(state.done, 3);
});
test("changed history, stuck cursors, cancellation and result cap never leak later pages", async () => {
  for (const mode of ["stuck","epoch","cancel","limit"]) {
    const controller = new AbortController();
    let calls = 0, hits = 0;
    const state = await scanHistory({ sessions: sessions.slice(0,1), signal: controller.signal,
      query: "项目", limit: mode === "limit" ? 1 : 20, onMatch: () => hits++,
      read: async () => {
        assert.ok(++calls <= 2);
        if (mode === "cancel") controller.abort();
        return page(7, true, { epoch: mode === "epoch" && calls > 1 ? "other" : "first", next_scan_before: 700 });
      } });
    assert.equal(hits, { stuck: 1, epoch: 1, cancel: 0, limit: 1 }[mode]);
    assert.equal(state.partial, +(mode === "stuck" || mode === "epoch"));
    assert.equal(state.capped, mode === "limit");
  }
});

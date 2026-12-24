// Run with node tests/bench_timeline.mjs. No browser, model or service needed.
import assert from "node:assert/strict";
import { eventsToTimeline } from "../app/web/js/features/chat/timeline.js";
globalThis.window = new EventTarget();
globalThis.document = new EventTarget();
const { mergeTimelineEvents } = await import("../app/web/js/features/chat/timeline-store.js");

function measure(work, count) {
  for (let n = 0; n < 4; n++) work();
  const samples = [];
  for (let n = 0; n < 15; n++) {
    const start = performance.now();
    for (let i = 0; i < count; i++) work();
    samples.push((performance.now() - start) / count);
  }
  samples.sort((a, b) => a - b);
  return +samples[7].toFixed(4);
}

for (const turns of [10, 250, 1000, 3000]) {
  const events = [];
  for (let i = 1; i <= turns; i++) {
    const add = (kind, fields = {}) => events.push({ event_id: events.length + 1,
      time: events.length * 1e6, run_id: i, agent_id: 1, agent_depth: 0, agent_turn: 1, kind, ...fields });
    add("agent_start", { text: "question", user_message_sequence: i });
    add("model_start");
    add("model_text_delta", { text: "answer", stream_first_id: events.length - 1, stream_through_id: events.length });
    add("model_done", { success: true });
    add("agent_done", { success: true });
  }
  const project = () => eventsToTimeline(events);
  const merge = () => mergeTimelineEvents([], events);
  const tail = () => mergeTimelineEvents(events, [events.at(-1)]);
  assert.equal(project().filter(row => row.kind === "assistant" && row.state === "done").length, turns);
  assert.equal(merge().events.length, events.length);
  const count = Math.max(1, Math.floor(500 / turns));
  console.log(JSON.stringify({ turns, merge_ms: measure(merge, count),
    project_ms: measure(project, count), tail_ms: measure(tail, count) }));
}

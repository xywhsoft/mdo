import assert from "node:assert/strict";
import test from "node:test";
import { eventsToTimeline } from "../app/web/js/features/chat/timeline.js";

test("only verified application identities label service submissions", () => {
  const events = ["a".repeat(32), undefined, "spoof"].map((service_app_id, i) => ({
    kind: "agent_start", event_id: i + 1, run_id: i + 1, agent_depth: 0,
    schema_version: 8, text: "service_app_id fake", user_message_sequence: 2 * i + 1, service_app_id
  }));
  assert.deepEqual(eventsToTimeline(events).filter(i => i.kind === "user").map(i => i.serviceApplication),
    ["a".repeat(32), undefined, undefined]);
});

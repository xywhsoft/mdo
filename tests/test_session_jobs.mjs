import test from "node:test";
import assert from "node:assert/strict";
import { sessionJobs, elapsedLabel } from "../app/web/js/features/tasks/task-popover.js";

const route = { view: "workspace", projectId: "p", sessionId: "chat" };
const task = { id: 8, kind: "agent", owner_run_id: 6, created_at: 10,
  owner_session: "C:/home/sessions/p/chat/snapshot.json" };

test("task badge isolates projects, includes foreground delegations and links a background job once", () => {
  const agents = [{ key: "one", taskId: 8, parentRun: 6, start: 11, title: "check", state: "running" },
    { key: "two", parentRun: 6, start: 13, title: "fix", state: "running" }];
  const jobs = sessionJobs(route, [task, { ...task, owner_session: "/sessions/other/chat/snapshot.json" }], agents);
  assert.deepEqual(jobs.map(item => [item.id, item.child]), [[8, "one"], ["two", "two"]]);
  assert.deepEqual(sessionJobs({ ...route, view: "settings" }, [task], agents), []);
  for (const kind of ["process", "agent"]) {
    const recycled = sessionJobs(route, [{ ...task, kind, created_at: 15 }], agents);
    assert.deepEqual(recycled.map(item => [item.id, item.child]), [[8, undefined], ["two", "two"]]);
  }
  assert.equal(elapsedLabel(1000000, 63000000), "1:02");
});

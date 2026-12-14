import test from "node:test";
import assert from "node:assert/strict";
import { taskGroups } from "../app/web/js/features/tasks/task-center.js";

test("current activity supersedes history on its own device and project", () => {
  const sessions = ["a","b"].map(project_id => ({ project_id, id:"s", status:"active",
    last_run_at:4, last_run_outcome:"succeeded" }));
  const runs = [{ session_id:"s", project_id:"b", state:"running", terminal:false,
    goal_continuation:true, execution_state:"waiting_rate_limit" }];
  const tasks = [{ terminal:true },{ terminal:false }];
  const groups = taskGroups({ sessions, runs, tasks });
  assert.equal(groups.wait[0].session.project_id,"b");
  assert.deepEqual(groups.recent.map(row=>row.session.project_id),["a"]);
  assert.equal(groups.background.length,1);
  assert.equal(groups.live.length,0);
  runs[0].cancel_requested = true;
  assert.equal(taskGroups({sessions,runs,tasks}).live[0].activity,"stopping");
});

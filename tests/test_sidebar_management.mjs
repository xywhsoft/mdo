import test from "node:test";
import assert from "node:assert/strict";
import { activityKind, activityFilters, sessionRunActivities } from "../app/web/js/features/sessions/run-activity.js";
import { sessionActionItems } from "../app/web/js/features/sessions/session-actions.js";
import { processBatch } from "../app/web/js/features/sessions/sidebar-management.js";

test("human attention is distinct from retries, keyed by project, and always reachable through Running", () => {
  const sessions = ["a","b","c","d","e"].map(project_id => ({ project_id, id:"s", status:"active" }));
  const runs = sessions.slice(0, 4).map(({ project_id }) => ({ session_id:"s", project_id, state:"running", terminal:false }));
  runs[0].attention="approval"; runs[1].attention="question"; runs[2].execution_state="waiting_rate_limit";
  runs[3].cancel_requested=true; runs[3].attention="question";
  const states = sessionRunActivities(runs);
  assert.equal(activityKind(states.get("c/s")), "waiting");
  assert.equal(states.get("d/s"), "stopping");
  const result = activityFilters(sessions, states, new Set(["e/s"]));
  assert.deepEqual(result.running, sessions.slice(0,4));
  assert.deepEqual(result.waiting, sessions.slice(0,2));
  assert.deepEqual(result.unread, sessions.slice(4));
});

test("live session menu offers stop, never clear or regular trash, and read-only cannot write", () => {
  const item = {status:"active"};
  const names = opts => sessionActionItems(item,{sidebar:true,...opts}).map(a=>a.name);
  const live = names({run:{id:"a"}});
  assert(live.includes("progress") && live.includes("stop") && live.includes("stopTrash"));
  for (const name of ["clear","trash","archive","truncate","send_device","handoff","import_json"]) assert(!live.includes(name));
  assert(live.includes("historyFork") && live.includes("export") && !live.includes("export_json"));
  assert(names({}).includes("export_json"));
  assert(!names({run:{cancel_requested:true}}).includes("stopTrash"));
  assert(!names({}).includes("archive"));
  assert(!names({writable:false,run:{}}).includes("stop"));
});

test("emptying trash is snapshot-bound, skips archives and changed revisions, and does not replay a failed write", async () => {
  const rows = ["ok","archived","newer","failed","late"].map(id => ({id,project_id:"a",status:"trash",revision:1}));
  rows[1].status="archived";
  const now = new Map(rows.map(item=>["a/"+item.id,{...item}]));
  now.get("a/newer").revision++;
  const writes = [];
  const result = await processBatch("purge",rows.slice(0,4),{
    current: key=>now.get(key), allowed:()=>true,
    write: async (_,row)=>{writes.push(row.id);if(row.id==="failed")throw Error("busy");return row;}
  });
  assert.deepEqual(writes,["ok","failed"]);assert.equal(result.remaining,3);
  assert.equal(result.success.length,1);
});

test("a device switch stops a batch before its next write", async () => {
  const row = {id:"one",project_id:"p",revision:1,status:"active"};
  let allowed=true;
  const result = await processBatch("trash",[row,{...row,id:"two"}],{
    current: ()=>row, allowed:()=>allowed,write:async()=>{allowed=false;return row;}
  });
  assert.equal(result.remaining,1);
});

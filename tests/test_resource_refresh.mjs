import assert from "node:assert/strict";
import test from "node:test";
import { readFile } from "node:fs/promises";
import vm from "node:vm";
import { createResourceRefresh } from "../app/web/js/features/shell/resource-refresh.js";
import { createResourceStore } from "../app/web/js/state/store.js";
import { isTransientReadError } from "../app/web/js/api/read-recovery.js";
import { runAwaitingRelease } from "../app/web/js/features/chat/run-finishing.js";
import { createGoals, goalStateKey } from "../app/web/js/features/chat/goals.js";

const flush = () => new Promise(resolve => setImmediate(resolve));
function clock() {
  let id = 0;
  const timers = new Map();
  return { timers,
    setTimer(fn, delay) { timers.set(++id, { fn, delay }); return id; },
    clearTimer(key) { timers.delete(key); },
    async tick() { const batch = [...timers.values()]; timers.clear();
      for (const timer of batch) void timer.fn(); await flush(); },
  };
}

test("slow tasks and recovery never block a later completed run or queue", async () => {
  const c = clock(), reads = []; let finished = false;
  const scheduler = createResourceRefresh({ ...c, operations: {
    runs: () => reads.push(["runs", finished]), queue: () => reads.push(["queue", finished]),
    tasks: () => new Promise(() => {}), recovery: () => new Promise(() => {}),
  } });
  scheduler.request(); await c.tick(); finished = true;
  scheduler.request(); await c.tick();
  assert.deepEqual(reads, [["runs",false],["queue",false],["runs",true],["queue",true]]);
  scheduler.pause();
});

test("a busy lane coalesces bursts into one trailing read without overlapping", async () => {
  const c = clock(); let release, calls = 0;
  const scheduler = createResourceRefresh({ ...c, operations: {
    runs: () => ++calls === 1 ? new Promise(resolve => { release = resolve; }) : Promise.resolve(),
  } });
  scheduler.request(); await c.tick();
  for(let i=0;i<100;i++) scheduler.request();
  assert.equal(c.timers.size,0); assert.equal(calls,1);
  release(); await flush(); assert.equal(c.timers.size,1);
  await c.tick(); assert.equal(calls,2); assert.equal(c.timers.size,0);
});

test("a live change during a foreground GET gets one fresh snapshot even with no further changes", async () => {
  const c = clock(), store = createResourceStore();
  let finish, calls = 0;
  const scheduler = createResourceRefresh({ ...c, stores: { asks: store },
    operations: { asks: () => store.load(() => ++calls) } });
  const selection = store.load(() => new Promise(resolve => { finish = resolve; }));
  scheduler.request(); await c.tick(); scheduler.request(); await c.tick();
  assert.equal(calls, 0);
  finish(0); await selection; await c.tick();
  assert.equal(store.get().data, 1);
  assert.equal(c.timers.size, 0);
  const old = store.load(() => new Promise(resolve => { finish = resolve; }));
  scheduler.request(); await c.tick();
  store.reset("new session"); finish(123); await old; await c.tick();
  assert.equal(calls, 1);
  assert.equal(store.get().data, "new session");
});

test("one rejected read releases its own lane and cannot reject the scheduler", async () => {
  const c=clock();let calls=0;
  const scheduler=createResourceRefresh({...c,operations:{runs:()=>{calls++;throw Error("read failed");}}});
  scheduler.request();await c.tick();scheduler.request();await c.tick();assert.equal(calls,2);
});

test("page hide fences queued and late finishing reads; resume retains one pending refresh", async () => {
  const c=clock();let release,calls=0;
  const scheduler=createResourceRefresh({...c,operations:{runs:()=>++calls===1?new Promise(r=>{release=r;}):undefined}});
  scheduler.request();await c.tick();scheduler.request();scheduler.pause();
  release();await flush();assert.equal(c.timers.size,0);
  scheduler.request();assert.equal(c.timers.size,0);
  scheduler.resume();await c.tick();assert.equal(calls,2);
  scheduler.request();scheduler.pause();await c.tick();assert.equal(calls,2);
});

test("disabled refreshes send no reads until explicitly resumed", async () => {
  const c=clock();let enabled=false,calls=0;
  const scheduler=createResourceRefresh({...c,enabled:()=>enabled,operations:{runs:()=>calls++}});
  scheduler.request();assert.equal(c.timers.size,0);
  enabled=true;scheduler.resume();await c.tick();assert.equal(calls,1);
});

const app=await readFile(new URL("../app/web/js/app.js",import.meta.url),"utf8");
test("a quiet live channel probes only exhausted transient dock reads, then stops", () => {
  const begin = app.indexOf("  window.setInterval(", app.indexOf("  recoveryStore.subscribe(scheduleApprovalRefresh);"));
  const end = app.indexOf('  document.addEventListener("visibilitychange"', begin);
  assert(begin > 0 && end > begin);
  const requests = [], document = { hidden: false };
  const state = { runs: "ready", approvals: 403, asks: 503, todo: "ready", recovery: "ready" };
  const store = name => ({ get: () => typeof state[name] === "string" ?
    { status: state[name] } : { status: "error", error: { status: state[name] } } });
  let tick, paused = false;
  vm.runInNewContext(app.slice(begin, end), {
    window: { setInterval(fn, ms) { assert.equal(ms, 30000); tick = fn; } },
    document, refreshRelativeTimes() {}, isTransientReadError, activeRun: null, recoveryStore: store("recovery"),
    purgeRecovery: { isPaused: () => paused },
    runsStore: store("runs"), approvalsStore: store("approvals"), asksStore: store("asks"), todoStore: store("todo"),
    resourceRefresh: { request: names => requests.push([...names]) },
    refreshSelectedTodo: () => requests.push(["todo"]),
  });
  tick();
  document.hidden = true; tick();
  document.hidden = false; paused = true; tick();
  assert.deepEqual(requests, [["asks"]]);
  paused = false;
  Object.assign(state, { runs: 504, approvals: 503, asks: "refreshing", todo: 502 });
  tick();
  Object.assign(state, { runs: "ready", approvals: "ready", asks: "ready", todo: "ready" });
  tick();
  assert.deepEqual(requests, [["asks"], ["runs", "approvals"], ["todo"]]);
});

test("actual live-change wiring refreshes runs and queue while a task request hangs",async()=>{
  const c=clock(),reads=[];let completed=false;
  const begin=app.indexOf("  resourceRefresh = createResourceRefresh({");
  const end=app.indexOf("  function syncLocalConnection",begin);
  assert(begin>0 && end>begin);
  const context=vm.createContext({resourceRefresh:null,
    runsStore:null,tasksStore:null,taskDetailStore:null,sessionsStore:null,
    approvalsStore:null,asksStore:null,recoveryStore:null,
    createResourceRefresh:options=>createResourceRefresh({...options,...c}),
    document:{hidden:false,activeElement:null},send:{},routeVersion:1,
    liveConnection:{isConnected:()=>true},
    loadRuns:()=>reads.push(["runs",completed]),refreshSelectedQueue:()=>reads.push(["queue",completed]),
    loadTasks:()=>new Promise(()=>{}),loadApprovals(){},refreshSelectedAsks(){},loadRecovery(){},
    loadSessions(){},goals:{refresh(){},deferRefresh:()=>false},sessionMetadataSync:{refresh(){}},refreshSelectedTask(){}});
  new vm.Script(app.slice(begin,end)).runInContext(context);
  context.scheduleLiveRefresh();await c.tick();completed=true;
  context.scheduleLiveRefresh();await c.tick();
  assert.deepEqual(reads,[["runs",false],["queue",false],["runs",true],["queue",true]]);
  context.resourceRefresh.pause();
});
const fallback=app.slice(app.indexOf("  function scheduleRunsRefresh()"),app.indexOf("  runsStore.subscribe(scheduleRunsRefresh)"));
function fallbackFixture() {
  const c=clock(),requests=[];
  const context=vm.createContext({window:{setTimeout:c.setTimer,clearTimeout:c.clearTimer},
    document:{hidden:false},runsTimer:0,activeRun:null,stoppedRecoveryOwner:null,
    recoveryStore:{get:()=>({data:{}})},
    recoveryMatchesWorkspace:(owner,selected)=>owner.project_id===selected.projectId && owner.session_id===selected.sessionId,
    navigation:{get:()=>({projectId:"p",sessionId:"s"})},
    runsStore:{get:()=>({status:"ready",data:{active_runs:1}})},
    promptQueue:{hasUnsettled:()=>false},liveConnection:{isConnected:()=>true},
    goals:{active:()=>false},
    submissionController:{hasCapacityWaits:()=>false},
    resourceRefresh:{request:names=>requests.push([...names])}});
  new vm.Script(fallback).runInContext(context);
  return {c,context,requests};
}
test("actual application reconciles outstanding work even with healthy live connection",async()=>{
  const f=fallbackFixture();f.context.scheduleRunsRefresh();
  assert.equal([...f.c.timers.values()][0].delay,2500);
  await f.c.tick();await f.c.tick();assert.deepEqual(f.requests,[
    ["runs","queue","queueCapacity"],["runs","queue","queueCapacity"]]);
  f.context.document.hidden=true;f.context.scheduleRunsRefresh();assert.equal(f.c.timers.size,0);
});
test("the selected run also checks for missed input requests, then goes idle", async () => {
  const f = fallbackFixture();
  f.context.runsStore.get = () => ({ data: { active_runs: 0 } });
  f.context.activeRun = { id: 1 };
  f.context.scheduleRunsRefresh();
  await f.c.tick();
  assert.deepEqual(f.requests, [["runs", "queue", "queueCapacity", "asks", "approvals"]]);
  f.context.activeRun = null;
  f.context.scheduleRunsRefresh();
  assert.equal(f.c.timers.size, 0);
});
test("an accepted continuation bridges the gap between two runs without replaying a command", async () => {
  const f = fallbackFixture();
  f.context.runsStore.get = () => ({ data: { active_runs: 0 } });
  const stopped = { project_id: "p", session_id: "s", continue_pending: true };
  f.context.stoppedRecoveryOwner = stopped;
  f.context.scheduleRunsRefresh();
  await f.c.tick();
  assert.deepEqual(f.requests, [["runs", "queue", "queueCapacity", "recovery"]]);
  f.context.stoppedRecoveryOwner = null;
  f.context.recoveryStore.get = () => ({data:stopped});
  await f.c.tick();
  assert.equal(f.requests.length, 2);
  f.context.navigation.get = () => ({projectId:"p",sessionId:"another"});
  f.context.scheduleRunsRefresh();
  assert.equal(f.c.timers.size, 0);
});

test("goal changes during selection get a trailing read and stale reads cannot follow a route change", async context => {
  const before = globalThis.document;
  globalThis.document = { getElementById: () => new EventTarget() };
  const c = clock(), pending = [];
  context.mock.method(globalThis, "fetch", (path, options) => {
    assert.equal(options.method, "GET");
    return new Promise(resolve => pending.push({path, signal:options.signal, finish:data =>
      resolve(Response.json({ok:true, data}))}));
  });
  try {
    const goals = createGoals({ canWrite: () => true });
    const scheduler = createResourceRefresh({...c, stores:{goals}, operations:{goals:goals.refresh}});
    goals.select("p", "s");
    scheduler.request(); await c.tick();
    assert.equal(pending.length, 1);
    pending[0].finish({status:"none"}); await flush(); await c.tick();
    assert.equal(pending.length, 2);
    pending[1].finish({status:"paused",resume_pending:true}); await flush();
    assert.equal(goals.active(), true);
    goals.select("p", "t"); scheduler.request(); await c.tick();
    goals.select("p", "u"); await flush();
    assert.equal(pending[2].signal.aborted, true);
    pending[2].finish({status:"active"}); pending[3].finish({status:"none"});
    await flush(); await c.tick();
    assert.equal(pending.length, 4);
    assert.equal(goals.current("p","u").status, "none");
    assert.equal(goals.active(), false);
  } finally { globalThis.document = before; }
});

test("running tasks shorten the idle check without postponing it, and a full batch wakes only the detail", async () => {
  const c = clock(), requests = [];
  const begin = app.indexOf("  function scheduleTaskRefresh()");
  const end = app.indexOf("  function scheduleRunsRefresh()", begin);
  let detail = {}, publish;
  const ctx = { window:{setTimeout:c.setTimer, clearTimeout:c.clearTimer}, document:{hidden:false},
    tasksTimer:0, tasksDelay:0, liveConnection:{isConnected:()=>true},
    tasksStore:{get:()=>({data:{items:[]}}),subscribe:fn=>fn()},
    taskDetailStore:{get:()=>detail, subscribe:fn=>{publish=fn;}},
    resourceRefresh:{request:names=>requests.push([...names])} };
  vm.runInNewContext(app.slice(begin,end),ctx);
  assert.equal(c.timers.get(ctx.tasksTimer).delay, 30000);
  detail = {status:"ready",data:{detail:{terminal:true},output:{complete:false,more:true}}};
  publish(detail);
  assert.deepEqual(requests,[["task"]]);
  const timer = ctx.tasksTimer;
  assert.equal(c.timers.get(timer).delay,2500);
  ctx.scheduleTaskRefresh(); assert.equal(ctx.tasksTimer,timer);
  await c.tick(); assert.deepEqual(requests[1],["tasks","task"]);
  ctx.document.hidden=true; ctx.scheduleTaskRefresh(); assert.equal(c.timers.size,0);
});

test("a stalled goal GET releases the lane, retries and ignores the original late reply", async context => {
  const before = globalThis.document;
  globalThis.document = { getElementById: () => new EventTarget() };
  const c = clock();
  context.mock.method(globalThis,"setTimeout",c.setTimer);
  context.mock.method(globalThis,"clearTimeout",c.clearTimer);
  let late, calls = 0;
  context.mock.method(globalThis, "fetch", (_path, opts) => {
    assert.equal(opts.method, "GET");
    if (++calls === 1) return new Promise(resolve => { late = resolve; });
    return Response.json({ok:true, data:{status:"active"}});
  });
  try {
    const goals = createGoals({canWrite:()=>true});
    goals.select("p","s"); await flush();
    assert.equal([...c.timers.values()][0].delay, 8000);
    await c.tick(); await c.tick();
    assert.equal(calls, 2);
    assert.equal(goals.active(), true);
    late(Response.json({ok:true, data:{status:"complete"}})); await flush();
    assert.equal(goals.active(), true);
    assert.equal(c.timers.size, 0);
  } finally { globalThis.document = before; }
});

test("returning to the foreground reconciles the timeline, plan and all independent lanes", () => {
  const begin = app.indexOf("  function resumeWorkspaceReads()");
  const end = app.indexOf('  window.addEventListener("pageshow"', begin);
  const reads = [];
  vm.runInNewContext(app.slice(begin, end) + "\nresumeWorkspaceReads()", {
    resourceRefresh: { resume() { reads.push("resume"); }, request() { reads.push("all"); } },
    refreshSelectedTimeline() { reads.push("timeline"); }, refreshSelectedTodo() { reads.push("todo"); },
    scheduleTaskRefresh() {}, scheduleRunsRefresh() {}, scheduleSessionRefresh() {}, scheduleApprovalRefresh() {},
  });
  assert.deepEqual(reads, ["resume", "all", "todo", "timeline"]);
});
test("an active goal follows the run wait even if the live update was missed", async () => {
  const f = fallbackFixture();
  f.context.runsStore.get = () => ({data:{active_runs:0}});
  f.context.goals.active = () => true;
  f.context.scheduleRunsRefresh();
  await f.c.tick();
  assert.deepEqual(f.requests, [["runs", "queue", "queueCapacity", "goals"]]);
  const pending = { status: "active", resume_pending: true };
  for (const [execution_state, key] of Object.entries({
    waiting_queue: "goal.state.waiting_queue", waiting_turn: "goal.state.waiting_turn",
    waiting_recovery: "goal.state.waiting", running: "goal.state.running",
    waiting_request_limit: "recovery.waiting.requestLimit", waiting_allowance: "recovery.waiting.allowance",
    waiting_quota_reset: "recovery.waiting.quotaReset", stopping: "task.stopping", finishing: "task.finishing",
  })) assert.equal(goalStateKey({ ...pending, execution_state }), key);
  assert.equal(goalStateKey({ ...pending, status: "paused", execution_state: "running" }), "goal.state.paused");
  assert.equal(goalStateKey(pending), "recovery.continuing");
});

test("queued messages keep reconciliation alive without an active run; idle live view does no polling",async()=>{
  const f=fallbackFixture();f.context.runsStore.get=()=>({data:{active_runs:0}});
  f.context.scheduleRunsRefresh();assert.equal(f.c.timers.size,0);
  f.context.promptQueue.hasUnsettled=()=>true;f.context.scheduleRunsRefresh();await f.c.tick();
  assert.deepEqual(f.requests,[["runs","queue","queueCapacity"]]);
  f.context.promptQueue.hasUnsettled=()=>false;f.context.scheduleRunsRefresh();assert.equal(f.c.timers.size,0);
  f.context.submissionController.hasCapacityWaits=()=>true;
  f.context.scheduleRunsRefresh();await f.c.tick();
  assert.deepEqual(f.requests,[["runs","queue","queueCapacity"],["runs","queue","queueCapacity"]]);
});

const run={terminal:false,agent_run_id:1,project_id:"p",session_id:"s",started_at:1000};
const timeline=events=>({projectId:"p",sessionId:"s",events});
const event=(kind,extra={})=>({kind,run_id:1,time:1001,agent_depth:0,...extra});
test("finishing label uses main Agent terminal evidence and preserves the backend admission boundary",()=>{
  assert.equal(runAwaitingRelease(run,timeline([event("model_done")])),false);
  assert.equal(runAwaitingRelease(run,timeline([event("agent_done")])),true);
  assert.equal(runAwaitingRelease(run,timeline([event("error")])),true);
  assert.equal(runAwaitingRelease({...run,terminal:true},timeline([event("agent_done")])),false);
});
test("old native IDs, children, other sessions and later turns cannot produce a false finishing label",()=>{
  for(const events of [[event("agent_done",{time:999})],[event("agent_done",{agent_depth:1})],
    [event("agent_done",{run_id:2})],[event("agent_done"),event("agent_start",{time:1002})]])
    assert.equal(runAwaitingRelease(run,timeline(events)),false);
  assert.equal(runAwaitingRelease(run,{...timeline([event("agent_done")]),sessionId:"other"}),false);
  assert.equal(runAwaitingRelease({...run,started_at:0},timeline([event("agent_done")])),false);
});

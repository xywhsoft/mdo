import assert from "node:assert/strict";
import test from "node:test";
import { createRecoveryDecisions, recoveryMatchesWorkspace } from "../app/web/js/features/approvals/recovery-decisions.js";

const pending = (session="a", token="a") => ({ project_id:"default",session_id:session,
  recovery_token:token.repeat(64),resume_required:true,items:[{tool_call_id:"same-id",tool_available:true}] });

test("a saved result can only be restored or explicitly marked uncertain", () => {
  for (const available of [false, true]) {
    const state = createRecoveryDecisions(), data = pending();
    Object.assign(data.items[0], {result_saved: true, tool_available: available, automatic_retry_safe: true});
    state.select(data);
    assert.equal(state.begin(data).choices.get("same-id"), available ? "restore" : "record_uncertain");
  }
});

test("refresh uses current descriptors even without a token change", () => {
  const state = createRecoveryDecisions(), a = pending();
  a.items[0].automatic_retry_safe = true;
  state.select(a);
  for (const patch of [{tool_available: false}, {automatic_retry_safe: false}]) {
    state.select({...a, items: [{...a.items[0], ...patch}]});
    const operation = state.begin(a);
    assert.equal(operation.choices.get("same-id"), "record_uncertain");
    assert.equal(operation.data.items[0][Object.keys(patch)[0]], false);
    state.finish(operation, false);
  }
});

test("in-flight A does not block B, duplicate A stays locked and obsolete snapshots cannot submit", () => {
  const state = createRecoveryDecisions(), a = pending(), b = pending("b", "b");
  state.select(a);
  const first = state.begin(a);
  assert.ok(first);
  assert.equal(state.begin(a), null);
  state.select(b);
  const second = state.begin(b);
  assert.ok(second);
  state.finish(first, true);
  assert.equal(state.begin(a), null);
  assert.equal(state.isBusy(b), true);
  state.finish(second, false);
  assert.equal(state.ready(b), true);
});

test("a new token for the same session waits for the in-flight operation", () => {
  const state = createRecoveryDecisions(), a = pending(), fresh = pending("a", "c");
  state.select(a);
  const first = state.begin(a);
  state.select(fresh);
  assert.equal(state.begin(fresh), null);
  state.finish(first, true);
  assert.equal(state.begin(a), null);
  assert.ok(state.begin(fresh));
  assert.equal(state.finish(first, true), false);
  assert.equal(state.isBusy(fresh), true);
});

test("only an available tool explicitly marked read-only is retried by default",()=>{
  for (const [tool_available, automatic_retry_safe, expected] of [
    [true, true, "retry"], [true, false, "record_uncertain"],
    [false, true, "record_uncertain"], [true, "true", "record_uncertain"],
    [true, undefined, "record_uncertain"],
  ]) {
    const state = createRecoveryDecisions(), data = pending();
    data.items[0] = { ...data.items[0], tool_available, automatic_retry_safe };
    state.select(data);
    assert.equal(state.begin(data).choices.get("same-id"), expected);
  }
});

test("accepted recovery stays locked through refresh and a session round trip",()=>{
  const state = createRecoveryDecisions(), a = pending(), b = pending("b", "b");
  state.select(a); const operation = state.begin(a); state.finish(operation, true);
  state.select(structuredClone(a)); assert.equal(state.begin(a), null);
  assert.equal(state.isSubmitted(a), true);
  state.select(b); assert.ok(state.begin(b));
  state.select(a); assert.equal(state.begin(a), null);
  const fresh = pending("a", "c"); state.select(fresh);
  assert.equal(state.isSubmitted(fresh), false);
  assert.equal(state.begin(fresh).choices.get("same-id"), "record_uncertain");
});

test("late recovery callbacks belong only to the original workspace, including after settings navigation",()=>{
  const data=pending(), route={view:"workspace",projectId:"default",sessionId:"a"};
  assert.equal(recoveryMatchesWorkspace(data,route),true);
  for(const patch of [{projectId:"other"},{sessionId:"b"},{view:"settings"},{sessionId:""}])
    assert.equal(recoveryMatchesWorkspace(data,{...route,...patch}),false);
  assert.equal(recoveryMatchesWorkspace(null,route),false);
});

test("a failed resumed run can be retried after a fresh idle inspection with the same token", () => {
  const state = createRecoveryDecisions();
  const data = { ...pending(), inspection_id: 1 };
  state.select(data);
  const first = state.begin(data);
  state.finish(first, true);
  state.select({ ...data, unavailable: true });
  assert.equal(state.begin(data), null);
  state.select({ ...data }); // Cached view is not evidence of completion.
  assert.equal(state.begin(data), null);
  const fresh = { ...data, inspection_id: 2 };
  state.select(fresh);
  const second = state.begin(fresh);
  assert.ok(second);
  state.finish(second, true);
  state.select(data); // A late read must not unlock the newer submission.
  assert.equal(state.begin(data), null);
  state.select({ ...fresh, inspection_id: 3 });
  assert.ok(state.begin({ ...fresh, inspection_id: 3 }));
});

test("history editing cannot transfer a reviewed retry to a reused call and token", () => {
  const state = createRecoveryDecisions();
  const old = { ...pending(), history_epoch: "a".repeat(64) };
  const fresh = { ...old, history_epoch: "b".repeat(64) };
  state.select(old);
  state.select(fresh);
  assert.equal(state.begin(old), null);
  assert.equal(state.begin(fresh).choices.get("same-id"), "record_uncertain");
});

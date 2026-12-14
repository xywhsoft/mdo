import test from "node:test";
import assert from "node:assert/strict";
import { composerContinuation, renderComposerAction } from "../app/web/js/features/chat/composer-action.js";

const stopped = { user_stopped: true, cancel_requested: true };
const goal = { status: "paused", reason: "stopped" };
const queue = { managed: true, paused: true, error: "queue_stopped", items: [{ state: "pending" }] };
const data = { resume_required: true, inspection_id: 8 };
const turn = { ready: true, busy: false };

function action(state, hasDraft) {
  const button = { dataset: {}, classList: { toggle() {} }, setAttribute() {}, removeAttribute() {} };
  const recovery = composerContinuation(state);
  renderComposerAction(button, { hasDraft, resume: !!recovery,
    running: !!state.run && !recovery?.schedule, resumeDisabled: !recovery?.ready });
  return [button.dataset.action, button.type, button.disabled];
}

test("a stopped task always toggles between play, send and play as the draft changes", () => {
  for (const state of [
    { run: stopped }, { run: { ...stopped, goal_continuation: true }, goal, queue },
    { run: { ...stopped, goal_owned: true }, goal },
    { released: { resume: true, inspection: 8 }, data },
    { released: { resume: true, state: "failed", inspection: 7 }, data, turn },
    { data, turn, queue }, { data, turn, queue: { ...queue, paused: false } },
    { data, turn: { ready: false, busy: false } },
    { data: { ...data, goal_owned: true }, turn, goal, queue },
    { data: { resume_required: false }, queue },
    ...["paused", "waiting", "blocked", "budget_limited"].map(status =>
      ({ data: { resume_required: false }, goal: { status } })),
  ]) {
    assert.deepEqual(action(state, false), ["resume", "button", false], JSON.stringify(state));
    assert.deepEqual(action(state, true), ["send", "submit", false]);
    assert.deepEqual(action(state, false), ["resume", "button", false]);
  }
});

test("continue goes to the owner of this turn before any later work", () => {
  assert.equal(composerContinuation({ run: { ...stopped, goal_owned: true } }).goal, true);
  assert.equal(composerContinuation({ run: stopped, goal, queue }).goal, false);
  assert.equal(composerContinuation({ data, goal, queue, turn }), turn);
  assert.equal(composerContinuation({ data: { ...data, goal_owned: true }, goal, queue, turn }).goal, true);
  assert.equal(composerContinuation({ data: { ...data, goal_owned: true },
    goal: { status: "none" }, turn }), turn);
  assert.equal(composerContinuation({ data: { resume_required: false }, queue }).queue, true);
  assert.equal(composerContinuation({ data, released: { inspection: 8, resume: true } }).inspect, true);
  assert.equal(composerContinuation({ data, turn: { ready: false } }).inspect, true);
});

test("running work, accepted requests, natural completion and uncertain sends retain distinct states", () => {
  assert.equal(action({ run: { user_stopped: false }, data, turn }, false)[0], "stop");
  for (const state of [{ data, submitting: true }, { data, inspecting: true },
    { data: { ...data, continue_pending: true } }, { run: { ...stopped, continue_pending: true } },
    { goal: { resume_pending: true }, data: { ...data, goal_owned: true } }])
    assert.equal(composerContinuation(state).busy, true);
  const done = { resume_required: false };
  assert.equal(composerContinuation({ data: done, goal: { status: "complete" } }), null);
  assert.equal(composerContinuation({ data: done, released: { resume: false } }), null);
  assert.equal(composerContinuation({ queue, data: { unavailable: true } }), null);
  for (const head of [{ state: "sending" }, { state: "pending", hold_for_edit: true }, { state: "cancelled" }])
    assert.equal(composerContinuation({ data: done, queue: { ...queue, items: [head] } }), null);
});

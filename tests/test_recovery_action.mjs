import assert from "node:assert/strict";
import test from "node:test";
import { runRecoveryAction } from "../app/web/js/features/chat/recovery-action.js";

const owner = { project_id: "default", session_id: "original", revision: 3,
  last_sequence: 7, resume_required: true };
const id = "a".repeat(32);
const run = { id: "run-original", project_id: "default", session_id: "original",
  resume: true, client_resume_id: id, terminal: false };
const lost = code => Object.assign(new Error("lost acknowledgement"), { code: code ?? "network_error" });
function environment() {
  let time = 0, serial = 0;
  const timers = new Map(), waits = [], page = new EventTarget();
  const recoveryOptions = { now: () => time, random: () => 0, eventTarget: page,
    setTimer(fn, delay) { timers.set(++serial, { fn, at: time + delay, delay }); return serial; },
    clearTimer(key) { timers.delete(key); } };
  return { page, timers, waits, recoveryOptions, elapsed: () => time,
    async settle(promise) {
      let result, error, done = false;
      promise.then(value => { result = value; done = true; }, value => { error = value; done = true; });
      for (let step = 0; !done && step < 100; ++step) {
        await new Promise(resolve => setImmediate(resolve));
        if (done) break;
        assert.ok(timers.size, "a pending confirmation has a deadline");
        const [key, timer] = [...timers].sort((a, b) => a[1].at - b[1].at)[0];
        timers.delete(key); time = timer.at; waits.push(timer.delay); timer.fn();
      }
      assert.equal(done, true); assert.equal(timers.size, 0);
      if (error) throw error;
      return result;
    },
  };
}
const action = (env, options) => runRecoveryAction({ data: owner, choices: new Map(),
  id, token: null, epoch: () => "original-target", recoveryOptions: env.recoveryOptions, ...options });

test("lost resume acknowledgement is confirmed by exact identity after quiet read backoff", async () => {
  const env = environment(); let posts = 0, reads = 0;
  const result = await env.settle(action(env, { kind: "resume",
    async submitResume(data, choices, options) {
      ++posts; assert.equal(data, owner); assert.equal(options.clientResumeId, id); throw lost();
    }, async inspectRuns() {
      ++reads;
      if (reads === 1) return { data: { items: [{ ...run, session_id: "other" }, { ...run, client_resume_id: "b".repeat(32) }] } };
      if (reads === 2) throw lost();
      return { data: { items: [{ ...run, terminal: true }] } };
    },
  }));
  assert.equal(result.id, run.id); assert.equal(result.terminal, true);
  assert.equal(posts, 1); assert.equal(reads, 3); assert.deepEqual(env.waits, [500, 1000]);
});

test("a successful resume needs no confirmation reads", async () => {
  const env = environment(); let posts = 0, reads = 0;
  assert.equal(await env.settle(action(env, {
    submitResume: async () => { ++posts; return run; },
    inspectRuns: async () => { ++reads; },
  })), run);
  assert.equal(posts, 1); assert.equal(reads, 0);
});

test("a slow resume opens a large checkpoint before acknowledgement without starting it twice", async () => {
  const env = environment(); let posts = 0, reads = 0;
  const active = action(env, {
    submitResume: () => new Promise(resolve => {
      ++posts;
      env.recoveryOptions.setTimer(() => resolve(run), 12_000);
    }),
    inspectRuns: async () => { ++reads; },
  });
  assert.equal(await env.settle(active), run);
  assert.equal(posts, 1); assert.equal(reads, 0); assert.equal(env.elapsed(), 12_000);
});

test("a resume with a selected profile confirms only its actual model and reasoning effort", async () => {
  const env = environment(); let posts = 0, reads = 0;
  const expectedProfile = { model_id: "replacement", reasoning_effort: "high", permission_profile: "balanced" };
  const result = { ...run, model_id: "replacement", reasoning_effort: "high" };
  assert.equal(await env.settle(action(env, { expectedProfile,
    async submitResume(_data, _choices, options) {
      ++posts;
      assert.equal(options.expectedProfile, expectedProfile);
      return { ...result, model_id: "old" };
    },
    async inspectRuns() {
      return { data: { items: [++reads === 1 ? { ...result, reasoning_effort: "low" } : result] } };
    },
  })), result);
  assert.equal(posts, 1);
  assert.equal(reads, 2);
});

test("six unreadable confirmations report uncertainty without repeating the write", async () => {
  const env = environment(); let posts = 0, reads = 0;
  await assert.rejects(env.settle(action(env, {
    submitResume: async () => { ++posts; throw lost("remote_result_unconfirmed"); },
    inspectRuns: async () => { ++reads; throw lost(); },
  })), error => error.code === "recovery_resume_unconfirmed" &&
    error.recoveryActionUncertain === true);
  assert.equal(posts, 1); assert.equal(reads, 6); assert.equal(env.elapsed(), 15500);
});

test("definite refusals keep their actual error and do not inspect or repeat", async () => {
  for (const [code, status] of [["recovery_state_conflict", 409], ["run_limit_reached", 429],
    ["session_runtime_busy", 409], ["recovery_resume_invalid", 422], ["remote_read_only", 403]]) {
    const env = environment(); let reads = 0, posts = 0;
    await assert.rejects(env.settle(action(env, { kind: "resume",
      submitResume: async () => { ++posts; throw Object.assign(lost(code), { status }); },
      inspectRuns: async () => { ++reads; },
    })), error => error.code === code && !error.recoveryActionUncertain);
    assert.equal(posts, 1); assert.equal(reads, 0);
  }
});

test("timeouts cap the whole confirmation at one minute, including uncooperative reads", async () => {
  const env = environment(); let posts = 0, reads = 0;
  await assert.rejects(env.settle(action(env, { kind: "resume",
    submitResume: async () => { ++posts; return new Promise(() => {}); },
    inspectRuns: async () => { ++reads; return new Promise(() => {}); },
  })), { code: "recovery_resume_unconfirmed" });
  assert.equal(posts, 1); assert.ok(reads > 0);
  assert.ok(env.elapsed() <= 60000, "submission, reads and backoff share the time cap");
});

test("page exit aborts both submission and confirmation without another request", async () => {
  for (const confirming of [false, true]) {
    const env = environment(); let posts = 0, reads = 0;
    const pending = action(env, { kind: "resume",
      submitResume: async () => { ++posts; if (confirming) throw lost(); return new Promise(() => {}); },
      inspectRuns: async () => { ++reads; return new Promise(() => {}); },
    });
    await new Promise(resolve => setImmediate(resolve));
    env.page.dispatchEvent(new Event("pagehide"));
    await assert.rejects(pending, error => error.name === "AbortError" && error.recoveryActionUncertain);
    assert.equal(posts, 1); assert.equal(reads, confirming ? 1 : 0); assert.equal(env.timers.size, 0);
  }
});

test("target changes and host epochs prevent an older acknowledgement from applying", async () => {
  for (const switched of [false, true]) {
    const env = environment(); let generation = "old", reads = 0;
    const pending = action(env, { token: "old-token", epoch: () => generation,
      submitResume: async () => { if (switched) generation = "new"; throw lost(); },
      inspectRuns: async () => { ++reads; return { data: { items: [run] }, writeToken: "new-token" }; },
    });
    await assert.rejects(env.settle(pending), error => switched ?
      error.name === "AbortError" : error.code === "write_token_conflict");
    assert.equal(reads, switched ? 0 : 1);
  }
});

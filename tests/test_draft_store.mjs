import assert from "node:assert/strict";
import test from "node:test";

import { createDraftStore } from "../app/web/js/features/chat/draft-store.js";

test("a lost saved-text acknowledgement is confirmed by one read without another draft write", async () => {
  const originalWindow = globalThis.window, originalFetch = globalThis.fetch;
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  const image = "a".repeat(32), key = "default/edit-input";
  let saved = { revision: 1, text: "", attachments: [], submissions: [] };
  let writes = 0;
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET") return Response.json({ ok: true, data: saved });
    assert.equal(options.method, "PUT"); ++writes;
    saved = { ...JSON.parse(options.body), revision: saved.revision + 1 };
    throw Object.assign(new Error("draft saved but acknowledgement lost"), { code: "network_error" });
  };
  try {
    const store = createDraftStore({ onRestore() {}, onError() {}, onSaved() {} });
    store.select(key); assert.equal(await store.ensureLoaded(key), true);
    store.edit(key, "replacement input", [image], true);
    assert.equal(await store.flush(key), true);
    assert.equal(store.isDraftDurable(key, "replacement input", [image]), true);
    assert.equal(await store.refreshSessionSubmissions(key), true);
    assert.equal(store.isDraftDurable(key, "replacement input", [image]), true);
    assert.equal(store.isDraftDurable(key, "other input", [image]), false);
    assert.equal(store.isDraftDurable(key, "replacement input", []), false);
    assert.equal(writes, 1);
  } finally {
    globalThis.window = originalWindow; globalThis.fetch = originalFetch;
  }
});

for (const claim of [false, true]) test(claim
  ? "observing a posting state after a lost claim cannot authorize a second client to post"
  : "a lost remote submission response is reconciled by reads without repeating writes", async () => {
  const originalWindow = globalThis.window, originalFetch = globalThis.fetch;
  const id = "c".repeat(32);
  let writes = 0, reads = 0;
  let saved = { revision: 1, text: "", attachments: [],
    submissions: [{ id, text: "remote intent", attachments: [],
      interrupt: false, state: "prepared" }] };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET") {
      ++reads; return Response.json({ ok: true, data: saved });
    }
    ++writes;
    if (options.method === "PUT") {
      assert.deepEqual(JSON.parse(options.body), claim
        ? { state: "posting", expected_state: "prepared" } : { state: "posting" });
      saved = { ...saved, revision: saved.revision + 1,
        submissions: [{ ...saved.submissions[0], state: "posting" }] };
    }
    else if (options.method === "DELETE") saved = { ...saved,
      revision: saved.revision + 1, submissions: [] };
    else throw new Error("Unexpected mutation");
    throw Object.assign(new Error("Relay disconnected after acceptance"),
      { code: "remote_result_unconfirmed" });
  };
  try {
    const key = "default/remote-intent";
    const store = createDraftStore({ onRestore() {}, onError(error) { throw error; }, onSaved() {} });
    store.select(key); assert.equal(await store.ensureLoaded(key), true);
    const initialReads = reads;
    assert.equal(await store.changeSessionSubmissionState(key, id, "posting", claim ? "prepared" : undefined), !claim);
    assert.equal(store.submissions(key)[0].state, "posting");
    assert.equal(writes,1); assert.equal(reads,initialReads+1);
    assert.equal(await store.removeSessionSubmission(key,id), true);
    assert.equal(writes,2); assert.equal(reads,initialReads+2);
    assert.deepEqual(store.submissions(key),[]);
  } finally {
    globalThis.window = originalWindow; globalThis.fetch = originalFetch;
  }
});

test("a queue refresh does not mistake the current tab's unsaved image edit for a peer conflict", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const first = "a".repeat(32);
  const second = "b".repeat(32);
  let revision = 1;
  let saved = { text: "", attachments: [first] };
  const errors = [];
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision,
        submissions: [] } });
    const body = JSON.parse(options.body);
    if (body.revision !== revision)
      return Response.json({ ok: false, error: { code: "draft_conflict",
        message: "The draft changed in another window" } }, { status: 409 });
    saved = { text: body.text, attachments: body.attachments };
    revision += 1;
    return Response.json({ ok: true, data: { ...saved, revision } });
  };
  try {
    const key = "default/images";
    const store = createDraftStore({ onRestore() {}, onError(error) {
      errors.push(error);
    }, onSaved() {} });
    store.select(key);
    assert.equal(await store.ensureLoaded(key), true);
    store.edit(key, "", [first, second]);
    assert.equal(await store.refreshSessionSubmissions(key), true);
    assert.equal(errors.length, 0);
    assert.equal(await store.flush(key), true);
    assert.deepEqual(saved.attachments, [first, second]);
    assert.equal(revision, 2);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("a newer peer draft still blocks an unsaved image edit", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const first = "a".repeat(32);
  const local = "b".repeat(32);
  const peer = "c".repeat(32);
  let revision = 1;
  let saved = { text: "", attachments: [first] };
  const errors = [];
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision,
        submissions: [] } });
    throw new Error("a conflicting local edit must not be written");
  };
  try {
    const key = "default/peer-images";
    const store = createDraftStore({ onRestore() {}, onError(error) {
      errors.push(error);
    }, onSaved() {} });
    store.select(key);
    assert.equal(await store.ensureLoaded(key), true);
    store.edit(key, "", [first, local]);
    saved = { text: "", attachments: [first, peer] };
    revision += 1;
    assert.equal(await store.refreshSessionSubmissions(key), true);
    assert.equal(errors.at(-1)?.code, "draft_conflict");
    assert.equal(await store.flush(key), false);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("drafts above the old text limit save unless the transport explicitly refuses", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  let saved = "";
  let puts = 0;
  const errors = [];
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { revision: 1, text: saved,
        attachments: [] } });
    puts += 1;
    const text = JSON.parse(options.body).text;
    if (text === "transport refusal") return Response.json({ ok: false,
      error: { code: "body_too_large", message: "request too large" } }, { status: 413 });
    saved = text;
    return Response.json({ ok: true, data: { revision: 2, text: saved,
      attachments: [] } });
  };
  try {
    const key = "default/oversized";
    const store = createDraftStore({ onRestore() {}, onError(error) {
      errors.push(error);
    }, onSaved() {} });
    store.select(key);
    assert.equal(await store.ensureLoaded(key), true);
    store.edit(key, "transport refusal", [], true);
    assert.equal(await store.flush(key), false);
    assert.equal(errors.length, 1);
    assert.equal(errors[0].code, "body_too_large");
    assert.equal(puts, 1);
    store.select("");
    store.select(key);
    assert.equal(errors.length, 2, "the unsaved error survives navigation");
    await new Promise((resolve) => setTimeout(resolve, 700));
    assert.equal(errors.length, 2, "oversized text is not retried on a timer");
    const longText = "界".repeat(100000);
    store.edit(key, longText, [], true);
    assert.equal(await store.flush(key), true);
    assert.equal(saved, longText);
    assert.equal(puts, 2);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("a failed send restores its text and images ahead of a newer saved draft", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const firstImage = "a".repeat(32);
  const nextImage = "b".repeat(32);
  let revision = 1;
  let saved = { text: "", attachments: [] };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision } });
    assert.equal(options.method, "PUT");
    const body = JSON.parse(options.body);
    assert.equal(body.revision, revision);
    saved = { text: body.text, attachments: body.attachments,
      run_admission_uncertain: body.run_admission_uncertain };
    revision += 1;
    return Response.json({ ok: true, data: { ...saved, revision } });
  };
  try {
    const store = createDraftStore({ onRestore() {}, onError: (error) => {
      throw error;
    }, onSaved() {} });
    const key = "default/qa";
    store.select(key);
    await store.flush(key);
    store.edit(key, "submitted", [firstImage], true);
    store.clear(key);
    store.edit(key, "next draft", [nextImage], true);
    const recovered = store.restoreUnsent(key, "submitted", [firstImage]);
    assert.deepEqual(recovered, {
      text: "submitted\n\nnext draft",
      attachments: [firstImage, nextImage], merged: true,
    });
    assert.equal(await store.flush(key), true);
    assert.deepEqual(saved, {
      text: recovered.text, attachments: recovered.attachments,
      run_admission_uncertain: false,
    });
    assert.equal(store.clearIfMatches(key, "submitted", [firstImage]), false);
    store.edit(key, "submitted", [nextImage], true);
    assert.deepEqual(store.restoreUnsent(key, "submitted", [firstImage]), {
      text: "submitted", attachments: [firstImage, nextImage], merged: true,
    });
    assert.equal(await store.flush(key), true);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("an edit before draft loading keeps the persisted run review guard", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  let releaseGet;
  const getReady = new Promise((resolve) => { releaseGet = resolve; });
  let saved;
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET") {
      await getReady;
      return Response.json({ ok: true, data: { revision: 1,
        text: "prior text", attachments: [], run_admission_uncertain: true } });
    }
    saved = JSON.parse(options.body);
    return Response.json({ ok: true, data: { ...saved, revision: 2 } });
  };
  try {
    const key = "default/slow-load";
    let restored;
    const store = createDraftStore({
      onRestore(text, _attachments, uncertain) {
        restored = { text, uncertain };
      },
      onError(error) { throw error; },
      onSaved() {},
    });
    store.select(key);
    assert.equal(store.isLoaded(key), false);
    store.edit(key, "typed during load", [], true);
    releaseGet();
    assert.equal(await store.flush(key), true);
    assert.equal(store.isLoaded(key), true);
    assert.deepEqual(restored, { text: "typed during load", uncertain: true });
    assert.equal(saved.text, "typed during load");
    assert.equal(saved.run_admission_uncertain, true);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("an uncertain run blocks retry across draft edits and reload until acknowledged", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  let revision = 0;
  let saved = { text: "", attachments: [], run_admission_uncertain: false };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision } });
    const body = JSON.parse(options.body);
    assert.equal(body.revision, revision);
    saved = { text: body.text, attachments: body.attachments,
      run_admission_uncertain: body.run_admission_uncertain };
    revision += 1;
    return Response.json({ ok: true, data: { ...saved, revision } });
  };
  try {
    const key = "default/review";
    const first = createDraftStore({ onRestore() {}, onError: (error) => {
      throw error;
    }, onSaved() {} });
    first.select(key);
    first.edit(key, "maybe sent", [], true);
    first.setRunUncertain(key, true);
    assert.equal(await first.flush(key), true);
    // select() may finish its initial GET after the edit and schedule a flush.
    await new Promise((resolve) => setTimeout(resolve, 10));
    assert.equal(await first.flush(key), true);
    assert.equal(saved.run_admission_uncertain, true);
    const restored = createDraftStore({ onRestore() {}, onError: (error) => {
      throw error;
    }, onSaved() {} });
    restored.select(key);
    assert.equal(await restored.flush(key), true);
    assert.equal(restored.isRunUncertain(key), true);
    restored.edit(key, "new draft", [], true);
    assert.equal(await restored.flush(key), true);
    assert.equal(saved.run_admission_uncertain, true);
    restored.setRunUncertain(key, false);
    assert.equal(await restored.flush(key), true);
    assert.equal(saved.run_admission_uncertain, false);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("an in-flight submission survives refresh while the next draft stays editable", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const firstImage = "a".repeat(32);
  let revision = 0;
  let saved = { text: "", attachments: [], run_admission_uncertain: false,
    submissions: [] };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision } });
    const body = JSON.parse(options.body);
    assert.equal(body.revision, revision);
    saved = { text: body.text, attachments: body.attachments,
      run_admission_uncertain: body.run_admission_uncertain,
      submissions: body.submissions };
    revision += 1;
    return Response.json({ ok: true, data: { ...saved, revision } });
  };
  try {
    const key = "default/durable";
    const first = createDraftStore({ onRestore() {}, onError(error) {
      throw error;
    }, onSaved() {} });
    first.select(key);
    assert.equal(await first.ensureLoaded(key), true);
    const submission = { id: "f".repeat(32), text: "first message",
      attachments: [firstImage], interrupt: false };
    const posting = { ...submission, state: "posting" };
    first.edit(key, submission.text, submission.attachments);
    assert.equal(first.stageSubmission(key, submission), true);
    assert.equal(first.stageSubmission(key, submission), false);
    assert.equal(await first.flush(key), true);
    assert.deepEqual(saved.submissions, [posting]);
    assert.equal(first.clearIfMatches(key, submission.text,
      submission.attachments), true);
    first.edit(key, "next draft", []);
    assert.equal(await first.flush(key), true);
    assert.equal(saved.text, "next draft");
    assert.deepEqual(saved.submissions, [posting]);

    let restored;
    const reopened = createDraftStore({ onRestore(text, attachments,
      uncertainRun, pending) {
      restored = { text, attachments, uncertainRun, pending };
    }, onError(error) { throw error; }, onSaved() {} });
    reopened.select(key);
    assert.equal(await reopened.ensureLoaded(key), true);
    assert.deepEqual(restored, { text: "next draft", attachments: [],
      uncertainRun: false, pending: posting });
    assert.equal(reopened.clearSubmission(key, submission.id), true);
    assert.equal(await reopened.flush(key), true);
    assert.equal(saved.text, "next draft");
    assert.deepEqual(saved.submissions, []);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("multiple pending submissions keep their order and state across reload", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  let revision = 0;
  let saved = { text: "", attachments: [], run_admission_uncertain: false,
    submissions: [] };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: { ...saved, revision } });
    const body = JSON.parse(options.body);
    assert.equal(body.revision, revision);
    saved = { text: body.text, attachments: body.attachments,
      run_admission_uncertain: body.run_admission_uncertain,
      submissions: body.submissions };
    revision += 1;
    return Response.json({ ok: true, data: { ...saved, revision } });
  };
  try {
    const key = "default/ordered";
    const first = { id: "1".repeat(32), text: "first",
      attachments: [], interrupt: false, state: "prepared" };
    const second = { id: "2".repeat(32), text: "second",
      attachments: [], interrupt: true, state: "prepared" };
    const store = createDraftStore({ onRestore() {}, onError(error) {
      throw error;
    }, onSaved() {} });
    store.select(key);
    assert.equal(await store.ensureLoaded(key), true);
    assert.equal(store.appendSubmission(key, first), true);
    assert.equal(store.appendSubmission(key, second), true);
    assert.equal(store.appendSubmission(key, second), false);
    assert.equal(await store.flush(key), true);
    assert.deepEqual(saved.submissions, [first, second]);

    const reopened = createDraftStore({ onRestore() {}, onError(error) {
      throw error;
    }, onSaved() {} });
    reopened.select(key);
    assert.equal(await reopened.ensureLoaded(key), true);
    assert.deepEqual(reopened.submissions(key), [first, second]);
    assert.equal(reopened.updateSubmissionState(key, first.id, "posting"), true);
    assert.equal(await reopened.flush(key), true);
    assert.deepEqual(saved.submissions, [{ ...first, state: "posting" }, second]);
    assert.equal(reopened.clearSubmission(key, first.id), true);
    assert.equal(await reopened.flush(key), true);
    assert.deepEqual(saved.submissions, [second]);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

test("composer profile and per-message snapshots survive edits and reload", async () => {
  const originalWindow = globalThis.window;
  const originalFetch = globalThis.fetch;
  const firstProfile = { model_id: "ornith-1.5-35b",
    reasoning_effort: "medium", permission_profile: "balanced" };
  const secondProfile = { ...firstProfile, reasoning_effort: "high" };
  let saved = { revision: 1, text: "", attachments: [],
    run_admission_uncertain: false, submissions: [],
    composer_profile: firstProfile };
  globalThis.window = { setTimeout, clearTimeout, addEventListener() {} };
  globalThis.fetch = async (_path, options) => {
    if (options.method === "GET")
      return Response.json({ ok: true, data: saved });
    const body = JSON.parse(options.body);
    if (body.revision !== saved.revision)
      return Response.json({ ok: false, error: { code: "draft_conflict",
        message: "The draft changed in another window" } }, { status: 409 });
    saved = { ...body, revision: saved.revision + 1 };
    return Response.json({ ok: true, data: saved });
  };
  try {
    const key = "default/profiles";
    const store = createDraftStore({ onRestore() {}, onError(error) {
      throw error;
    }, onSaved() {} });
    store.select(key);
    store.edit(key, "typed before load", []);
    assert.equal(await store.ensureLoaded(key), true);
    assert.deepEqual(store.composerProfile(key), firstProfile);
    assert.equal(await store.flush(key), true);
    assert.deepEqual(saved.composer_profile, firstProfile);
    const first = { id: "a".repeat(32), text: "first", attachments: [],
      interrupt: false, state: "prepared", profile: firstProfile };
    assert.equal(store.appendSubmission(key, first), true);
    assert.equal(store.setComposerProfile(key, secondProfile), true);
    assert.equal(store.profileSaveState(key), "saving");
    const second = { ...first, id: "b".repeat(32), text: "second",
      profile: secondProfile };
    assert.equal(store.appendSubmission(key, second), true);
    assert.equal(await store.flush(key), true);
    assert.deepEqual(saved.submissions, [first, second]);
    assert.deepEqual(saved.composer_profile, secondProfile);
    assert.equal(store.profileSaveState(key), "saved");
    const errors = [];
    const reopened = createDraftStore({ onRestore() {}, onError(error) {
      errors.push(error);
    }, onSaved() {} });
    reopened.select(key);
    assert.equal(await reopened.ensureLoaded(key), true);
    assert.deepEqual(reopened.submissions(key), [first, second]);
    assert.deepEqual(reopened.composerProfile(key), secondProfile);
    assert.equal(reopened.isSubmissionDurable(key, { ...first,
      profile: secondProfile }), false);
    const peerProfile = { ...secondProfile, permission_profile: "read-only" };
    assert.equal(store.setComposerProfile(key, peerProfile), true);
    assert.equal(await store.flush(key), true);
    assert.equal(reopened.setComposerProfile(key,
      { ...secondProfile, permission_profile: "full-access" }), true);
    assert.equal(reopened.profileSaveState(key), "saving");
    assert.equal(await reopened.flush(key), false);
    assert.equal(reopened.profileSaveState(key), "error");
    assert.equal(errors.at(-1)?.code, "draft_conflict");
    assert.deepEqual(saved.composer_profile, peerProfile);
  } finally {
    globalThis.window = originalWindow;
    globalThis.fetch = originalFetch;
  }
});

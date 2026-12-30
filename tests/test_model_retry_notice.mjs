import assert from "node:assert/strict";
import test from "node:test";
import { readFileSync } from "node:fs";
import { eventsToTimeline } from "../app/web/js/features/chat/timeline.js";
import { modelRetryCopy, modelWaitKey, updateModelRetryCountdowns } from "../app/web/js/features/chat/model-retry.js";
import { loadLocale } from "../app/web/js/i18n.js";
import { modelErrorMessage } from "../app/web/js/utils/model-errors.js";

const event = (kind, id, fields = {}) => ({ kind, event_id: id, run_id: "a",
  agent_turn: 2, time: id * 1e6, ...fields });
const retry = (id, fields = {}) => event("model_retry", id, {
  model_error_kind: "rate_limited", model_http_status: 429,
  model_attempts: 1, model_retry_after_ms: 8000, ...fields });
const notices = events => eventsToTimeline(events).filter(item => item.kind === "retry");

test("repeated failures update one notice; starting another attempt is not recovery", () => {
  const items = notices([event("agent_start", 1), event("model_start", 2),
    retry(3), retry(4, { model_attempts: 2 }), retry(5, { model_attempts: 2, model_retry_after_ms: 0 })]);
  assert.equal(items.length, 1);
  assert.equal(items[0].attempts, 2);
  assert.equal(items[0].retryWaiting, false);
  assert.equal(items[0].sourceEventId, 3);
  assert.equal(items[0].state, "running");
});

test("run wait labels match the timeline and clear on the next attempt", () => {
  assert.equal(modelWaitKey("waiting_request_limit"), "recovery.waiting.requestLimit");
  assert.equal(modelWaitKey("waiting_allowance"), "recovery.waiting.allowance");
  assert.equal(modelWaitKey("running"), "");
  const item = { httpStatus: 429, waitKind: "waiting_request_limit", errorKind: "daily_request_limit",
    retryWaiting: true, retryAt: 10000, attempts: 2 };
  const connecting = modelRetryCopy({ ...item, retryWaiting: false });
  assert.notEqual(modelRetryCopy(item).title, connecting.title);
  assert.doesNotMatch(connecting.detail, /daily request limit|每日请求/);
});

test("HTTP success is not presented as an error code on interrupted streams", () => {
  const item = { httpStatus: 200, waitKind: "waiting_stream", errorKind: "network",
    retryWaiting: true, retryAt: 5000, attempts: 1 };
  assert.doesNotMatch(modelRetryCopy(item, 0).title, /200/);
  assert.match(modelRetryCopy({ ...item, httpStatus: 502 }, 0).title, /502/);
});

test("only nonempty model output or a completed model call removes its notice", () => {
  for (const kind of ["model_text_delta", "model_reasoning_delta"]) {
    assert.equal(notices([retry(1), event(kind, 2, { text: "" })]).length, 1);
    assert.equal(notices([retry(1), event(kind, 2, { text: "valid output" })]).length, 0);
  }
  assert.equal(notices([retry(1), event("model_done", 2, { success: true, model_tool_call_count: 1 })]).length, 0);
});

test("recovery preserves earlier partial output and another run's pending notice", () => {
  const items = eventsToTimeline([event("model_text_delta", 1, { text: "Existing partial answer" }),
    retry(2), retry(3, { run_id: "b" }), event("model_reasoning_delta", 4, { text: "Recovered" })]);
  assert.equal(items.find(item => item.kind === "assistant").text, "Existing partial answer");
  assert.deepEqual(items.filter(item => item.kind === "retry").map(item => item.runKey), ["b"]);
});

test("a later interruption can show the same notice again without retaining resolved copies", () => {
  const items = eventsToTimeline([retry(1), event("model_text_delta", 2, { text: "A" }),
    retry(3, { model_attempts: 2 }), retry(4, { model_attempts: 3 })]);
  assert.equal(items.filter(item => item.kind === "retry").length, 1);
  assert.equal(items.find(item => item.kind === "retry").attempts, 3);
  assert.equal(items.find(item => item.kind === "assistant").text, "A");
});

test("final failure or cancellation replaces pending progress without erasing partial text", () => {
  for (const kind of ["error", "agent_done"]) {
    const items = eventsToTimeline([event("agent_start", 1),
      event("model_text_delta", 2, { text: "Keep this" }), retry(3),
      event(kind, 4, { success: false, text: kind === "error" ? "Final failure" : "" })]);
    assert.equal(items.filter(item => item.kind === "retry").length, 0);
    assert.equal(items.find(item => item.kind === "assistant").text, "Keep this");
    assert.equal(items.find(item => item.kind === "assistant").state, kind === "error" ? "failed" : "cancelled");
  }
});

test("reused run IDs and late progress do not resurrect completed errors", () => {
  assert.equal(notices([retry(1), event("agent_done", 2, { success: true }), retry(3)]).length, 0);
  assert.equal(notices([event("agent_start", 1), retry(2), event("agent_start", 3)]).length, 0);
  assert.equal(notices([retry(1), event("model_text_delta", 2, { run_id: "b", text: "Unrelated" })]).length, 1);
});

test("delegated Agents sharing the root run ID cannot hide its 403", () => {
  const root = { agent_id: 177, agent_depth: 0 };
  const child = { agent_id: 178, agent_depth: 1 };
  const sibling = { agent_id: 179, agent_depth: 1 };
  const events = [event("agent_start", 1, root), event("agent_start", 2, child),
    event("agent_start", 3, sibling), retry(4, child),
    event("agent_done", 5, { ...child, success: true }),
    event("error", 6, sibling),
    retry(7, { ...root, model_http_status: 403, model_wait_kind: "waiting_forbidden" })];
  const [notice] = notices(events);
  assert.equal(notices(events).length, 1);
  assert.equal(notice.httpStatus, 403);
  assert.equal(notice.turnState, "running");
  assert.equal(notices([...events, event("agent_done", 8, root)]).length, 0);
});

test("a final error before output retains an explicit retry target for the original input", () => {
  const items = eventsToTimeline([event("agent_start", 1, { agent_depth: 0,
    user_message_sequence: 2, text: "Original question" }), retry(2),
    event("error", 3, { text: "Final failure" })]);
  assert.equal(items.find(item => item.kind === "error").retryPrompt.text, "Original question");
  assert.equal(items.find(item => item.kind === "error").retryPrompt.sequence, 2);
  assert.equal(items.some(item => item.kind === "retry"), false);
});

test("countdown updates text in place and does not restart its deadline", () => {
  const detail = { textContent: "" };
  const node = { dataset: { retryAt: "10000", retryWaiting: "true", retryAttempts: "2" },
    querySelector: () => detail };
  const container = { querySelectorAll: () => [node] };
  updateModelRetryCountdowns(container, 2000);
  assert.match(detail.textContent, /8/);
  updateModelRetryCountdowns(container, 5000);
  assert.match(detail.textContent, /5/);
  assert.equal(node.dataset.retryAt, "10000");
  assert.equal(updateModelRetryCountdowns({ querySelectorAll: () => [] }, 5000), 0);
});

test("rate limit notices and countdowns use the UI language, without provider prose", async () => {
  const fetch = globalThis.fetch;
  globalThis.fetch = async path => Response.json(JSON.parse(readFileSync(
    new URL(String(path).replace(/^\//, ""), new URL("../app/web/", import.meta.url)), "utf8")));
  try {
    for (const [locale, pattern] of [["zh-CN", /限流/], ["en-US", /rate limited/]]) {
      await loadLocale(locale);
      const copy = modelRetryCopy({ httpStatus: 429, errorKind: "rate_limited", attempts: 2,
        retryWaiting: true, retryAt: 10000, text: "private-provider-prose" }, 2000);
      assert.match(copy.title, pattern);
      assert.match(copy.title, /429/);
      assert.match(copy.detail, /8/);
      assert.doesNotMatch(JSON.stringify(copy), /private-provider-prose/);
      const summary = modelErrorMessage("invalid_response", "fallback", { reason: "summary_exhausted" });
      assert.match(summary, locale === "zh-CN" ? /摘要.*用完/ : /Summary.*No attempts/);
      assert.notEqual(summary, modelErrorMessage("invalid_response", "fallback", { reason: "stream_disabled" }));
      const progress = modelRetryCopy({ attempts: 2, retryWaiting: true, retryAt: 10000 }, 2000);
      for (const [waitKind, errorKind] of [["waiting_network", "network"], ["waiting_network", "timeout"],
        ["waiting_network", "invalid_response"], ["waiting_response", "invalid_response"],
        ["waiting_compaction", "waiting_compaction"], ["waiting_verification", "waiting_verification"],
        ["waiting_rate_limit", "rate_limited"]]) {
        const recovering = modelRetryCopy({ waitKind, errorKind, attempts: 2,
          retryWaiting: true, retryAt: 10000 }, 2000);
        assert.equal(recovering.detail, progress.detail, `${locale} ${waitKind} ${errorKind}`);
      }
    }
  } finally { globalThis.fetch = fetch; }
});

test("condition waits do not promise another model call after a countdown", () => {
  const copy = modelRetryCopy({ errorKind: "waiting_model", attempts: 11, retryWaiting: true, retryAt: 1000 }, 2000);
  assert.match(copy.title, /Waiting|等待/);
  assert.doesNotMatch(copy.detail, /12|即将|scheduled|Connecting/);
  const detail={textContent:""};
  updateModelRetryCountdowns({querySelectorAll:()=>[{dataset:{retryKind:"waiting_model",retryAt:"1000",retryWaiting:"true",retryAttempts:"11"},querySelector:()=>detail}]},2000);
  assert.equal(detail.textContent,copy.detail);
});

test("a retained 403 shows timed recovery and clears after model output", () => {
  const denied = retry(2, { model_error_kind: "authentication_failed", model_wait_kind: "waiting_forbidden",
    model_http_status: 403, model_attempts: 11, model_retry_after_ms: 300000,
    model_request_bytes: 824731 });
  const [waiting] = notices([denied]);
  const copy = modelRetryCopy(waiting, 7000);
  assert.match(copy.title, /403/);
  assert.match(copy.detail, /295/);
  assert.match(copy.detail, /824[,.\s]731/);
  assert.doesNotMatch(copy.detail, /credentials|凭据|API/);
  const started = { ...denied, event_id: 3, model_retry_after_ms: 0 };
  assert.equal(notices([denied, started])[0].retryWaiting, false);
  assert.equal(notices([denied, started, event("model_text_delta", 4, { text: "Recovered" })]).length, 0);
});

test("waiting preserves the original diagnosis and the exact recovery stage", () => {
  const notice = { errorKind: "invalid_request", waitKind: "waiting_model",
    httpStatus: 400, attempts: 1, retryWaiting: true, retryAt: 1000 };
  const copy = modelRetryCopy(notice, 2000);
  assert.match(copy.title, /400/);
  assert.match(copy.detail, /API/);
  assert.doesNotMatch(copy.detail, /scheduled|try again in|秒后/);
  const cooldown = modelRetryCopy({ ...notice, errorKind: "upstream_rate_limited",
    waitKind: "waiting_rate_limit", httpStatus: 429, retryAt: 4000 }, 2000);
  assert.match(cooldown.detail, /2/);
});

test("invalid responses show the automatic retry countdown", () => {
  const copy = modelRetryCopy({ errorKind: "invalid_response", waitKind: "waiting_response",
    retryWaiting: true, attempts: 1, retryAt: 7000 }, 2000);
  assert.match(copy.detail, /5/);
  assert.doesNotMatch(copy.detail, /配置|condition/);
});

test("tool failures count down to model continuation without configuration changes", () => {
  const item = { retryWaiting: true, errorKind: "waiting_tools", retryAt: 8500, attempts: 10 };
  const copy = modelRetryCopy(item, 2000);
  assert.match(copy.detail, /7/);
  assert.doesNotMatch(copy.detail, /10|配置|condition/);
  assert.notEqual(modelRetryCopy(item, 9000).detail, copy.detail);
});

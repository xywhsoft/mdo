import { setUiAttribute as writeUiAttribute, setUiText as writeUiText, uiMessage, currentLocale, subscribeLocale, t } from "../../i18n.js";

import { element, clear, formatClock, errorMessage, toast } from "../../utils/dom.js";
import { copyText } from "../../utils/clipboard.js";
import { parsePromptContext, promptContextText, CONTEXT_START } from "./prompt-context.js";
import { promptContextChips } from "./context-chips.js";
import { attachmentUrl } from "../../api/client.js";
import { targetImage } from "../../api/target-image.js";
import { readCompleteSessionEventText } from "../../state/sessions.js";
import { createRequestRecovery } from "../../api/request-recovery.js";
import { mountIcons } from "../../components/icons.js";
import { createMarkdownRenderer } from "./markdown.js";
import { artifactPreviewNode } from "./artifact-preview.js";

import { labelImageName } from "./image-names.js";
import { toolCallSummary, toolFileTarget, toolSectionNode } from "./tool-content.js";
import { createFileEvidence } from "./reply-files.js";
import { interruptedToolNotice } from "./tool-recovery.js";
import { indexDelegations, insertAgentNodes } from "./delegations.js";
import { agentGroupNode, refreshDurations } from "./agent-threads.js";
import { conversationGroups, conversationProcessSummary } from "./conversation-history.js";
import { insertConversationNotices } from "./conversation-notices.js";
import { createHistoryWindow } from "./history-window.js";
import { createConversationNavigation } from "./conversation-navigation.js";
import { modelErrorMessage, modelErrorTitle } from "../../utils/model-errors.js";
import { modelRetryNode, modelRetryInlineNode, updateModelRetryCountdowns } from "./model-retry.js";
import { createStreamScroll } from "./stream-scroll.js";
import { appendTurnChanges, createTurnChanges } from "./turn-changes.js";
import { conversationTurnActions } from "./turn-actions.js";
import { messageActionIcon as actionIcon, messageActionButton, messageCopyButton, messageRetryMenu } from "./message-actions.js";

// Live disclosures keep their interactive shell while their contents change.
// Replacing a summary between pointer press and release loses the activation.
const liveRowUpdates = new WeakMap();
function sameRenderValue(previous, next, ignoreTurnState = false) {
  if (previous === next) return true;
  if (!previous || !next || typeof previous !== "object" || typeof next !== "object" ||
      Array.isArray(previous) !== Array.isArray(next)) return false;
  const keys = Object.keys(previous);
  return keys.length === Object.keys(next).length && keys.every(key =>
    (ignoreTurnState && key === "turnState") || (Object.hasOwn(next, key) && sameRenderValue(previous[key], next[key])));
}

export function searchResultTop(row, content, searchBottom, viewportBottom, lineHeight = 24) {
  const room = Math.max(0, viewportBottom - searchBottom);
  const firstLine = Math.min(content.height, lineHeight);
  // A short viewport can fit the header or the first text line, but not both.
  // Give the search result's text priority; larger views retain its metadata.
  return room < content.top - row.top + firstLine ? content.top : row.top;
}

function eventRunKey(event) {
  const run = String(event.run_id || event.agent_id || event.event_id);
  // Delegated Agents can share the root's run ID while owning their own
  // output, retry notices, and terminal events.
  return event.agent_depth > 0 ? `${run}/agent/${event.agent_id || event.agent_depth}` : run;
}

function durationLabel(seconds) {
  const number = new Intl.NumberFormat(currentLocale(),
    { minimumFractionDigits: 1, maximumFractionDigits: 1 });
  const value = seconds < 0.1 ? `<${number.format(0.1)}` : number.format(seconds);
  return t("timeline.seconds", { seconds: value }, `${value} 秒`);
}

function historyBoundaryText(event) {
  // Existing journals use one kind for both operations. Translate only the
  // server's canonical markers; imported/custom history notes stay verbatim.
  if (event.text === "会话历史已清空")
    return t("timeline.historyCleared", {}, "会话历史已清空");
  if (!event.text || event.text === "会话历史已截断")
    return t("timeline.historyTruncated", {}, "会话历史已截断");
  return event.text;
}

function recoveryResolvedText(event) {
  // Translate xwork's canonical markers, never imported or tool-authored text.
  if (event.text === "Pending tool call was retried after explicit recovery preflight.")
    return t("timeline.toolRecoveryCompleted", {}, "已处理上次未完成的工具调用。");
  if (event.text === "Pending tool call was not retried and was recorded as uncertain.")
    return t("timeline.toolRecoveryUncertain", {}, "上次工具执行的结果无法确认，已交给 Agent 继续处理。");
  return event.text || t("timeline.recoveryResolved", {}, "会话已恢复");
}

function durableToolKey(event, prompt) {
  if (event.agent_depth !== 0 || !(Number(event.schema_version) >= 3) ||
      !Number.isSafeInteger(prompt?.sequence) || prompt.sequence <= 0 ||
      !Number.isSafeInteger(prompt.sourceEventId) || prompt.sourceEventId <= 0 ||
      !Number.isSafeInteger(Number(event.agent_turn)) || Number(event.agent_turn) <= 0 ||
      !event.tool_name || !event.tool_call_id) return null;
  return JSON.stringify([prompt.sourceEventId, prompt.sequence, Number(event.agent_turn),
    event.tool_name, event.tool_call_id]);
}

function completeTextSpan(event, start = 0, end = (event.text || "").length) {
  return { eventId: event.event_id, kind: event.kind, start, end,
    ...(event.projection_epoch ? { epoch: event.projection_epoch } : {}),
    ...(event.aggregate_end_id ? { endEventId: event.aggregate_end_id } : {}) };
}

function appendOrCreate(items, streams, event, kind, role, key, section = "") {
  const rowKey = key + section;
  let item = streams.get(rowKey);
  if (!item) {
    item = { key: rowKey, kind, role, text: "", time: event.time, state: "running", meta: "" };
    items.push(item);
    streams.set(rowKey, item);
  }
  const start = item.text.length;
  item.text += event.text ?? "";
  if (event.text_truncated) {
    item.textTruncated = true;
    (item.copySpans ??= []).push(completeTextSpan(event, start, item.text.length));
  }
  return item;
}

export function eventsToTimeline(events, historyLost = false,
  { showHistoryTruncations = true, historyNotices = [] } = {}) {
  const items = [];
  const tools = new Map();
  const modelStarts = new Map();
  const toolStageDurations = new Map();
  const runUsages = new Map();
  let removedRows = 0;
  const streams = new Map();
  const promptsByRun = new Map();
  const promptsBySource = new Map();
  const promptsByEpoch = new Map();
  const recoveryStarts = new Map();
  const resumableTools = new Map();
  const resumedEpochs = new Set();
  let latestMainPrompt = null;
  const runEpochs = new Map();
  const terminalRuns = new Map();
  const compactions = new Map();
  const compactInputs = new Map();
  const awaitingUsage = new Map();
  function compactBasis(basis) {
    switch (basis) {
      case "usage": return t("timeline.compactUsage");
      case "calibrated": return t("timeline.compactCalibrated");
      case "estimate": return t("timeline.compactEstimate");
      case "tools_changed": return t("timeline.compactToolsChanged");
      case "conditions_changed": return t("timeline.compactConditionsChanged");
      case "window_changed": return t("timeline.compactWindowChanged");
      default: return "";
    }
  }
  function compactText(event, scope) {
    const input = event.context?.estimated_input_tokens;
    if (event.kind === "compaction_start") {
      compactInputs.set(scope, input);
      const context = event.context;
      const parts = [event.text || t("timeline.compacting", {}, "正在整理上下文…"), compactBasis(context?.basis)];
      if (context?.basis && context.input_budget_tokens > 0)
        parts.push(t("timeline.compactBudget") + " " + context.input_budget_tokens.toLocaleString());
      return parts.filter(Boolean).join(" · ");
    }
    const before = compactInputs.get(scope);
    const reasons = {
      compaction_no_gain: t("timeline.compactNoGain", {}, "整理后没有节省上下文，保留原历史"),
      partial_length: t("timeline.compactTruncated", {}, "摘要被截断，未写入历史"),
      compaction_quality: t("timeline.compactQuality", {}, "摘要缺少必要信息，未写入历史"),
      compaction_failed: t("timeline.compactFailed", {}, "整理失败，保留原历史"),
    };
    const done = event.kind === "compaction_done";
    const parts = [done ? (event.text || t("timeline.compacted", {}, "上下文整理完成"))
      : (Object.hasOwn(reasons, event.text) ? reasons[event.text]
        : event.text || t("timeline.compactionRejected", {}, "上下文整理未应用"))];
    if (done && Number.isFinite(before) && Number.isFinite(input))
      parts.push(`≈${before.toLocaleString()} → ≈${input.toLocaleString()} tokens`);
    if (done) {
      compactInputs.delete(scope);
      if (before > 0 && Number.isFinite(input) && input < before)
        parts.push(t("timeline.compactSaved") + " ≈" + (before - input).toLocaleString() +
          " (" + Math.round(100 * (before - input) / before) + "%)");
      const c = event.context;
      if (c?.summary_tokens > 0 && c.active_tokens >= c.tool_tokens + c.summary_tokens) {
        parts.push(t("timeline.compactRetained") + " ≈" +
          (c.active_tokens - c.tool_tokens - c.summary_tokens).toLocaleString());
        parts.push(t("timeline.compactSummary") + " ≈" + c.summary_tokens.toLocaleString());
      }
      if (c?.tool_tokens > 0) parts.push(t("timeline.compactTools") + " ≈" + c.tool_tokens.toLocaleString());
      if (c?.basis === "calibrated") parts.push(compactBasis(c.basis));
    }
    for (const [label, value] of [
      [t("timeline.compactInput", {}, "输入"), event.input_tokens],
      [t("timeline.compactOutput", {}, "输出"), event.output_tokens],
      [t("timeline.compactCached", {}, "缓存命中"), event.model_usage?.cached_input_tokens],
    ]) if (Number.isFinite(value)) parts.push(`${label} ${value.toLocaleString()}`);
    return parts.join(" · ");
  }
  const scopedModelKey = (event, runKey, epoch, scope) => {
    const compaction = compactions.get(scope)?.sourceEventId;
    return `${runKey}-${epoch}-${event.agent_turn || 0}${compaction === undefined ? "" : `-compaction-${compaction}`}`;
  };
  const finalErrors = new Map();
  const retryNotices = new Map();
  const boundaries = [...new Set(historyNotices.map(notice => notice.before_event_id)
    .filter(id => Number.isSafeInteger(id) && id > 0))].sort((a, b) => a - b);
  let boundary = 0, streamSection = "";
  function clearRetryNotice(event, runKey, epoch, scope, wholeRun = false) {
    if (!retryNotices.size) return;
    if (!wholeRun) {
      const key = scopedModelKey(event, runKey, epoch, scope);
      const notice = retryNotices.get(key);
      if (notice) {
        notice.retryResolved = true;
        retryNotices.delete(key);
      }
      return;
    }
    for (const [id, notice] of retryNotices) {
      if (notice.runKey === runKey) {
        notice.retryResolved = true;
        retryNotices.delete(id);
      }
    }
  }
  function settleStreams(scope, runKey, epoch, state) {
    // Deletions can shift the start left. Count all of them conservatively,
    // including those after the start. Partial runs scan from the beginning.
    const first = Math.max(0, (runUsages.get(scope)?.firstRow ?? 0) - removedRows);
    let answer;
    for (let i = first; i < items.length; i++) {
      const item = items[i];
      if (item.runKey !== runKey || item.runEpoch !== epoch) continue;
      if (item.kind === "assistant" && (state === "failed" || !item.executionDetail)) answer = item;
      if (item.state === "running" && ["assistant", "reasoning", "tool"].includes(item.kind)) {
        // A later tool error can also mark an earlier, already committed
        // answer failed. Only unfinished text streams need a draft action.
        if (item.kind === "assistant" && state !== "done") item.interruptedDraft = true;
        item.state = state;
      }
    }
    return answer;
  }
  // An explicit history boundary already explains why earlier events are
  // absent. A second generic gap notice would imply an unrelated loss.
  if (historyLost && events[0]?.kind !== "history_truncated" && !historyNotices.some(notice =>
      ["invalid_record", "unreadable_event"].includes(notice.code))) {
    items.push({ key: "history-gap", kind: "system",
      role: t("timeline.recordNotice", {}, "记录提示"),
      text: t("timeline.historyGap", {}, "更早的事件已不在当前记录中。"),
      state: "done", time: 0 });
  }
  for (const event of events) {
    // Never join text across an unreadable section. Keep the warning between
    // the two readable fragments, with distinct stable renderer keys.
    while (boundary < boundaries.length && boundaries[boundary] <= event.event_id) {
      streamSection = `-section-${boundaries[boundary++]}`;
    }
    const sourceKey = event.source?.member ? `${event.source.namespace}/${event.source.member}` : "";
    latestMainPrompt = promptsBySource.get(sourceKey) || null;
    const itemCount = items.length;
    const runKey = eventRunKey(event);
    const epoch = runEpochs.get(runKey) ?? 0;
    const scope = `${runKey}:${epoch}`;
    if ((["model_text_delta", "model_reasoning_delta"].includes(event.kind) && event.text) ||
        event.kind === "model_done" || event.kind === "tool_start" ||
        event.kind === "tool_done" || event.kind === "compaction_done" ||
        event.kind === "compaction_rejected") clearRetryNotice(event, runKey, epoch, scope);
    if (["error", "agent_done", "agent_start"].includes(event.kind)) clearRetryNotice(event, runKey, epoch, scope, true);
    // Settle the original row as well as recording the final event. Otherwise
    // the folded group advertises a live compaction for the rest of the turn.
    if (compactions.has(scope) && ["compaction_start", "compaction_done", "compaction_rejected",
        "agent_done", "error", "agent_start"].includes(event.kind)) {
      compactions.get(scope).state = event.kind === "error" ? "failed" : "done";
      compactions.delete(scope);
    }
    switch (event.kind) {
      case "model_retry": {
        if (terminalRuns.has(`${runKey}:${epoch}`)) break;
        const key = scopedModelKey(event, runKey, epoch, scope);
        let notice = retryNotices.get(key);
        if (!notice) {
          notice = { key: `retry-${key}`, kind: "retry", state: "running", runKey, runEpoch: epoch };
          retryNotices.set(key, notice);
          items.push(notice);
        }
        Object.assign(notice, { time: event.time, errorKind: event.model_error_kind,
          waitKind: event.model_wait_kind,
          requestBytes: Number(event.model_request_bytes || 0),
          httpStatus: Number(event.model_http_status || 0), attempts: Number(event.model_attempts || 0),
          retryWaiting: Number(event.model_retry_after_ms) > 0,
          retryAt: Number(event.time) / 1000 + Number(event.model_retry_after_ms || 0) });
        break;
      }
      case "agent_start":
        runEpochs.set(runKey, Number(event.event_id) || 0);
        runUsages.set(`${runKey}:${Number(event.event_id) || 0}`,
          { firstRow: items.length + removedRows, calls: 0, input: 0, output: 0, modelSeconds: 0,
            valid: true, durationValid: true });
        if (event.goal_continuation) {
          latestMainPrompt = null;
          promptsByRun.delete(runKey);
        } else if (event.agent_depth === 0 && Number(event.user_message_sequence) > 0) {
          latestMainPrompt = {
            sourceEventId: Number(event.event_id),
            sequence: Number(event.user_message_sequence),
            text: event.text || "",
            textTruncated: Boolean(event.text_truncated),
            copySpans: event.text_truncated ? [completeTextSpan(event)] : [],
            attachments: event.attachments || [],
          };
          promptsByRun.set(runKey, latestMainPrompt);
        } else if (!(event.agent_depth > 0)) {
          // Resume adds no user message. Its reply still belongs to the most
          // recent retained main-Agent input, including its images and full
          // text reference. Missing history must never invent an action target.
          if (!(Number(event.schema_version) >= 3 &&
                Number(event.user_message_sequence || 0) === 0)) latestMainPrompt = null;
          if (latestMainPrompt) promptsByRun.set(runKey, latestMainPrompt);
          else promptsByRun.delete(runKey);
        }
        // A run ID can be reused. Keep the input of each execution separately
        // so a later question cannot resolve an earlier question's failure.
        if (!(event.agent_depth > 0))
          promptsByEpoch.set(`${runKey}:${Number(event.event_id) || 0}`,
            promptsByRun.get(runKey));
        if (event.agent_depth > 0) {
          items.push({ key: `subagent-${event.event_id}`, kind: "task",
            role: t("timeline.subagent", {}, "子 Agent"),
            text: event.text || t("timeline.subagentStarted", {}, "子 Agent 已启动"),
            state: "running", time: event.time, meta: `depth ${event.agent_depth}` });
        } else if (event.goal_continuation) {
          items.push({ key: `goal-${event.event_id}`, kind: "system",
            role: t("goal.title"), text: t("goal.continuation"), state: "done", time: event.time,
            sourceEventId: event.event_id });
        } else if (Number(event.schema_version) >= 3 &&
                   Number(event.user_message_sequence || 0) === 0) {
          const start = Number(event.event_id);
          resumedEpochs.add(`${runKey}:${start || 0}`);
          // The durable start admits a new attempt for the same input. Older
          // failures stay in its execution details; a new final error remains
          // public. An HTTP acknowledgement or a child run is not this proof.
          const prompt = promptsByRun.get(runKey);
          if (event.user_message_sequence === 0 &&
              Number.isSafeInteger(prompt?.sequence) && prompt.sequence > 0 &&
              Number.isSafeInteger(prompt.sourceEventId) && prompt.sourceEventId > 0 &&
              Number.isSafeInteger(start) && start > prompt.sourceEventId)
            recoveryStarts.set(prompt, start);
          // A resumed run has no new user message. Older event schemas did not
          // carry a durable message sequence, so keep their original projection.
          items.push({ key: `resume-${event.event_id}`, kind: "system",
            recoveryRecord: true,
            role: t("timeline.recovery", {}, "恢复"),
            text: t("timeline.resumed", {}, "从上次中断处继续运行"), state: "done",
            time: event.time });
        } else {
          items.push({ key: `user-${event.event_id}`, kind: "user",
            ...(/^[a-f0-9]{32}$/.test(event.service_app_id) ? { serviceApplication: event.service_app_id } : {}),
            text: event.text || "", state: "done", time: event.time,
            attachments: Array.isArray(event.attachments) ? event.attachments : [],
            userMessageSequence: Number(event.user_message_sequence || 0),
            sourceEventId: Number(event.event_id),
            textTruncated: Boolean(event.text_truncated),
            copySpans: event.text_truncated ? [completeTextSpan(event)] : [] });
        }
        break;
      case "model_reasoning_delta": {
        const thought = appendOrCreate(items, streams, event, "reasoning",
          t("timeline.reasoning", {}, "思考"),
          `reasoning-${scopedModelKey(event, runKey, epoch, scope)}`, streamSection);
        thought.runKey = runKey;
        thought.runEpoch = epoch;
        break;
      }
      case "model_text_delta":
        {
          const input = event.action_prompt;
          if (!(event.agent_depth > 0) && !promptsByRun.has(runKey) &&
              input?.kind === "agent_start" && !input.goal_continuation && input.agent_depth === 0 && input.schema_version >= 3 &&
              Number.isSafeInteger(input.event_id) && input.event_id > 0 && input.event_id < event.event_id &&
              Number.isSafeInteger(input.user_message_sequence) && input.user_message_sequence > 0 &&
              input.projection_epoch === event.projection_epoch) {
            const prompt = { sourceEventId: input.event_id, sequence: input.user_message_sequence,
              text: input.text || "", textTruncated: Boolean(input.text_truncated),
              copySpans: input.text_truncated ? [completeTextSpan(input)] : [],
              attachments: input.attachments || [] };
            promptsByRun.set(runKey, prompt);
            promptsByEpoch.set(`${runKey}:${epoch}`, prompt);
            if (!latestMainPrompt || prompt.sourceEventId > latestMainPrompt.sourceEventId)
              latestMainPrompt = prompt;
          }
          const answer = appendOrCreate(items, streams, event, "assistant", event.model || "Agent",
            `assistant-${scopedModelKey(event, runKey, epoch, scope)}`, streamSection);
          answer.runKey = runKey;
          answer.runEpoch = epoch;
          answer.retryPrompt = promptsByRun.get(runKey);
        }
        break;
      case "model_done": {
        const checkpoint = awaitingUsage.get(scope);
        if (checkpoint && !event.agent_depth) {
          if (Number.isSafeInteger(event.input_tokens))
            checkpoint.text += " · " + t("timeline.compactNext") + " " + event.input_tokens.toLocaleString();
          awaitingUsage.delete(scope);
        }
        const key = scopedModelKey(event, runKey, epoch, scope);
        const startedAt = modelStarts.get(key);
        const usage = runUsages.get(scope);
        if (usage) {
          const input = Number(event.input_tokens);
          const output = Number(event.output_tokens);
          const elapsed = (Number(event.time) - Number(startedAt)) / 1e6;
          usage.calls += 1;
          if (!Number.isSafeInteger(input) || input < 0 ||
              !Number.isSafeInteger(output) || output < 0 ||
              !Number.isSafeInteger(usage.input + input) ||
              !Number.isSafeInteger(usage.output + output)) usage.valid = false;
          else if (usage.valid) {
            usage.input += input;
            usage.output += output;
          }
          if (startedAt == null || !Number.isFinite(elapsed) || elapsed <= 0)
            usage.durationValid = false;
          else if (usage.durationValid) usage.modelSeconds += elapsed;
        }
        const thought = streams.get(`reasoning-${key}`);
        if (thought) {
          thought.state = event.success ? "done" : "failed";
          thought.durationSeconds = Math.max(0,
            (Number(event.time) - Number(thought.time)) / 1e6);
        }
        const answer = streams.get(`assistant-${key}`);
        if (answer) {
          answer.state = event.success ? "done" : "failed";
          if (!event.success) answer.interruptedDraft = true;
          answer.inputTokens = Number(event.input_tokens || 0);
          answer.outputTokens = Number(event.output_tokens || 0);
          const elapsed = (Number(event.time) - Number(startedAt ?? answer.time)) / 1e6;
          if (startedAt != null && Number.isFinite(Number(startedAt)) && elapsed > 0)
            answer.modelDurationSeconds = elapsed;
          if (elapsed > 0 && answer.outputTokens > 0) answer.tokensPerSecond = answer.outputTokens / elapsed;
        }
        break;
      }
      case "tool_start": {
        const durableKey = durableToolKey(event, promptsByRun.get(runKey));
        const previous = durableKey ? resumableTools.get(durableKey) : null;
        // A resumed journal may restart the same pending call under a new run
        // ID. Keep one card only with the original input, round, name, call ID
        // and complete arguments retained. A completed/failed call is history.
        const reuse = resumedEpochs.has(`${runKey}:${epoch}`) && previous &&
          (previous.runKey !== runKey || previous.runEpoch !== epoch) &&
          ["running", "cancelled"].includes(previous.state) &&
          previous.outputEventId == null && !previous.inputTruncated &&
          event.text_truncated !== true && previous.inputText === (event.text || "");
        if (reuse) {
          // The adopted tool row predates the new run's start.
          const usage = runUsages.get(scope);
          if (usage) usage.firstRow = 0;
          tools.delete(`${previous.runKey}:${previous.runEpoch}:${event.tool_call_id}`);
          // A shutdown before any reply leaves only an empty stopped marker.
          // Once its pending call resumes, the recovery marker explains it.
          const stopped = items.findIndex(item => item.kind === "assistant" &&
            item.state === "cancelled" && !item.text &&
            item.runKey === previous.runKey && item.runEpoch === previous.runEpoch);
          if (stopped !== -1) {
            const [removed] = items.splice(stopped, 1);
            removedRows++;
            if (streams.get(removed.key) === removed) streams.delete(removed.key);
          }
        }
        const item = reuse ? previous : { key: `tool-${event.event_id}` };
        Object.assign(item, {
          kind: "tool",
          role: event.tool_name || t("timeline.tool", {}, "工具"),
          text: event.text || t("timeline.executing", {}, "正在执行…"),
          inputText: event.text || "",
          inputEventId: event.event_id,
          inputTruncated: event.text_truncated === true,
          outputText: "",
          runKey,
          runEpoch: epoch,
          state: "running",
          time: event.time,
          meta: event.tool_call_id || "",
        });
        const interrupted=interruptedToolNotice(event);
        if(interrupted)Object.assign(item,{state:"failed",text:interrupted,outputText:interrupted,recoveryState:"interrupted"});
        if (event.tool_call_id)
          tools.set(`${runKey}:${epoch}:${event.tool_call_id}`, item);
        if (durableKey) resumableTools.set(durableKey, item);
        if (!reuse) items.push(item);
        break;
      }
      case "tool_done": {
        const tool = event.tool_call_id
          ? tools.get(`${runKey}:${epoch}:${event.tool_call_id}`) : null;
        if (tool) {
          delete tool.recoveryState;
          tool.outputText = event.text || (event.success
            ? t("timeline.executionDone", {}, "执行完成")
            : t("timeline.executionFailed", {}, "执行失败"));
          tool.text = tool.outputText;
          tool.outputEventId = event.event_id;
          tool.outputTruncated = event.text_truncated === true;
          tool.state = event.success ? "done" : "failed";
          // Tool start precedes ask/approval; this is wall time, not executor time.
          tool.durationSeconds = Math.max(0,
            (Number(event.time) - Number(tool.time)) / 1e6);
          if (Number.isFinite(tool.durationSeconds) && tool.durationSeconds > 0) {
            const key = `${runKey}:${epoch}`;
            toolStageDurations.set(key,
              (toolStageDurations.get(key) || 0) + tool.durationSeconds);
          }
          tool.artifactId = event.artifact_id;
          tool.artifactEventId = event.event_id;
          tool.artifactPath = event.artifact_path;
        } else {
          const outputText = event.text || (event.success
            ? t("timeline.executionDone", {}, "执行完成")
            : t("timeline.executionFailed", {}, "执行失败"));
          items.push({ key: `tool-${event.event_id}`, kind: "tool",
            role: event.tool_name || t("timeline.tool", {}, "工具"), text: outputText,
            inputText: "", outputText,
            outputEventId: event.event_id,
            outputTruncated: event.text_truncated === true,
            artifactId: event.artifact_id, artifactPath: event.artifact_path,
            artifactEventId: event.event_id,
            state: event.success ? "done" : "failed", time: event.time });
        }
        break;
      }
      case "task_updated":
        items.push({ key: `task-${event.event_id}`, kind: "task",
          role: t("timeline.backgroundTask", {}, "后台任务"),
          text: event.text || t("timeline.taskUpdated", { id: event.task_id },
            `任务 #${event.task_id} 已更新`),
          state: event.terminal ? "done" : "running", time: event.time,
          meta: event.task_id ? `task ${event.task_id}` : "" });
        break;
      case "artifact_created":
        items.push({ key: `artifact-${event.event_id}`, kind: "system",
          executionDetail: true,
          role: t("timeline.artifact", {}, "产物"),
          text: event.artifact_path || event.text || t("timeline.artifactCreated", {}, "已创建产物"),
          artifactId: event.artifact_id,
          artifactEventId: event.event_id,
          state: "done", time: event.time });
        break;
      case "compaction_start":
      case "compaction_done":
      case "compaction_rejected":
        items.push({ key: `context-${event.event_id}`, kind: "system",
          executionDetail: true,
          role: t("timeline.context", {}, "上下文"),
          text: compactText(event, scope),
          state: event.kind === "compaction_start" ? "running" : "done", time: event.time });
        if (event.kind === "compaction_start") {
          const start = items.at(-1);
          compactions.set(scope, start);
        } else if (!event.agent_depth && event.kind === "compaction_done") {
          awaitingUsage.set(scope, items.at(-1));
        }
        break;
      case "recovery_required":
      case "recovery_resolved":
        items.push({ key: `recovery-${event.event_id}`, kind: "system",
          executionDetail: event.kind === "recovery_resolved",
          recoveryRecord: true,
          role: t("timeline.recovery", {}, "恢复"),
          text: event.kind === "recovery_resolved" ? recoveryResolvedText(event)
            : event.text || t("timeline.recoveryRequired", {}, "会话需要恢复"),
          state: event.kind === "recovery_required" ? "failed" : "done", time: event.time });
        break;
      case "error": {
        terminalRuns.set(`${runKey}:${epoch}`, "failed");
        const answer = settleStreams(scope, runKey, epoch, "failed");
        if (answer) answer.state = "failed";
        const text = modelErrorMessage(event.model_error_kind,
          event.text || t("timeline.agentFailed", {}, "Agent 运行失败"), event.model_failure);
        const role = modelErrorTitle(event.model_error_kind,
          t("timeline.runError", {}, "运行错误"));
        const errorKey = `${runKey}:${epoch}`;
        const previous = finalErrors.get(errorKey);
        if (previous) {
          previous.text = text;
          previous.role = role;
          previous.time = event.time;
          break;
        }
        const failure = { key: `error-${event.event_id}`,
          kind: event.agent_depth > 0 ? "task" : "error",
          role,
          text, state: "failed", time: event.time,
          retryPrompt: event.agent_depth > 0 ? undefined : promptsByRun.get(runKey) };
        finalErrors.set(errorKey, failure);
        items.push(failure);
        break;
      }
      case "agent_done": {
        // Some hosts report both a final error and cleanup completion. Keep
        // the failure and partial reply instead of adding a cancellation card.
        if (terminalRuns.get(`${runKey}:${epoch}`) === "failed") break;
        const terminalState = event.success ? "done" : "cancelled";
        terminalRuns.set(`${runKey}:${epoch}`, terminalState);
        let answer = settleStreams(scope, runKey, epoch, terminalState);
        if (!answer && (event.text || !event.success)) {
          answer = {
            key: `done-${event.event_id}`, kind: "assistant",
            role: event.model || "Agent", text: event.text || "",
            state: terminalState, time: event.time,
            runKey, runEpoch: epoch, retryPrompt: promptsByRun.get(runKey),
            textTruncated: Boolean(event.text_truncated),
            copySpans: event.text_truncated ? [completeTextSpan(event)] : [],
          };
          items.push(answer);
        }
        if (answer) {
          answer.state = terminalState;
          const toolSeconds = toolStageDurations.get(`${runKey}:${epoch}`);
          if (Number.isFinite(toolSeconds) && toolSeconds > 0)
            answer.toolStageSeconds = toolSeconds;
          const usage = runUsages.get(`${runKey}:${epoch}`);
          if (usage?.valid && usage.calls === 1 && answer.inputTokens == null) {
            answer.inputTokens = usage.input;
            answer.outputTokens = usage.output;
            if (usage.durationValid && usage.modelSeconds > 0) {
              answer.modelDurationSeconds = usage.modelSeconds;
              if (usage.output > 0)
                answer.tokensPerSecond = usage.output / usage.modelSeconds;
            }
          }
          if (usage?.valid && usage.calls > 1) {
            answer.runUsage = { calls: usage.calls, input: usage.input,
              output: usage.output };
            if (usage.durationValid && usage.modelSeconds > 0) {
              answer.modelDurationSeconds = usage.modelSeconds;
              if (usage.output > 0)
                answer.tokensPerSecond = usage.output / usage.modelSeconds;
            } else {
              delete answer.modelDurationSeconds;
              delete answer.tokensPerSecond;
            }
          }
        }
        break;
      }
      case "history_truncated": {
        // A boundary can remove the evidence required to match a pending call.
        resumableTools.clear();
        // Editing/retrying records the removed event range for replay. Keep
        // those markers in exports, but avoid adding a chat card per retry.
        // Clears, imported notes and unrecognized boundaries remain visible.
        const first = Number(event.source_event_id);
        const end = Number(event.event_id);
        if (Number.isSafeInteger(first) && first > 0 &&
            Number.isSafeInteger(end) && first <= end) {
          const discarded = prompt => prompt &&
            prompt.sourceEventId >= first && prompt.sourceEventId < end;
          if (discarded(latestMainPrompt)) latestMainPrompt = null;
          for (const [key, prompt] of promptsByRun)
            if (discarded(prompt)) promptsByRun.delete(key);
          for (const [key, prompt] of promptsBySource)
            if (discarded(prompt)) promptsBySource.delete(key);
        }
        if (!showHistoryTruncations &&
            (!event.text || event.text === "会话历史已截断") &&
            Number.isSafeInteger(first) && first > 0 &&
            Number.isSafeInteger(end) && first <= end) break;
        items.push({ key: `history-${event.event_id}`, kind: "system",
          role: t("timeline.history", {}, "历史"),
          text: historyBoundaryText(event),
          state: "done", time: event.time });
        break;
      }
      case "model_start":
        if (event.text === "stream_restart") {
          // A failed generation has not committed a response or dispatched
          // tools. Replace only its transient draft, keeping earlier work.
          const key = scopedModelKey(event, runKey, epoch, scope) + streamSection;
          for (const prefix of ["reasoning-", "assistant-"]) {
            const draft = streams.get(prefix + key);
            if (draft) {
              const index = items.indexOf(draft);
              if (index !== -1) { items.splice(index, 1); removedRows++; }
              streams.delete(prefix + key);
            }
          }
        } else modelStarts.set(scopedModelKey(event, runKey, epoch, scope), event.time);
        break;
      default:
        items.push({ key: `event-${event.event_id}`, kind: "system",
          role: t("timeline.event", {}, "事件"),
          text: event.text || event.kind || t("timeline.unknownEvent", {}, "未知事件"),
          state: event.terminal ? "done" : "running", time: event.time });
    }
    for (let index = itemCount; index < items.length; index += 1) {
      items[index].sourceEventId ??= Number(event.event_id);
      items[index].runKey ??= runKey;
      items[index].runEpoch ??= event.kind === "agent_start" ? Number(event.event_id) || 0 : epoch;
      items[index].agentDepth ??= event.agent_depth || 0;
      if (compactions.has(scope) && ["assistant", "reasoning"].includes(items[index].kind))
        items[index].executionDetail = true;
      if (event.source?.member) items[index].executionSource ??= { ...event.source };
    }
    if (latestMainPrompt) promptsBySource.set(sourceKey, latestMainPrompt);
    else promptsBySource.delete(sourceKey);
  }
  // A model request has no text row until its first delta. Show that wait
  // in the existing fold, without manufacturing a reply or a tool call.
  const lastMain = events.findLast(event => !event.agent_depth);
  if (lastMain) {
    const run = eventRunKey(lastMain);
    const epoch = runEpochs.get(run) ?? 0;
    const compacting = compactions.get(`${run}:${epoch}`);
    if (compacting) compacting.compacting = true;
    else if (lastMain.kind === "model_start") {
      const prior = items.findLast(item => !item.agentDepth);
      if (prior?.runKey === run && prior.runEpoch === epoch &&
          (prior.executionDetail || ["tool", "reasoning"].includes(prior.kind)))
        prior.waitingForModel = true;
    }
  }
  const memberHistory = events.some(event => event.source?.member && !(event.agent_depth > 0));
  for (const item of items) {
    item.historyReadOnly = memberHistory;
    item.turnState = terminalRuns.get(`${item.runKey}:${item.runEpoch}`) ?? "running";
    const start = recoveryStarts.get(promptsByEpoch.get(`${item.runKey}:${item.runEpoch}`));
    if (!(item.agentDepth > 0) && start &&
        Number.isSafeInteger(item.sourceEventId) && item.sourceEventId > 0 &&
        (item.recoveryRecord || (item.kind === "error" && item.sourceEventId < start)))
      item.executionDetail = true;
  }
  let nextUserSequence = null;
  for (let index = items.length - 1; index >= 0; index -= 1) {
    const item = items[index];
    if (item.kind === "user" && Number.isSafeInteger(item.userMessageSequence) &&
        item.userMessageSequence > 0) nextUserSequence = item.userMessageSequence;
    if (["assistant", "error"].includes(item.kind) && item.retryPrompt &&
        Number.isSafeInteger(item.retryPrompt.sequence) &&
        item.retryPrompt.sequence > 0 &&
        (nextUserSequence === null || nextUserSequence > item.retryPrompt.sequence))
      item.forkThroughSequence = nextUserSequence === null ? null : nextUserSequence - 1;
  }
  return items.filter(item => !item.retryResolved);
}

export async function resolveTimelineCopyText(item, owner,
  readEventText = readCompleteSessionEventText, { createRecovery = createRequestRecovery } = {}) {
  const visible = item.text ?? "";
  if (!item.textTruncated) return { text: visible, complete: true };
  const spans = item.copySpans;
  if (!owner?.projectId || !owner?.sessionId || !Array.isArray(spans) ||
      spans.length === 0 || spans.length > 16) return { text: visible, complete: false };
  let result = "";
  let offset = 0;
  const recovery = createRecovery();
  try {
    for (const span of spans) {
      if (!Number.isSafeInteger(span.eventId) || span.eventId < 1 ||
          !Number.isSafeInteger(span.start) || !Number.isSafeInteger(span.end) ||
          span.start < offset || span.end < span.start || span.end > visible.length)
        return { text: visible, complete: false };
      const full = await readEventText(owner.projectId, owner.sessionId,
        span.eventId, span.kind, { endEventId: span.endEventId, epoch: span.epoch, recovery });
      if (typeof full !== "string" || !full.startsWith(
        visible.slice(span.start, span.end)))
        return { text: visible, complete: false };
      result += visible.slice(offset, span.start) + full;
      offset = span.end;
      if (result.length > 1048576) return { text: visible, complete: false };
    }
  } catch (error) {
    if (error?.name === "AbortError") throw error;
    return { text: visible, complete: false };
  } finally { recovery.dispose(); }
  const complete = result + visible.slice(offset);
  return complete.length <= 1048576
    ? { text: complete, complete: true }
    : { text: visible, complete: false };
}

export async function resolveTimelineActionText(item, owner,
  readEventText = readCompleteSessionEventText, options) {
  const resolved = await resolveTimelineCopyText(item, owner, readEventText, options);
  if (!resolved.complete) throw new Error(t("messageAction.fullTextUnavailable", {},
    "无法取回完整消息；当前会话历史没有改动，请刷新后重试。"));
  return resolved.text;
}

function timeNode(value) {
  const time = element("time", { className: "timeline-time", text: formatClock(value) });
  if (value) {
    const date = new Date(Number(value) / 1000);
    time.dateTime = date.toISOString();
    writeUiAttribute(time, "title", date.toLocaleString(currentLocale()));
  }
  return time;
}

function shortLine(value) {
  const line = String(value ?? "").replace(/\s+/g, " ").trim();
  return line.length > 110 ? `${line.slice(0, 110)}…` : line;
}

function foldSection(label, value, copy = false, actionRef = "", scrollKey = "") {
  const heading = element("div", { className: "timeline-fold-section-heading" }, [
    element("span", { text: label }),
  ]);
  if (copy) {
    const button = element("button", { text: uiMessage("timeline.copy", {}, "复制"), attrs: {
      type: "button", "aria-label": uiMessage("timeline.copySection", { label }, `复制${label}`),
      "data-timeline-action": actionRef,
    } });
    button.addEventListener("click", async () => {
      try { await copyText(value); toast(t("timeline.copied", {}, "已复制")); }
      catch { toast(t("timeline.copyFailed", {}, "无法复制"), "error"); }
    });
    heading.append(button);
  }
  return element("div", { className: "timeline-fold-section" }, [
    heading, element("pre", { text: value, ...(scrollKey ? { attrs: { "data-stream-scroll": scrollKey } } : {}) }),
  ]);
}

function foldableNode(item, openState, previewOpen, previewScroll, projectId, sessionId, toolTextCache, restoreStream) {
  let reasoningText = null;
  let summaryPreview, statusText;
  function updateSummary() {
    const running = item.state === "running";
    const status = running ? t("timeline.running", {}, "运行中")
      : item.state === "failed" ? t("timeline.failed", {}, "失败")
        : item.state === "cancelled" ? t("timeline.stopped", {}, "已停止")
          : t("timeline.done", {}, "完成");
    const lastLine = item.text?.trimEnd().split("\n").at(-1) || "";
    const preview = item.kind === "reasoning"
      ? (running ? shortLine(lastLine) : "")
      : toolCallSummary(item.role, item.inputText || item.outputText || item.text,
        Boolean(item.inputText && item.inputTruncated));
    const duration = Number.isFinite(item.durationSeconds) && item.durationSeconds > 0
      ? t("timeline.seconds", { seconds: new Intl.NumberFormat(currentLocale(),
        { minimumFractionDigits: 1, maximumFractionDigits: 1 }).format(item.durationSeconds) },
      `${item.durationSeconds.toFixed(1)} 秒`) : "";
    const elapsed = duration && item.kind === "tool"
      ? t("timeline.toolElapsed", { duration }, `总历时 ${duration}`) : "";
    const foldStatus = elapsed && (item.state === "failed" || item.state === "cancelled")
      ? `${status} · ${elapsed}` : elapsed || duration || status;
    writeUiText(summaryPreview, preview);
    writeUiText(statusText, foldStatus);
  }
  const details = element("details", { className: "timeline-fold",
    attrs: { "data-timeline-key": item.key } });
  if (item.sourceEventId) details.dataset.sourceEventId = String(item.sourceEventId);
  details.open = openState ?? item.state === "running";
  summaryPreview = element("span", { className: "timeline-fold-preview" });
  statusText = element("span", { className: "timeline-fold-status" });
  updateSummary();
  details.append(element("summary", { className: "timeline-fold-summary" }, [
    element("span", { className: "timeline-fold-marker", attrs: { "aria-hidden": "true" } }),
    element("span", { className: "timeline-role", text: item.role }),
    item.executionSource?.member ? element("span", { className: "timeline-role", text: item.executionSource.member,
      attrs: { title: `${item.executionSource.agent} · ${item.executionSource.namespace}` } }) : null,
    summaryPreview,
    statusText,
    timeNode(item.time),
  ]));
  function updateBody() {
    const focusedAction = details.contains(document.activeElement)
      ? document.activeElement?.dataset.timelineAction : "";
    if (!details.open) {
      if (focusedAction) details.querySelector("summary")?.focus({ preventScroll: true });
      return;
    }
    if (details.querySelector(".timeline-fold-body")) return;
    const body = element("div", { className: "timeline-fold-body" });
    if (item.kind === "reasoning") {
      const section = foldSection(t("timeline.reasoningProcess", {}, "思考过程"),
        item.text || t("timeline.thinking", {}, "正在思考…"), false, "", `${item.key}/reasoning`);
      reasoningText = section.querySelector("pre");
      body.append(section);
    } else {
      const owner = { projectId, sessionId };
      if (item.inputText) body.append(toolSectionNode(t("timeline.call", {}, "调用"), item, "input", owner,
        `${item.key}/tool-input`, toolTextCache, value => {
          writeUiText(summaryPreview, toolCallSummary(item.role, value));
        }));
      if (item.outputText) body.append(toolSectionNode(
        item.state === "failed" ? t("timeline.errorOutput", {}, "错误输出")
          : t("timeline.result", {}, "结果"), item, "output", owner,
        `${item.key}/tool-output`, toolTextCache));
      if (!item.inputText && !item.outputText)
        body.append(foldSection(t("timeline.executingLabel", {}, "执行中"),
          item.text || t("timeline.executing", {}, "正在执行…")));
      if (item.artifactId) {
        const preview = artifactPreviewNode(projectId, sessionId,
          item.artifactEventId, `${item.key}/preview`, previewOpen, previewScroll);
        if (preview) body.append(preview);
      }
    }
    details.append(body);
    restoreStream?.(body);
    if (focusedAction) {
      const replacement = [...body.querySelectorAll("[data-timeline-action]")]
        .find((node) => node.dataset.timelineAction === focusedAction);
      (replacement ?? details.querySelector("summary"))?.focus({ preventScroll: true });
    }
  }
  details.addEventListener("toggle", updateBody);
  updateBody();
  const row = element("li", { className: "timeline-item",
    attrs: { "data-kind": item.kind, "data-state": item.state } }, [details]);
  if (item.kind === "reasoning") liveRowUpdates.set(row, next => {
    item = next;
    row.dataset.state = item.state;
    updateSummary();
    if (reasoningText) writeUiText(reasoningText, item.text || t("timeline.thinking", {}, "正在思考…"));
    updateBody();
  });
  return row;
}

function commandButton(label, description, iconName, actionRef, handlers, sessionKey, action) {
  const button = messageActionButton(iconName, label, description, actionRef,
    () => handlers.runAction(sessionKey, () => action(button)));
  button.setAttribute("data-timeline-command", "");
  button.setAttribute("aria-disabled", String(handlers.isBusy(sessionKey)));
  return button;
}

function timelineActionsNode(item, handlers, projectId, sessionId, writable) {
  const owner = { projectId, sessionId }, sessionKey = `${projectId ?? ""}/${sessionId ?? ""}`;
  const wholeTurn = item.kind === "turn-actions";
  const actions = element("div", { className: "timeline-actions", attrs: wholeTurn ? {
    role: "group", "aria-label": t("timeline.turnActions", {}, "本轮对话操作") } : {} });
  const copyTarget = wholeTurn ? item.primaryReply : item;
  if (copyTarget?.text) {
    actions.append(messageCopyButton(() => resolveTimelineCopyText(copyTarget, owner),
      { mainReply: wholeTurn, actionRef: `${item.key}/copy` }));
  }
  if (writable && !item.historyReadOnly) {
    const draft = wholeTurn && handlers.onUseDraft && item.interruptedDraft;
    if (draft) {
      actions.append(element("span", { className: "timeline-draft-note",
        text: uiMessage("timeline.draftNotice", {}, "这段回复已中断，下一轮不会自动包含草稿。") }));
      const label = t("timeline.attachDraft", {}, "附到下一条消息");
      const attach = commandButton(label, label, "plus", `${item.key}/draft`,
        handlers, sessionKey, () => handlers.onUseDraft(owner, () => resolveTimelineActionText(draft, owner)));
      attach.classList.add("timeline-draft-button");
      attach.append(label);
      actions.append(attach);
    }
    if (item.kind === "user" && Number.isSafeInteger(item.userMessageSequence) && item.userMessageSequence > 0)
      actions.append(commandButton(t("timeline.edit", {}, "编辑"),
        t("timeline.editResend", {}, "编辑此消息并重新发送"), "compose", `${item.key}/edit`,
        handlers, sessionKey, opener => handlers.onEdit(item.userMessageSequence, item.text,
          item.attachments ?? [], owner, opener, () => resolveTimelineActionText(item, owner), item.sourceEventId)));
    if (wholeTurn && "forkThroughSequence" in item)
      actions.append(commandButton(t("timeline.fork", {}, "分叉"),
        t("timeline.forkTurn", {}, "从本轮对话结束处分叉会话"), "branch", `${item.key}/fork`,
        handlers, sessionKey, () => handlers.onFork(item.forkThroughSequence, owner)));
    if (wholeTurn && handlers.onTruncate && item.canTruncate)
      actions.append(commandButton(t("action.truncate"), t("side.truncate"), "trash", `${item.key}/truncate`,
        handlers, sessionKey, () => handlers.onTruncate(item.forkThroughSequence, owner)));
    const retryPrompt = item.retryPrompt;
    if (wholeTurn && Number.isSafeInteger(retryPrompt?.sequence) && retryPrompt.sequence > 0 &&
        (retryPrompt.text || retryPrompt.attachments?.length)) {
      const retry = commandButton(t("timeline.retry", {}, "重试"),
        t("timeline.retryTurn", {}, "重试此回合"), "retry", `${item.key}/retry`,
        handlers, sessionKey, () => handlers.onRetry(retryPrompt.sequence, retryPrompt.text,
          retryPrompt.attachments ?? [], owner, () => resolveTimelineActionText(retryPrompt, owner), retryPrompt.sourceEventId));
      actions.append(messageRetryMenu(retry, `${item.key}/more`));
    }
  }
  if (wholeTurn) {
    const stats = [];
    if (item.runUsage) stats.push(t("timeline.runUsage", item.runUsage,
      `本轮 ${item.runUsage.calls} 次模型调用 · ${item.runUsage.input} 输入 / ${item.runUsage.output} 输出 tokens`));
    else if (item.inputTokens || item.outputTokens) stats.push(t("timeline.usage", {
      input: item.inputTokens || 0, output: item.outputTokens || 0 },
      `${item.inputTokens || 0} 输入 / ${item.outputTokens || 0} 输出 tokens`));
    if (Number.isFinite(item.modelDurationSeconds) && item.modelDurationSeconds > 0)
      stats.push(`LLM ${durationLabel(item.modelDurationSeconds)}`);
    if (Number.isFinite(item.toolStageSeconds) && item.toolStageSeconds > 0)
      stats.push(t("timeline.toolStageTime", { duration: durationLabel(item.toolStageSeconds) },
        `工具和等待合计 ${durationLabel(item.toolStageSeconds)}`));
    if (Number.isFinite(item.tokensPerSecond)) stats.push(`${item.tokensPerSecond.toFixed(1)} tok/s`);
    if (stats.length) actions.append(element("span", { className: "timeline-stats", text: stats.join(" · ") }));
  }
  return actions;
}

function timelineNode(item, handlers, projectId, sessionId, writable,
  openState, previewOpen, previewScroll, toolTextCache, folds = null) {
  if (item.kind === "agent-group") {
    const row = agentGroupNode(item, handlers.onAgent);
    liveRowUpdates.set(row.node, row.update);
    return row.node;
  }
  if (item.kind === "turn-actions") return element("li", {
    className: "timeline-item timeline-turn-actions", attrs: { "data-kind": item.kind, "data-state": item.state },
  }, [timelineActionsNode(item, handlers, projectId, sessionId, writable)]);
  if (item.kind === "changes") return handlers.changes.node(item, { projectId, sessionId });
  if (item.kind === "history-notice") return element("p", {
    className: "timeline-item timeline-history-notice", text: item.text,
    attrs: { role: "note", "data-kind": "history-notice" },
  });
  if (item.kind === "retry") return modelRetryNode(item);
  if (item.kind === "process") {
    const details = element("details", { className: "conversation-process", attrs: {
      "data-timeline-key": item.key, "data-state": item.state } });
    details.open = openState ?? false;
    const label = element("span");
    const countText = element("span", { className: "conversation-process-count" });
    const namesText = element("span", { className: "conversation-process-names" });
    const status = element("span", { className: "conversation-process-status" });
    const summary = element("summary", {}, [actionIcon("chevron-down"),
      label, countText, namesText, status]);
    details.append(summary);
    let children = null, collapse = null, retry = null, retryNode = null, retrySignature = "";
    const rows = new Map();
    function expand() {
      if (!details.open) return;
      if (!children) {
        children = element("ol", { className: "conversation-process-items" });
        details.append(children);
      }
      if (!countText.hidden && !collapse) {
        collapse = element("button", { className: "conversation-process-collapse", attrs: { type: "button" } },
          [actionIcon("chevron-down"), t("timeline.toolGroup.collapse", {}, "收起明细列表")]);
        mountIcons(collapse);
        collapse.addEventListener("click", () => {
          if (!details.open) return;
          // Reuse the summary's manual toggle and keep the same group in view.
          summary.click();
          summary.focus({ preventScroll: true });
          summary.scrollIntoView({ block: "nearest", inline: "nearest", behavior: "instant" });
        });
        details.append(collapse);
      }
      if (collapse) collapse.hidden = countText.hidden;
      const retained = new Set();
      let cursor = children.firstChild;
      for (const child of item.items.filter(child => child !== retry)) {
        retained.add(child.key);
        let row = rows.get(child.key);
        if (!row || !sameRenderValue(row.item, child, true)) {
          const update = row && liveRowUpdates.get(row.node);
          if (update) update(child);
          else {
            row = { node: timelineNode(child, handlers, projectId, sessionId, false,
              folds?.expanded.get(child.key), folds?.previews.get(`${child.key}/preview`) ?? false,
              folds?.scroll.get(`${child.key}/preview`) ?? 0, toolTextCache, folds) };
            mountIcons(row.node);
            rows.set(child.key, row);
          }
          row.item = child;
        }
        if (row.node !== cursor) children.insertBefore(row.node, cursor);
        cursor = row.node.nextSibling;
      }
      while (cursor) {
        const next = cursor.nextSibling;
        cursor.remove();
        cursor = next;
      }
      for (const key of rows.keys()) if (!retained.has(key)) rows.delete(key);
      folds?.restoreScroll(children);
    }
    function update(next) {
      item = next;
      const { count, names, activity, retry: nextRetry } = conversationProcessSummary(item);
      details.dataset.state = item.state;
      writeUiText(label, count ? t("timeline.toolGroup.title", {}, "工具调用") : t("timeline.toolGroup.thinking", {}, "思考与执行"));
      countText.hidden = !count;
      writeUiText(countText, t("timeline.toolGroup.count", { count }, `${count} 次`));
      namesText.hidden = !names.length;
      writeUiText(namesText, names.slice(0, 3).join(" · ") + (names.length > 3
        ? t("timeline.toolGroup.more", { count: names.length - 3 }, ` 等 ${names.length - 3} 种`) : ""));
      namesText.title = names.join(" · ");
      writeUiText(status, activity === "compacting" ? t("timeline.compacting", {}, "正在整理上下文…") :
        activity === "waitingTask" ? t("timeline.toolGroup.waitingTask") :
        activity === "waiting" ? t("timeline.toolGroup.waiting", {}, "等待模型回复…") :
        activity === "reasoning" ? t("timeline.thinking", {}, "正在思考…") :
        activity === "tool" ? t("timeline.executing", {}, "正在执行…") :
        t("timeline.toolGroup.running", {}, "进行中"));
      status.hidden = item.state !== "running" || Boolean(nextRetry);
      retry = nextRetry;
      const signature = JSON.stringify(retry ?? null);
      if (signature !== retrySignature) {
        retryNode?.remove();
        retryNode = retry ? modelRetryInlineNode(retry) : null;
        if (retryNode) summary.append(retryNode);
        retrySignature = signature;
      }
      expand();
    }
    details.addEventListener("toggle", expand);
    update(item);
    const row = element("li", { className: "timeline-item", attrs: { "data-kind": "process" } }, [details]);
    liveRowUpdates.set(row, update);
    return row;
  }
  if (item.kind === "history-more") {
    const button = element("button", { className: "conversation-gap", text:
      uiMessage("timeline.loadBetween", {}, "加载这之间的对话"), attrs: { type: "button" } });
    button.addEventListener("click", async () => {
      button.disabled = true;
      try { await handlers.revealTurn?.(item.turnId, false); }
      catch (error) { toast(errorMessage(error), "error"); button.disabled = false; }
    });
    return element("li", { className: "timeline-item" }, [button]);
  }
  if (item.kind === "reasoning" || item.kind === "tool")
    return foldableNode(item, openState, previewOpen, previewScroll,
      projectId, sessionId, toolTextCache, folds?.restoreScroll);
  const time = timeNode(item.time);
  const source = item.executionSource;
  const header = element("div", { className: "timeline-item-header" }, [
    item.assignment ? element("span", { className: "timeline-role", text: t("branch.assigned") }) :
    item.kind === "user" && item.serviceApplication ? element("span", { className: "service-origin",
      text: t("service.title") + " · " + item.serviceApplication.slice(0, 8), attrs: { title: item.serviceApplication } }) :
    source?.member && item.kind === "assistant" ? element("span", { className: "timeline-role",
      text: source.member, attrs: { title: `${source.agent} · ${source.namespace}` } }) :
    item.kind === "user" || item.kind === "assistant" ? null :
      element("span", { className: "timeline-role", text: item.role }),
    time,
  ]);
  if (item.kind === "assistant" && item.state === "cancelled")
    header.insertBefore(element("span", { className: "timeline-stopped",
      text: uiMessage("timeline.stopped", {}, "已停止") }), time);
  if (item.kind === "assistant" && item.state === "failed")
    header.insertBefore(element("span", { className: "timeline-failed",
      text: uiMessage("timeline.failed", {}, "失败") }), time);
  const body = element("div", { className: "timeline-body" +
    (item.kind === "assistant" ? " markdown-body" : "") });
  function paintText(text) {
    clear(body);
    if (item.kind !== "assistant") {
      const parsed = item.kind === "user" ? parsePromptContext(text) : { text, contexts: [] };
      const partialContext = item.textTruncated && parsed.text.includes(CONTEXT_START);
      body.append(element("span", { text: partialContext ? parsed.text.slice(0, parsed.text.indexOf(CONTEXT_START)) +
        `\n${t("context.partialContext")}` : parsed.text }));
      if (parsed.contexts.length) body.append(promptContextChips(parsed.contexts));
      return;
    }
    body.append(handlers.markdown.render(text, { key: JSON.stringify([projectId, sessionId, item.key]),
      owner: { projectId, sessionId, turn: item.runEpoch, member: source?.member || "" },
      itemKey: item.key, final: item.state !== "running" }));
    for (const [index, button] of [...body.querySelectorAll(".md-code-head button")].entries())
      button.dataset.timelineAction = `${item.key}/code-${index}`;
    for (const [index, link] of [...body.querySelectorAll("a")].entries())
      link.dataset.timelineAction = `${item.key}/link-${index}`;
    for (const [index, image] of [...body.querySelectorAll("button.md-image-preview")].entries()) {
      image.dataset.timelineAction = `${item.key}/markdown-image-${index}`;
      image.dataset.imageRef = `timeline:${projectId}/${sessionId}/${item.key}/markdown/${index}`;
    }
  }
  paintText(item.text);
  const children = [header, body];
  const partialNote = (item.kind === "user" || item.kind === "assistant") &&
      item.textTruncated ? element("p", {
    className: "timeline-truncation-note",
    text: uiMessage("timeline.partialMessage", {},
      "消息内容有截断；复制时会尝试获取全文，无法获取时仅复制可见部分。"),
  }) : null;
  if (partialNote) children.push(partialNote);
  if (item.artifactId) {
    const preview = artifactPreviewNode(projectId, sessionId,
      item.artifactEventId, `${item.key}/preview`, previewOpen, previewScroll);
    if (preview) children.push(preview);
  }
  const sessionKey = `${projectId ?? ""}/${sessionId ?? ""}`;
  const owner = { projectId, sessionId };
  if (item.textTruncated && ["assistant", "user"].includes(item.kind)) {
    const full = element("button", { className: "conversation-gap", text: uiMessage("toolContent.loadFull"), attrs: { type: "button" } });
    full.addEventListener("click", async () => {
      full.disabled = true;
      try {
        const text = await resolveTimelineActionText(item, owner);
        if (!body.isConnected) return;
        paintText(text);
        partialNote?.remove();
        full.remove();
      } catch (error) {
        if (error?.name !== "AbortError") toast(errorMessage(error), "error");
        full.disabled = false;
      }
    });
    children.push(full);
  }
  if (item.kind === "user" && projectId && sessionId &&
      item.attachments?.length) {
    const images = element("div", { className: "timeline-images" });
    for (const [index, id] of item.attachments.entries()) {
      if (typeof id === "string" && /^[0-9a-f]{32}$/.test(id)) {
        const caption = element("bdi", { className: "image-file-name",
          text: uiMessage("timeline.userImage", { index: index + 1 }, `用户图片 ${index + 1}`) });
        const preview = element("button", { className: "timeline-image-preview",
          attrs: { type: "button", "aria-label": uiMessage("timeline.viewImage",
            { index: index + 1 }, `查看用户图片 ${index + 1}`),
            "data-image-preview": "",
            "data-image-ref": `timeline:${projectId}/${sessionId}/${item.key}/${id}/${index}` },
        }, [targetImage(attachmentUrl(projectId, sessionId, id), {
            alt: t("timeline.userImage", { index: index + 1 },
              `用户图片 ${index + 1}`), loading: "lazy",
        }), caption]);
        images.append(preview);
        labelImageName({ preview, caption, owner, id,
          viewLabel: (name) => t("image.viewNamed", { number: index + 1, name },
            `查看图片 ${index + 1}：${name}`) });
      }
    }
    if (images.childElementCount) children.push(images);
  }
  if (item.meta) children.push(element("div", { className: "timeline-meta", text: item.meta }));
  if (!item.assignment && item.kind === "user" && (item.text || item.attachments?.length))
    children.push(timelineActionsNode(item, handlers, projectId, sessionId, writable));
  return element("li", {
    className: "timeline-item",
    attrs: { "data-kind": item.kind, "data-state": item.state },
  }, children);
}

export function createTimelineView({ container, welcome, toBottom, store, sessionStore = null,
  onFork, onTruncate, onEdit, onRetry, onUseDraft, onSearchCount, onLoadOlder, onLoadIndex, onRevealTurn, onReload, onOpenChanges,
  onAgent, onDelegations, showReadError = true, getSubmissions = () => [], canEditMessages = () => true }) {
  const busySessions = new Set();
  const renderedRows = new Map();
  let projection;
  let retryTimer = 0;
  const changes = createTurnChanges({ open: onOpenChanges, change: update => {
    const follow = scroller.scrollHeight - scroller.scrollTop - scroller.clientHeight <= 48;
    update(); if (follow) scroller.scrollTop = scroller.scrollHeight;
  } });
  function syncRetryCountdowns() {
    const timers = refreshDurations(container);
    if (updateModelRetryCountdowns(container) || timers) {
      if (!retryTimer) retryTimer = setInterval(syncRetryCountdowns, 1000);
    } else if (retryTimer) { clearInterval(retryTimer); retryTimer = 0; }
  }
  const handlers = {
    onAgent, onFork, onTruncate, onEdit, onRetry, onUseDraft, changes,
    isBusy: (key) => busySessions.has(key),
    async runAction(key, action) {
      if (busySessions.has(key)) return;
      busySessions.add(key);
      syncBusy();
      try { await action(); }
      catch (error) { if (error?.name !== "AbortError") toast(errorMessage(error), "error"); }
      finally { busySessions.delete(key); syncBusy(); }
    },
  };
  let pendingState = store.get();
  let frame = 0;
  let followTail = true;
  let anchorRemainder = 0;
  let adjustedScrollTop = NaN;
  const positions = new Map();
  let searchQuery = "";
  let revealFirstSearchMatch = false;
  let renderedSession = "";
  const expanded = new Map();
  const previewExpanded = new Map();
  const previewScroll = new Map();
  const toolTextCache = new Map();
  const streamScroll = createStreamScroll();
  let destroyed = false;
  const manualProcesses = new Set();
  const scroller = container.closest(".conversation");
  const fileEvidence = createFileEvidence(toolFileTarget);
  const markdown = createMarkdownRenderer({
    referenceContext: owner => fileEvidence(owner, projection?.items || [], changes.snapshot(owner)),
    onLayout() { if (!destroyed && followTail && !searchQuery) scroller.scrollTop = scroller.scrollHeight; },
    decorate(root, entry) {
      for (const [index, button] of [...root.querySelectorAll(".md-code-head button")].entries())
        button.dataset.timelineAction = `${entry.itemKey}/code-${index}`;
      for (const [index, link] of [...root.querySelectorAll("a")].entries()) link.dataset.timelineAction = `${entry.itemKey}/link-${index}`;
      for (const [index, image] of [...root.querySelectorAll("button.md-image-preview")].entries()) {
        image.dataset.timelineAction = `${entry.itemKey}/markdown-image-${index}`;
        image.dataset.imageRef = `timeline:${entry.owner.projectId}/${entry.owner.sessionId}/${entry.itemKey}/markdown/${index}`;
      }
    },
  });
  handlers.markdown = markdown;
  const historyWindow = onLoadOlder ? createHistoryWindow({
    read: () => ({ ...store.get(), enabled: !searchQuery && !document.hidden && store.get().status !== "error",
      followTail }),
    measure: () => ({ viewport: scroller.clientHeight,
      height: container.getBoundingClientRect().height, top: scroller.scrollTop }),
    load: onLoadOlder,
    afterPaint: () => new Promise(resolve => requestAnimationFrame(resolve)),
  }) : null;
  const historyButton = onLoadOlder ? element("button", { className: "conversation-history-load",
    attrs: { type: "button" } }) : null;
  if (historyButton) {
    container.before(historyButton);
    historyButton.addEventListener("click", () => {
      followTail = false;
      if (store.get().status === "error" && store.get().data?.initializing) void onReload?.();
      else if (searchQuery) void onLoadOlder();
      else void historyWindow.load();
    });
  }
  let jumpVersion = 0;
  async function revealTurn(id, scroll = true) {
    const version = ++jumpVersion;
    const owner = renderedSession;
    followTail = false;
    if (searchQuery) { searchQuery = ""; onSearchCount?.(0, false); }
    await onRevealTurn?.(id);
    await new Promise(resolve => requestAnimationFrame(resolve));
    if (version !== jumpVersion || owner !== renderedSession) return;
    if (scroll) container.querySelector(`[data-turn-id="${id}"]`)?.scrollIntoView({ block: "start" });
  }
  handlers.revealTurn = revealTurn;
  const historyNavigation = onRevealTurn ? createConversationNavigation({
    scroller, container, onReveal: revealTurn, onLoadIndex,
  }) : null;

  function reconcileRows(entries, projectId, sessionId) {
    const retained = new Set();
    const markdownKeys = new Set();
    const retainMarkdown = item => {
      if (item.kind === "assistant") markdownKeys.add(JSON.stringify([projectId, sessionId, item.key]));
      for (const child of item.items || []) retainMarkdown(child);
    };
    let cursor = container.firstChild;
    for (const { item, writable } of entries) {
      if (item.kind === "submission-slot") {
        if (item.node !== cursor) container.insertBefore(item.node, cursor);
        cursor = item.node.nextSibling;
        continue;
      }
      retainMarkdown(item);
      retained.add(item.key);
      // Run completion affects process defaults, not already settled body rows.
      let row = renderedRows.get(item.key);
      const changed = !row || row.writable !== writable || !sameRenderValue(row.item, item, true);
      const update = row && row.writable === writable && liveRowUpdates.get(row.node);
      if (changed && update) {
        update(item);
        row.item = item;
      } else if (!row || (changed && !row.node.dataset.inlineEditing)) {
        const node = timelineNode(item, handlers, projectId,
          sessionId, writable, expanded.get(item.key),
          previewExpanded.get(`${item.key}/preview`) ?? false,
          previewScroll.get(`${item.key}/preview`) ?? 0, toolTextCache,
          { expanded, previews: previewExpanded, scroll: previewScroll,
            restoreScroll(root) { if (!destroyed) streamScroll.restore(root); } });
        node.dataset.timelineRow = item.key;
        const source = item.sourceEventId ?? item.items?.[0]?.sourceEventId;
        if (source) node.dataset.sourceEventId = source;
        if (item.kind === "user") node.dataset.turnId = item.sourceEventId;
        mountIcons(node);
        row = { node, item, writable };
        renderedRows.set(item.key, row);
      }
      if (row.node !== cursor) container.insertBefore(row.node, cursor);
      cursor = row.node.nextSibling;
    }
    markdown.retain(markdownKeys);
    while (cursor) {
      const next = cursor.nextSibling;
      cursor.remove();
      cursor = next;
    }
    for (const key of renderedRows.keys())
      if (!retained.has(key)) renderedRows.delete(key);
    syncRetryCountdowns();
    changes.retain(entries.map(entry => entry.item), { projectId, sessionId });
  }

  function syncBusy() {
    const busy = busySessions.has(renderedSession);
    for (const button of container.querySelectorAll("button[data-timeline-command]"))
      button.setAttribute("aria-disabled", String(busy));
  }

  function updateBottomButton() {
    toBottom.hidden = !pendingState.data?.sessionId || scroller.scrollHeight - scroller.scrollTop -
      scroller.clientHeight <= 120;
  }

  function render() {
    frame = 0;
    const state = pendingState;
    const data = state.data;
    if (scroller.scrollTop !== adjustedScrollTop) anchorRemainder = 0;
    const sessionKey = `${data?.projectId ?? ""}/${data?.sessionId ?? ""}` + (data?.thread?.key || "");
    let anchor = null;
    let anchorTop = 0;
    let anchorSource = "";
    if (sessionKey === renderedSession && !followTail && !searchQuery) {
      const top = scroller.getBoundingClientRect().top;
      anchor = [...container.children].find(node => node.getBoundingClientRect().bottom > top + 8);
      anchorTop = anchor?.getBoundingClientRect().top ?? 0;
      anchorSource = anchor?.dataset.sourceEventId ?? "";
    }
    let focusedKey = "";
    let focusedAction = "";
    let focusedImage = "";
    if (sessionKey === renderedSession) {
      streamScroll.capture(container);
      const active = document.activeElement;
      if (container.contains(active)) {
        focusedAction = active?.dataset.timelineAction || "";
        focusedImage = active?.dataset.imageRef || "";
        const focusedFold = active?.closest?.("details[data-timeline-key]");
        if (focusedFold) focusedKey = focusedFold.getAttribute("data-timeline-key") || "";
      }
      for (const details of container.querySelectorAll("details[data-timeline-key]"))
        expanded.set(details.getAttribute("data-timeline-key"), details.open);
      for (const details of container.querySelectorAll("details.timeline-artifact-preview")) {
        const action = details.querySelector("summary")?.dataset.timelineAction;
        if (action) {
          previewExpanded.set(action, details.open);
          const content = details.querySelector(".timeline-artifact-content");
          if (content?.clientHeight) previewScroll.set(action, content.scrollTop);
        }
      }
    } else {
      streamScroll.capture(container);
      if (renderedSession && renderedSession !== "/") {
        positions.delete(renderedSession);
        positions.set(renderedSession, { top: scroller.scrollTop, followTail,
          expanded: new Map(expanded), manualProcesses: new Set(manualProcesses),
          previews: new Map(previewExpanded), scroll: new Map(previewScroll), streams: streamScroll.snapshot() });
        while (positions.size > 8) positions.delete(positions.keys().next().value);
      }
      expanded.clear();
      previewExpanded.clear();
      previewScroll.clear();
      toolTextCache.clear();
      streamScroll.reset();
      manualProcesses.clear();
      jumpVersion += 1;
      renderedRows.clear();
      clear(container);
      renderedSession = sessionKey;
      anchorRemainder = 0;
      // A history position belongs to the previous session. New tasks start
      // at the welcome heading; existing sessions open on their latest turn.
      const position = data?.cached ? positions.get(sessionKey) : null;
      followTail = position?.followTail ?? true;
      if (position) {
        streamScroll.reset(position.streams);
        for (const [key, value] of position.expanded) expanded.set(key, value);
        for (const key of position.manualProcesses) manualProcesses.add(key);
        for (const [key, value] of position.previews) previewExpanded.set(key, value);
        for (const [key, value] of position.scroll) previewScroll.set(key, value);
      }
    }
    const events = data?.events, historyLost = data?.historyLost, historyNotices = data?.historyNotices;
    // Layout refreshes can reuse a snapshot. A newly published snapshot can
    // also update an earlier stream in place without changing the tail.
    if (!projection || projection.data !== data || projection.events !== events || projection.eventCount !== events?.length ||
        projection.lastEvent !== events?.at(-1) || projection.historyLost !== historyLost ||
        projection.historyNotices !== historyNotices) {
      const noticeText = code => t(code === "scan_limit" ? "timeline.historyScanLimited" :
        code === "text_limit" ? "timeline.historyTextLimited" : "timeline.historySectionUnreadable");
      const branch = data?.thread;
      const tree = branch || indexDelegations(events ?? []);
      if (!branch) onDelegations?.(tree, data);
      const rows = eventsToTimeline(tree.events, historyLost, { showHistoryTruncations: false, historyNotices });
      if (branch) {
        for (const row of rows) {
          row.agentDepth = 0;
          row.historyReadOnly = true;
          if (row.key === "subagent-" + branch.events[0].event_id) {
            const first = branch.events[0];
            Object.assign(row, { kind: "user", assignment: true, state: "done", meta: "",
              textTruncated: first.text_truncated, copySpans: first.text_truncated ? [completeTextSpan(first)] : [] });
          } else if (row.kind === "task" && row.state === "failed") row.kind = "error";
        }
      }
      const body = insertAgentNodes(rows, tree.children);
      const items = branch ? body : appendTurnChanges(insertConversationNotices(body, historyNotices, noticeText));
      const groups = conversationGroups(items);
      projection = { data, events, eventCount: events?.length, lastEvent: events?.at(-1),
        historyLost, historyNotices, items, groups,
        loadedTurns: new Set(groups.map(group => group.firstEventId)) };
    }
    const { items, groups, loadedTurns } = projection;
    const projected = [];
    let previousTurn = 0;
    for (const [groupIndex, group] of groups.entries()) {
      const skipped = previousTurn && (data?.turns ?? []).findLast(turn => turn.first_event_id > previousTurn &&
        turn.first_event_id < group.firstEventId && !loadedTurns.has(turn.first_event_id));
      if (skipped) projected.push({ key: `gap-${group.firstEventId}`,
        kind: "history-more", turnId: skipped.first_event_id });
      previousTurn = group.firstEventId;
      if (group.user) projected.push(group.user);
      for (const entry of group.entries) {
        projected.push(entry);
      }
      const actions = !data?.thread && conversationTurnActions(group, groups[groupIndex + 1]);
      if (actions) projected.push(actions);
    }
    const foldKeys = new Set([...items.filter((item) =>
      item.kind === "reasoning" || item.kind === "tool").map((item) => item.key),
      ...projected.filter(item => item.kind === "process").map(item => item.key)]);
    for (const key of expanded.keys()) if (!foldKeys.has(key)) expanded.delete(key);
    for (const key of manualProcesses) if (!foldKeys.has(key)) manualProcesses.delete(key);
    streamScroll.retain(new Set(items.filter(item => item.kind === "reasoning").map(item => `${item.key}/reasoning`)));
    const previewKeys = new Set(items.filter((item) => item.artifactId)
      .map((item) => `${item.key}/preview`));
    for (const key of previewExpanded.keys())
      if (!previewKeys.has(key)) previewExpanded.delete(key);
    for (const key of previewScroll.keys())
      if (!previewKeys.has(key)) previewScroll.delete(key);
    const submissions = getSubmissions();
    // Pending inputs participate in the same chronological DOM. Their
    // insertion anchor remains fixed while later runs and history arrive.
    for (const slot of submissions) {
      const index = projected.findIndex(item => Number(item.sourceEventId || item.items?.[0]?.sourceEventId) > slot.afterEventId);
      if (index < 0) projected.push(slot); else projected.splice(index, 0, slot);
    }
    const visible = searchQuery ? items.filter((item) =>
      `${item.role} ${item.inputText ?? ""} ${item.text} ${item.meta ?? ""}`
        .toLocaleLowerCase().includes(searchQuery)) : projected;
    onSearchCount?.(searchQuery ? visible.length : 0, Boolean(data?.historyLost || data?.hasOlder));
    // A replacement can briefly contain only its hidden history boundary.
    // Keep this conversation open instead of flashing new-task examples.
    welcome.hidden = Boolean(data?.sessionId &&
      (items.length > 0 || data?.events?.length > 0 || data?.initializing)) || submissions.length > 0;
    const entries = [];
    if (state.status === "error" && showReadError) {
      entries.push({ item: { key: "load-error", kind: "error",
        role: t("timeline.loadError", {}, "无法读取时间线"),
        text: errorMessage(state.error), state: "failed", time: 0 } });
    }
    {
      const session = sessionStore?.get().data;
      const writable = !data?.thread && (!sessionStore || (session?.status === "active" &&
        session.project_id === data?.projectId && session.id === data?.sessionId));
      const editable = writable && canEditMessages();
      for (const item of visible) {
        const canTruncate = editable && item.kind === "turn-actions" &&
          Number.isSafeInteger(item.forkThroughSequence) && item.forkThroughSequence > 0;
        entries.push({ item: canTruncate ? { ...item, canTruncate } : item,
          writable: item.kind === "user" ? editable &&
            (!item.turnState || ["done", "failed", "cancelled"].includes(item.turnState)) : writable });
      }
    }
    reconcileRows(entries, data?.projectId, data?.sessionId);
    streamScroll.restore(container);
    if (historyButton) {
      const failedInitialLoad = state.status === "error" && data?.initializing;
      historyButton.hidden = !data?.hasOlder && !(showReadError && failedInitialLoad);
      historyButton.disabled = Boolean(data?.loadingHistory);
      writeUiText(historyButton, data?.loadingHistory ? uiMessage("timeline.loadingOlder", {}, "正在加载更早对话…")
        : data?.historyError || failedInitialLoad ? uiMessage("timeline.retryOlder", {}, "加载失败，点击重试")
          : uiMessage("timeline.loadOlder", {}, "加载更早的对话"));
    }
    historyNavigation?.update(data);
    if ((focusedAction || focusedImage) && !container.contains(document.activeElement)) {
      const replacement = focusedAction
        ? [...container.querySelectorAll("[data-timeline-action]")].find((node) =>
          node.dataset.timelineAction === focusedAction)
        : [...container.querySelectorAll("button[data-image-ref]")].find((button) =>
          button.dataset.imageRef === focusedImage);
      (replacement ?? document.querySelector("#prompt"))?.focus({ preventScroll: true });
    } else if (focusedKey && !container.contains(document.activeElement)) {
      const replacement = [...container.querySelectorAll("details[data-timeline-key]")]
        .find((node) => node.getAttribute("data-timeline-key") === focusedKey);
      replacement?.querySelector("summary")?.focus({ preventScroll: true });
    }
    if (!data?.sessionId) scroller.scrollTop = 0;
    else if (revealFirstSearchMatch) {
      revealFirstSearchMatch = false;
      const first = container.querySelector(".timeline-item");
      const searchBar = scroller.querySelector(".conversation-find:not([hidden])");
      if (first && searchBar) {
        const content = first.querySelector(".timeline-body") ?? first;
        const bottom = searchBar.getBoundingClientRect().bottom;
        const target = searchResultTop(first.getBoundingClientRect(),
          content.getBoundingClientRect(), bottom, scroller.getBoundingClientRect().bottom,
          parseFloat(getComputedStyle(content).lineHeight) || 24);
        scroller.scrollTop += target - bottom;
      } else scroller.scrollTop = 0;
    } else if (followTail && !searchQuery) scroller.scrollTop = scroller.scrollHeight;
    else if (anchor) {
      const retained = anchor.isConnected ? anchor : anchorSource
        ? container.querySelector(`[data-source-event-id="${anchorSource}"]`) : null;
      if (retained) {
        const target = scroller.scrollTop + retained.getBoundingClientRect().top - anchorTop + anchorRemainder;
        scroller.scrollTop = target;
        // Some WebViews round scrollTop to physical pixels. Carry the residual
        // across a batch so several prepends cannot accumulate a visible drift.
        anchorRemainder = Math.abs(target - scroller.scrollTop) < 1
          ? target - scroller.scrollTop : 0;
      }
    }
    else if (data?.cached && positions.has(sessionKey)) scroller.scrollTop = positions.get(sessionKey).top;
    adjustedScrollTop = scroller.scrollTop;
    updateBottomButton();
    historyWindow?.consider();
  }

  function queueRender(state) {
    pendingState = state;
    if (!frame) frame = requestAnimationFrame(render);
  }

  // Summary activation covers mouse, touch and keyboard. Mark the user's
  // choice before its default toggle so a concurrent terminal update keeps it.
  function rememberProcessToggle(event) {
    const summary = event.target.closest?.("summary");
    const details = summary?.parentElement;
    if (!details?.classList.contains("conversation-process")) return;
    const key = details.dataset.timelineKey;
    manualProcesses.add(key);
    expanded.set(key, !details.open);
  }
  container.addEventListener("click", rememberProcessToggle);

  function onScroll() {
    followTail = scroller.scrollHeight - scroller.scrollTop - scroller.clientHeight < 100;
    updateBottomButton();
    historyWindow?.consider();
  }
  scroller.addEventListener("scroll", onScroll, { passive: true });
  const viewportObserver = historyWindow && typeof ResizeObserver !== "undefined"
    ? new ResizeObserver(() => historyWindow.resize()) : null;
  viewportObserver?.observe(scroller);
  function rememberContentScroll(event) {
    const content = event.target;
    streamScroll.captureNode(content);
    if (!content.classList?.contains("timeline-artifact-content") ||
        !content.clientHeight) return;
    const action = content.parentElement?.querySelector("summary")?.dataset.timelineAction;
    if (action) previewScroll.set(action, content.scrollTop);
  }
  container.addEventListener("scroll", rememberContentScroll, { capture: true, passive: true });
  function scrollToBottom() {
    followTail = true;
    scroller.scrollTo({ top: scroller.scrollHeight, behavior: "smooth" });
  }
  toBottom.addEventListener("click", scrollToBottom);

  const unsubscribe = store.subscribe(queueRender);
  const unsubscribeSession = sessionStore?.subscribe(() => queueRender(store.get()));
  const unsubscribeLocale = subscribeLocale(() => {
    markdown.relocalize();
    projection = undefined;
    renderedRows.clear();
    queueRender(store.get());
  });
  return Object.freeze({
    refresh() { queueRender(store.get()); },
    follow() { followTail = true; },
    restorePreviewScroll() {
      for (const details of container.querySelectorAll("details.timeline-artifact-preview")) {
        if (!details.open) continue;
        const action = details.querySelector("summary")?.dataset.timelineAction;
        const content = details.querySelector(".timeline-artifact-content");
        if (action && content?.clientHeight && previewScroll.has(action))
          content.scrollTop = previewScroll.get(action);
      }
    },
    search(query) {
      const next = query.trim().toLocaleLowerCase();
      revealFirstSearchMatch = Boolean(next) && next !== searchQuery;
      searchQuery = next;
      queueRender(store.get());
    },
    destroy() {
      toBottom.removeEventListener("click", scrollToBottom);
      changes.destroy();
      destroyed = true;
      markdown.destroy();
      if (retryTimer) clearInterval(retryTimer);
      historyWindow?.destroy(); viewportObserver?.disconnect();
      scroller.removeEventListener("scroll", onScroll);
      container.removeEventListener("click", rememberProcessToggle);
      container.removeEventListener("scroll", rememberContentScroll, true);
      unsubscribe(); unsubscribeSession?.(); unsubscribeLocale();
      historyNavigation?.destroy(); historyButton?.remove();
      if (frame) cancelAnimationFrame(frame);
    },
  });
}

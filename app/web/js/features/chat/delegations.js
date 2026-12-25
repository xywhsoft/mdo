import { t } from "../../i18n.js";

// Agent IDs and run IDs may be reused after restart. Keep execution identities
// local to this snapshot; the first event is the durable navigation anchor.
const source = e => JSON.stringify([e.source?.namespace, e.source?.member]);
const ownerKey = e => JSON.stringify([source(e), e.run_id, e.agent_id, e.agent_depth || 0]);
const rootKey = e => JSON.stringify([source(e), e.parent_run_id || e.run_id]);
const compact = text => String(text || "").trim().replace(/\s+/g, " ").slice(0, 128);
const terminal = e => e.kind === "agent_done" || e.kind === "error";

function newBranch(e) {
  return { key: "delegation-" + e.event_id, anchor: e.event_id, start: e.time, end: 0,
    parentRun: e.parent_run_id || e.run_id, taskId: e.task_id || 0,
    depth: e.agent_depth, state: "running", title: compact(e.kind === "agent_start" && e.text),
    partial: e.kind !== "agent_start", model: "", role: "", summary: "", calls: 0, input: 0, output: 0,
    events: [], children: [] };
}

function progress(branch, e) {
  if (e.model_id || e.model) branch.model = e.model_id || e.model;
  if (e.kind === "model_done") {
    branch.calls++;
    branch.input += Number(e.input_tokens) || 0;
    branch.output += Number(e.output_tokens) || 0;
  }
  // Only public text and tool names may appear in the parent. Never promote
  // reasoning, permission arguments, raw outputs or encrypted provider data.
  if (e.kind === "tool_start") branch.summary = compact(e.tool_name);
  if (e.kind === "model_text_delta" && e.text)
    branch.summary = compact(branch.events.at(-1)?.kind === "model_text_delta" ? branch.summary + e.text : e.text);
  if (terminal(e) && branch.state !== "failed") {
    branch.state = e.kind === "error" ? "failed" : e.success ? "succeeded" : "cancelled";
    branch.end = e.time;
    branch.summary = compact(e.text) || (e.success ? branch.summary : "");
  }
  branch.events.push(e);
}

function readCall(e, owner) {
  let args;
  try { args = JSON.parse(e.text); } catch { /* truncated arguments */ }
  return { owner, event: e, prompt: compact(args?.prompt), role: compact(args?.name),
    title: compact(args?.description || args?.title), background: args?.background === true };
}

function attach(branch, candidates, root) {
  const first = branch.events[0];
  const depth = branch.depth - 1;
  const possible = candidates.filter(call => !call.taken && call.event.event_id < first.event_id &&
    (!call.done || call.background || call.done.event_id > first.event_id) &&
    (call.event.agent_depth || 0) === depth &&
    (!first.parent_agent_turn || first.parent_agent_turn === call.event.agent_turn) &&
    (!call.taskId || String(call.taskId) === String(first.task_id)) &&
    (!call.prompt || !branch.title || branch.partial || call.prompt === branch.title));
  // Prefer a concrete background receipt. Never infer a nested parent from the
  // most recently active agent when multiple siblings are delegating.
  const exact = possible.filter(call => call.taskId);
  const call = exact.length === 1 ? exact[0] : possible.length === 1 ? possible[0] : null;
  const parent = call?.owner || root;
  if (call) {
    call.taken = true;
    branch.role = call.role;
    branch.title = call.title || branch.title || call.prompt;
    branch.anchor = call.event.event_id;
    root.hidden.add(call.event.event_id);
    if (call.done) root.hidden.add(call.done.event_id);
    if (!call.background && first.task_id && first.task_id === parent.events[0]?.task_id)
      branch.taskId = 0; // synchronous nested agents inherit the owner's task ID
  }
  branch.parent = parent.key;
  branch.title ||= t("timeline.subagent") + " #" + (first.delegation_id || first.agent_id || first.event_id);
  parent.children.push(branch);
}

export function indexDelegations(events) {
  const root = { key: "", events, children: [], branches: new Map(), hidden: new Set() };
  if (!events.some(e => e.agent_depth > 0)) return root;
  root.events = [];
  const current = new Map(), calls = new Map(), pending = new Map(), epochs = new Map();
  const ended = new Map();
  for (const e of events) {
    const isCall = (e.kind === "tool_start" || e.kind === "tool_done") && e.tool_name === "agent";
    if (!e.agent_depth && !isCall && e.kind !== "agent_start" && !terminal(e)) {
      root.events.push(e);
      continue;
    }
    const run = rootKey(e);
    if (!e.agent_depth && e.kind === "agent_start") epochs.set(run, e.event_id);
    const epoch = run + "/" + (epochs.get(run) || 0);
    let owner = root;
    if (e.agent_depth > 0) {
      const id = epoch + "/" + ownerKey(e) + "/" + (e.delegation_id || 0);
      owner = current.get(id);
      if (!owner || e.kind === "agent_start") {
        owner = newBranch(e);
        owner.epoch = epoch;
        current.set(id, owner);
        root.branches.set(owner.key, owner);
      }
      progress(owner, e);
    } else {
      root.events.push(e);
      if (terminal(e)) ended.set(epoch, e);
    }
    if (isCall) {
      const key = JSON.stringify([owner.key, epoch, e.tool_call_id]);
      if (e.kind === "tool_start") {
        const call = readCall(e, owner);
        pending.set(key, call);
        if (!calls.has(epoch)) calls.set(epoch, []);
        calls.get(epoch).push(call);
      } else {
        const call = pending.get(key);
        if (call) {
          call.done = e;
          call.taskId = /^task_id:\s*(\d+)\s*$/m.exec(e.text || "")?.[1];
          pending.delete(key);
        }
      }
    }
  }
  for (const branch of root.branches.values()) {
    attach(branch, calls.get(branch.epoch) || [], root);
    // A bounded snapshot may have lost the terminal event. A synchronous
    // delegate cannot still be running once that exact parent has ended.
    const last = ended.get(branch.epoch);
    if (!branch.taskId && last && branch.state === "running") {
      branch.end = last.time;
      branch.state = "lost";
    }
  }
  for (const parent of [root, ...root.branches.values()]) {
    parent.children.sort((a, b) => a.anchor - b.anchor);
    parent.events = parent.events.filter(e => !root.hidden.has(e.event_id));
  }
  return root;
}

// Expose compact immutable rendering data. A delta in a child must not compare
// or re-render that child's entire transcript in the outer conversation.
export function insertAgentNodes(items, children) {
  if (!children.length) return items;
  const result = [];
  let index = 0;
  function add(child) {
    const { key, title, summary, state, role, start, end, anchor } = child;
    let entry = result.at(-1);
    if (entry?.kind !== "agent-group") {
      entry = { kind: "agent-group", key: "group-" + key, sourceEventId: anchor,
        agentDepth: 1, agents: [], text: "" };
      result.push(entry);
    }
    entry.agents.push({ key, title, summary, state, role, start, end });
    entry.text += " " + title + " " + summary;
  }
  for (const item of items) {
    while (index < children.length && children[index].anchor <= item.sourceEventId) add(children[index++]);
    result.push(item);
  }
  while (index < children.length) add(children[index++]);
  return result;
}

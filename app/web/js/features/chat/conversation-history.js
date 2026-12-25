// The navigation index contains small UTF-8 summaries, never model context.
// Event IDs identify turns across reconnects, edits and reused run IDs.
export function mergeConversationTurns(retained = [], additions = []) {
  const turns = new Map(retained.map(turn => [turn.first_event_id, turn]));
  for (const turn of additions) {
    if (Number.isSafeInteger(turn.first_event_id) && turn.first_event_id > 0)
      turns.set(turn.first_event_id, { ...turns.get(turn.first_event_id), ...turn });
  }
  return [...turns.values()].sort((a, b) => a.first_event_id - b.first_event_id);
}

export function summarizeConversationEvents(events) {
  const turns = [];
  let current = null;
  let modelTurn = null;
  for (const event of events) {
    const anchor = event.action_prompt;
    const prompt = event.kind === "agent_start" && !(event.agent_depth > 0) &&
      (event.goal_continuation || event.user_message_sequence > 0 || !(event.schema_version >= 3)) ? event
      : event.kind === "model_text_delta" && event.agent_depth === 0 &&
        anchor?.kind === "agent_start" && !anchor.goal_continuation && anchor.agent_depth === 0 && anchor.user_message_sequence > 0 &&
        Number.isSafeInteger(anchor.event_id) && anchor.event_id > 0 && anchor.event_id < event.event_id ? anchor : null;
    // A complete reply page carries its validated input anchor even when the
    // corresponding input is outside the loaded transcript. Show its mark
    // immediately while older compact summaries load independently.
    if (prompt && current?.first_event_id !== prompt.event_id) {
      current = { first_event_id: prompt.event_id, end_event_id: prompt.event_id,
        question: (prompt.text ?? "").slice(0, 200), answer: "", time: prompt.time,
        goal_continuation: prompt.goal_continuation, state: "running" };
      turns.push(current);
      modelTurn = null;
    }
    if (!current) continue;
    current.end_event_id = event.event_id;
    if (event.agent_depth > 0) continue;
    if (event.kind === "model_text_delta") {
      const call = `${event.run_id}:${event.agent_turn}`;
      if (call !== modelTurn) { current.answer = ""; modelTurn = call; }
      current.answer = (current.answer + (event.text ?? "")).slice(0, 200);
    } else if (event.kind === "agent_done" || event.kind === "error") {
      current.state = event.kind === "error" ? "failed" : event.success ? "done" : "cancelled";
      if (!current.answer) current.answer = (event.text ?? "").slice(0, 200);
    }
  }
  return turns;
}

export function conversationGroups(items) {
  const groups = [];
  let turn = null;
  for (const item of items) {
    if (item.kind === "user") {
      turn = { key: `turn-${item.sourceEventId}`, firstEventId: item.sourceEventId,
        user: item, entries: [], state: item.turnState ?? "running" };
      groups.push(turn);
    } else {
      // A bounded history page may begin in the middle of a user turn. Its
      // replies and execution records use the same projection as a full turn.
      if (!turn) {
        turn = { key: `fragment-${item.key}`, firstEventId: 0,
          user: null, entries: [], state: item.kind === "history-notice" ? "done" : item.turnState ?? "running" };
        groups.push(turn);
      }
      if (item.kind !== "history-notice" && !(item.agentDepth > 0)) turn.state = item.turnState ?? "running";
      // Normal main-Agent text is public conversation, even when tools or
      // another reply follow it. Only explicit execution records are folded.
      if (item.kind === "agent-group") {
        turn.entries.push(item);
        continue;
      }
      if (item.executionDetail || item.agentDepth > 0 ||
          ["reasoning", "tool", "task", "retry"].includes(item.kind)) {
        let process = turn.entries.at(-1);
        if (process?.kind !== "process") {
          process = { key: `process-${item.sourceEventId ?? item.key}`,
            kind: "process", items: [], state: "running" };
          turn.entries.push(process);
        }
        process.items.push(item);
      } else turn.entries.push(item);
    }
  }
  for (const group of groups) {
    for (const entry of group.entries) {
      if (entry.kind === "process") entry.state = group.state === "running" &&
        entry.items.some(item => item.state === "running" || item.waitingForModel) ? "running" : "done";
    }
  }
  return groups;
}

export function conversationProcessSummary(entry) {
  const tools = entry.items.filter(item => item.kind === "tool");
  const current = entry.items.findLast(item => !item.agentDepth && (item.waitingForModel || item.state === "running"));
  return { count: tools.length, failed: tools.filter(item => item.state === "failed").length,
    names: [...new Set(tools.map(item => item.role).filter(Boolean))],
    activity: entry.items.some(item => item.compacting) ? "compacting" :
      current?.waitingForModel ? "waiting" : current?.kind,
    retry: entry.items.findLast(item => item.kind === "retry" && item.state === "running") };
}

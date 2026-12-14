// A search owns only cursors and bounded excerpts. Never insert disjoint
// pages into a live conversation, or retain a page for every session.
const types = { agent_start: "user", model_text_delta: "answer", tool_start: "tool",
  tool_done: "tool", error: "error" };

export function historySources(sessions, selection, scope) {
  const project = selection.projectId, id = selection.sessionId;
  const rows = sessions.filter(s => s.status === "active" && (scope === "all" ||
    (s.project_id === project && (scope === "project" || s.id === id))));
  const selected = rows.find(s => s.project_id === project && s.id === id);
  if (selected) return [selected, ...rows.filter(row => row !== selected)];
  if (scope === "current" && id && project) return [{ id, project_id: project }];
  return rows;
}

export async function scanHistory({ sessions, query, read, signal, onMatch, onProgress, limit = 100 }) {
  const needle = query.trim();
  const progress = { done: 0, total: sessions.length, hits: 0, partial: 0, capped: false };
  if (!needle) return progress;
  const literal = new RegExp(needle.replace(/[.*+?^$()|[\]\\]/g, "\\$&"), "iu");
  let pending = sessions.map(session => ({ session, before: undefined, scan: undefined, epoch: "" }));
  // One page per session per pass. One huge conversation must not starve
  // recent matches in other sessions, especially on a remote connection.
  while (pending.length && !signal.aborted) {
    const next = [];
    for (const cursor of pending) {
      if (signal.aborted) return progress;
      const { session, before, scan, epoch } = cursor;
      let params = "limit=4";
      if (before !== undefined) params += "&before=" + before;
      if (scan !== undefined) params += "&scan_before=" + scan + "&epoch=" + epoch;
      let page;
      try {
        page = await read({ projectId: session.project_id, sessionId: session.id }, params, signal);
      } catch {
        if (signal.aborted) return progress;
      }
      if (signal.aborted) return progress;
      if (!page || page.delta || (epoch && page.epoch !== epoch)) {
        progress.partial++; progress.done++;
      } else {
        let partial = !!page.notices?.length;
        for (let i = page.items.length - 1; i >= 0; i--) {
          const event = page.items[i], type = types[event.kind];
          if (before && event.event_id >= before) { partial = true; continue; }
          if (!type || typeof type !== "string") continue;
          if (event.text_truncated) partial = true;
          const text = event.text || "";
          const hit = literal.exec(text);
          if (!hit) continue;
          const start = hit.index, end = start + hit[0].length;
          const replay = before === undefined && Number.isSafeInteger(page.latest_event_id + 1)
            ? params + "&before=" + (page.latest_event_id + 1) : params;
          onMatch({ session, type, tool: event.tool_name, id: event.event_id,
            locator: { params: replay, epoch: page.epoch, kind: event.kind, offset: start },
            prefix: (start > 480 ? "…" : "") + text.slice(Math.max(0, start - 480), start),
            match: hit[0], suffix: text.slice(end, end + 480) + (text.length > end + 480 ? "…" : "") });
          if (++progress.hits >= limit) return { ...progress, capped: true };
        }
        const earlier = scan !== undefined && page.next_scan_before !== undefined
          ? page.next_scan_before < scan
          : (before === undefined || page.next_before < before) && page.next_before > 0;
        if (page.has_more && earlier) {
          next.push({ session, before: page.next_before, scan: page.next_scan_before, epoch: page.epoch });
        } else {
          progress.done++;
          if (page.has_more) partial = true;
        }
        if (partial) progress.partial++;
      }
      onProgress?.({ ...progress });
    }
    pending = next;
  }
  return progress;
}

// Re-read only the matching window. Never rewind the live cursor or keep
// full conversation pages alive in the result list.
export async function historyContext(hit, read, signal) {
  const { session, id, locator, match } = hit;
  if (signal.aborted) return null;
  const page = await read({ projectId: session.project_id, sessionId: session.id }, locator.params, signal);
  if (signal.aborted || page?.delta || !page?.epoch || page.epoch !== locator.epoch) return null;
  const visible = page.items.filter(item => item.text && typeof types[item.kind] === "string");
  const index = visible.findIndex(item => item.event_id === id && item.kind === locator.kind);
  const item = visible[index], start = locator.offset, end = start + match.length;
  if (!item || item.text.slice(start, end) !== match) return null;
  const neighbours = visible.slice(Math.max(0, index - 2), index + 3);
  return neighbours.map(event => {
    const selected = event === item;
    const left = selected ? Math.max(0, start - 16384) : 0;
    const right = selected ? end + 16384 : 600;
    return {
      id: event.event_id, type: types[event.kind], tool: event.tool_name,
      prefix: event.text.slice(left, selected ? start : right),
      match: selected ? match : "", suffix: selected ? event.text.slice(end, right) : "",
      partial: Boolean(left || event.text.length > right || event.text_truncated),
    };
  });
}

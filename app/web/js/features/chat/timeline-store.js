import { t as uiErrorText, t } from "../../i18n.js";
import { liveConnection } from "../../api/live.js";
import { api, ApiError, resourceId } from "../../api/client.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { createRequestRecovery } from "../../api/request-recovery.js";
import { createResourceStore } from "../../state/store.js";
import { mergeConversationTurns, summarizeConversationEvents } from "./conversation-history.js";

import { targetState, subscribeTarget } from "../../api/target.js";
import { createSessionCache } from "./session-cache.js";
import { decodeConversationPage } from "./conversation-page.js";
import { mergeConversationNotices } from "./conversation-notices.js";
import { runAwaitingRelease } from "./run-finishing.js";

const MAX_PAGES_PER_REFRESH = 4;
const FALLBACK_POLL_MS = 2500;
const LIVE_QUIET_MS = 8000;

export const timelineStore = createResourceStore({
  projectId: "",
  sessionId: "",
  cursor: 0,
  latestEventId: 0,
  historyLost: false,
  events: [],
  turns: [],
});

let generation = 0;
let refreshVersion = 0;
let refreshAbort = null;
let pollTimer = 0;
let pollDelay = FALLBACK_POLL_MS;
let watchedRun = null;
let finishingRun = null;
let historyRequest = null;
let indexRequest = null;
let selectionAbort = null;
let initialRequest = null;
let paused = false;
let snapshotAvailable = true;
const sessionCache = createSessionCache({ maxBytes:
  globalThis.navigator?.userAgent?.includes("Android") ? 12 * 1024 * 1024 : 24 * 1024 * 1024 });
function cacheKey(data) {
  const target = targetState().selected;
  return `${target ? `${target.owner}/${target.id}` : "local"}/${data.projectId}/${data.sessionId}`;
}
function rememberTimeline() {
  const data = timelineStore.get().data;
  if (data?.sessionId) sessionCache.put(cacheKey(data), committedTimeline(data));
}
// Runtime previews are deliberately absent after a process crash. Never save
// their cursors in the session cache or resume a socket past durable history.
function committedCursor(data) {
  return data.events?.reduce((cursor, event) => event.stream_volatile
    ? Math.min(cursor, (event.stream_first_id || event.event_id) - 1) : cursor, data.cursor) ?? data.cursor;
}
function committedTimeline(data) {
  const cursor = committedCursor(data);
  if (cursor === data.cursor) return data;
  const events = data.events.filter(event => !event.stream_volatile);
  return { ...data, events, cursor, latestEventId: cursor, turns: summarizeConversationEvents(events) };
}
export function clearTimelineCache() { sessionCache.clear(); }
subscribeTarget(state => {
  if (state.runtimeChanged || ["remote_revoked", "connector_login_required", "connector_account_changed"].includes(state.error?.code))
    clearTimelineCache();
});

// These are background reads, never mutation retries. Temporary transport or
// service failures keep the last conversation visible and retry with a cap.
export const isTransientTimelineError = isTransientReadError;

function endpoint(data) {
  return `/projects/${data.projectId}/sessions/${data.sessionId}`;
}

// Each history GET owns a bounded wait, including response-body parsing.
// Quiet retries only read; selection/page exit releases an uncooperative
// transport too. Existing generation/cursor checks still fence late data.
async function readTimeline(path, signal = selectionAbort?.signal) {
  const recovery = createRequestRecovery({
    setTimer: (...args) => window.setTimeout(...args),
    clearTimer: id => window.clearTimeout(id),
    ...(path.includes("/turns?") ? { requestMs: 30000 } :
      path.includes("/conversation?") ? { requestMs: 15000 } : {}),
  });
  const cancel = () => recovery.dispose();
  signal?.addEventListener("abort", cancel, { once: true });
  if (paused || signal?.aborted) cancel();
  try { return await recovery.request(async attempt => {
    // Cancellation may win before the operation's microtask starts.
    recovery.assertActive();
    try { return await api.get(path, { signal: attempt }); }
    catch (error) {
      // A reset can abort a response body without the user leaving. Only
      // owner/attempt cancellation should suppress the loading transition.
      if (error?.name !== "AbortError" || signal?.aborted || attempt.aborted) throw error;
      recovery.assertActive();
      throw new ApiError(error.message, { code: "network_error" });
    }
  }); }
  finally { signal?.removeEventListener("abort", cancel); recovery.dispose(); }
}

function updateTurns(data, events, additions = []) {
  const ranges = [];
  for (const event of events) if (event.kind === "history_truncated") {
    const range = historyRemovalRange(event);
    if (range) ranges.push(range);
  }
  const visible = turn => ranges.every(({ first, end }) =>
    turn.first_event_id < first || turn.first_event_id >= end);
  const previousTurns = data.turns ?? [];
  const retained = ranges.length ? previousTurns.filter(visible) : previousTurns;
  const summary = summarizeConversationEvents(events);
  // A text delta usually updates an existing turn in a fully loaded window.
  // Preserve any richer index fields without rebuilding two ID maps.
  if (!ranges.length && !additions.length && retained.length === summary.length && summary.every((turn, i) =>
    turn.first_event_id === retained[i].first_event_id && Number.isSafeInteger(turn.first_event_id) &&
    turn.first_event_id > 0 && (i === 0 || turn.first_event_id > summary[i - 1].end_event_id)))
    return summary.map((turn, i) => retained[i].indexed_through >= turn.end_event_id
      ? retained[i] : { ...retained[i], ...turn });
  const indexed = mergeConversationTurns(retained, additions);
  const positions = new Map(indexed.map((turn, index) => [turn.first_event_id, index]));
  const derived = summary.map(turn => {
    const position = positions.get(turn.first_event_id);
    const previous = indexed[position];
    const following = position === undefined ? null : indexed[position + 1];
    const end = following ? Math.min(turn.end_event_id, following.first_event_id - 1) : turn.end_event_id;
    // A partial transcript, or a jump across unloaded turns, must not replace
    // a complete indexed summary. Later live events can still extend it.
    return previous?.indexed_through >= end ? previous : turn;
  });
  const turns = mergeConversationTurns(indexed, derived);
  return ranges.length ? turns.filter(visible) : turns;
}

export function historyRemovalRange(event) {
  if (event.kind !== "history_truncated") return null;
  const first = Number(event.source_event_id);
  const end = Number(event.event_id);
  return Number.isSafeInteger(first) && first > 0 &&
    Number.isSafeInteger(end) && first <= end ? { first, end } : null;
}

// Ordered pushes cannot change a committed prefix. Keep the general merge
// for overlaps, out-of-order pages, truncation and competing live previews.
export function mergeTimelineEvents(retained, additions) {
  let last = 0, prefix = retained.length;
  for (let i = 0; i < retained.length; ++i) {
    const event = retained[i];
    if (!Number.isSafeInteger(event.event_id) || event.event_id <= last || event.kind === "history_truncated")
      return mergeReplay(retained, additions);
    if (event.stream_volatile && i < prefix) prefix = i;
    last = event.event_id;
  }
  let preview = false;
  for (let i = 0; i < additions.length; ++i) {
    const event = additions[i];
    if (!Number.isSafeInteger(event.event_id) || event.event_id < last || event.kind === "history_truncated")
      return mergeReplay(retained, additions);
    if (event.event_id === last) {
      if (!retained.length || i !== 0) return mergeReplay(retained, additions);
      prefix = Math.min(prefix, retained.length - 1);
    }
    if (event.stream_volatile && i + 1 < additions.length) preview = true;
    last = event.event_id;
  }
  if (prefix === retained.length && !preview)
    return { events: retained.concat(additions), cleared: false };
  const tail = mergeReplay(retained.slice(prefix), additions);
  return { events: retained.slice(0, prefix).concat(tail.events), cleared: false };
}

function mergeReplay(retained, additions) {
  const unique = new Map(), previews = new Map();
  const put = event => {
    unique.set(event.event_id, event);
    if (event.stream_volatile) previews.set(event.event_id, event);
    else if (previews.size) previews.delete(event.event_id);
  };
  for (const event of retained) put(event);
  for (const event of additions) {
    if (previews.size && event.kind === "agent_start" && !event.agent_depth) {
      for (const id of previews.keys()) unique.delete(id);
      previews.clear();
    }
    const first = event.stream_first_id, through = event.stream_through_id;
    if (previews.size && Number.isSafeInteger(first) && first > 0 && Number.isSafeInteger(through) && through < event.event_id) {
      for (const [id, prior] of previews) {
        if (id >= first && id <= through && prior.kind === event.kind &&
            prior.agent_id === event.agent_id && prior.run_id === event.run_id &&
            prior.agent_turn === event.agent_turn && prior.agent_depth === event.agent_depth &&
            prior.source?.member === event.source?.member && prior.source?.namespace === event.source?.namespace &&
            prior.source?.agent === event.source?.agent) {
          unique.delete(id);
          previews.delete(id);
        }
      }
    }
    put(event);
  }
  const events = [...unique.values()].sort((a, b) => a.event_id - b.event_id);
  const ranges = events.map(historyRemovalRange).filter(Boolean);
  // Durable markers identify discarded UI IDs, not reusable model sequences.
  // Apply them to cached events as well as records in the current replay page.
  return { events: ranges.length ? events.filter((event) => ranges.every(({ first, end }) =>
    Number(event.event_id) < first || Number(event.event_id) >= end)) : events,
  cleared: additions.some((event) => historyRemovalRange(event)?.first === 1) };
}

function stopTimer() {
  window.clearTimeout(pollTimer);
  pollTimer = 0;
}

// A push, resubscription or newer refresh supersedes only incremental replay.
// Older-message and turn-index reads keep their separate selection lifetime.
function cancelRefresh() {
  refreshVersion += 1;
  refreshAbort?.abort();
  refreshAbort = null;
}

function resetHistoryReads() {
  selectionAbort?.abort();
  selectionAbort = new AbortController();
  historyRequest = indexRequest = null;
}

function historyCurrent(token, data, signal) {
  const current = timelineStore.get().data;
  return token === generation && !paused && !signal?.aborted &&
    current?.projectId === data.projectId && current?.sessionId === data.sessionId &&
    current?.epoch === data.epoch;
}

function earlierCursor(current, incoming) {
  return current && incoming ? Math.min(current, incoming) : current || incoming || 0;
}

function indexProgress(current, before, hasMore) {
  // Text pages and compact index pages can overlap and arrive in either order.
  // A known prefix never shrinks; proof of its beginning cannot be undone.
  return { indexBefore: earlierCursor(current.indexBefore, before),
    indexHasMore: Boolean(current.indexHasMore && hasMore),
    indexInitialized: Boolean(current.indexInitialized || !hasMore) };
}

function matchesRun(data, run) {
  return Boolean(run && data?.sessionId && data.projectId === run.project_id && data.sessionId === run.session_id);
}

// A working socket and its pings don't prove that this conversation is
// advancing. Check only the selected running turn, after a quiet interval.
export function watchTimelineRun(run) {
  const previous = watchedRun;
  if (previous?.id === run?.id) return;
  watchedRun = run;
  const current = timelineStore.get().data;
  // Once the last run disappears, the normal quiet timer stops. Retain
  // one last reconciliation across visibility changes and silent sockets.
  if (matchesRun(current, previous) && !matchesRun(current, run))
    finishingRun = runAwaitingRelease(previous, current) ? null : previous;
  else if (matchesRun(current, run)) finishingRun = null;
  if (!liveConnection.isConnected() || !current?.sessionId || current.initializing || paused || document.hidden) return;
  if (matchesRun(current, previous)) {
    // A terminal notification (or a successor) can precede the final events.
    subscribeLiveTimeline();
  } else if (matchesRun(current, run) && !refreshAbort) schedulePoll(generation);
}

function schedulePoll(token) {
  stopTimer();
  const current = timelineStore.get().data;
  if (token !== generation || paused || document.hidden || !current?.sessionId) return;
  const quiet = liveConnection.isConnected() && !current.initializing && !current.syncing && !current.syncError;
  const final = matchesRun(current, finishingRun);
  if (quiet && !final && !matchesRun(current, watchedRun)) return;
  pollTimer = window.setTimeout(() => current?.initializing
    ? loadInitialTimeline(token) : refreshTimeline(token),
    quiet ? (final ? 750 : Math.max(LIVE_QUIET_MS, pollDelay)) : pollDelay);
}

async function refreshTimeline(token = generation) {
  const current = timelineStore.get().data;
  if (!current?.sessionId || current.initializing || token !== generation || paused) return;
  stopTimer();
  if (current.epoch) return refreshSnapshot(token);
  cancelRefresh();
  const controller = new AbortController();
  refreshAbort = controller;
  const request = refreshVersion;
  const isCurrent = () => token === generation && request === refreshVersion;
  let cursor = current.cursor;
  let events = current.events;
  let latestEventId = current.latestEventId;
  let historyLost = current.historyLost;
  let changed = false;

  try {
    for (let page = 0; page < MAX_PAGES_PER_REFRESH; page += 1) {
      const response = await readTimeline(
        `/projects/${current.projectId}/sessions/${current.sessionId}/events?after=${cursor}&limit=32`,
        controller.signal,
      );
      if (!isCurrent()) return;
      const replay = response.data;
      const additions = (replay.items ?? []).filter((item) => Number(item.event_id) > cursor);
      if (replay.history_lost) {
        historyLost = true;
      }
      const merged = mergeTimelineEvents(events, additions);
      events = merged.events;
      if (merged.cleared) historyLost = false;
      latestEventId = Number(replay.latest_event_id ?? latestEventId);
      const next = Number(replay.next_cursor ?? cursor);
      changed ||= additions.length > 0 || next !== cursor || replay.history_lost;
      cursor = next;
      if (additions.length < 32 || cursor >= latestEventId) break;
    }
    finishingRun = null;
    if (changed || timelineStore.get().status === "error") {
      const latest = timelineStore.get().data;
      events = mergeTimelineEvents(latest.events, events).events;
      timelineStore.setData({ ...latest, cursor, latestEventId, historyLost, events, syncing: false, syncError: null,
        turns: updateTurns(latest, events) });
      pollDelay = FALLBACK_POLL_MS;
    } else {
      if (current.syncing) timelineStore.setData({ ...timelineStore.get().data, syncing: false, syncError: null });
      pollDelay = Math.min(Math.round(pollDelay * 1.45), 8000);
    }
  } catch (error) {
    if (!isCurrent()) return;
    if (error.name === "AbortError") return;
    if (current.syncing) timelineStore.setData({ ...timelineStore.get().data, syncing: false, syncError: error });
    if (error?.code !== "session_events_unavailable" && error?.code !== "session_not_found") {
      if (!isTransientTimelineError(error)) timelineStore.setError(error);
      pollDelay = Math.min(pollDelay * 2, 15_000);
    }
  } finally {
    if (isCurrent()) { refreshAbort = null; schedulePoll(token); }
  }
}

export async function readConversation(data, query, signal = selectionAbort?.signal) {
  const raw = (await readTimeline(`${endpoint(data)}/conversation?${query}`, signal)).data;
  return decodeConversationPage(raw, data);
}

function snapshotData(current, page) {
  // A bounded scan of a damaged suffix may not find any valid ID. Rechecking
  // that same journal must not erase healthy rows recovered via older pages.
  if (!page.delta && current.epoch === page.epoch && current.latestEventId > 0 &&
      !page.latest_event_id && page.notices.length) return { ...current,
    historyNotices: mergeConversationNotices(current.historyNotices, page.notices),
    syncing: false, syncError: null };
  const merged = page.delta ? mergeTimelineEvents(current.events, page.items) : null;
  const events = merged ? merged.events : page.items;
  const turns = page.delta ? updateTurns(current, events) : summarizeConversationEvents(events);
  return { ...current, epoch: page.epoch, events, turns, initializing: false,
    historyNotices: page.delta && !merged.cleared
      ? mergeConversationNotices(current.historyNotices, page.notices) : page.notices,
    cursor: page.next_cursor, latestEventId: page.latest_event_id, historyLost: page.history_lost,
    syncing: Boolean(page.delta && page.has_more), syncError: null,
    ...(merged?.cleared ? { hasOlder: false, loadingHistory: false, historyError: null, olderScanBefore: undefined,
      indexHasMore: false, indexBefore: 0, firstLoadedTurn: turns[0]?.first_event_id ?? 0 } : {}),
    ...(page.delta ? {} : { firstLoadedTurn: page.next_before, hasOlder: page.has_more,
      olderScanBefore: page.next_scan_before,
      // A reply-group snapshot can omit its user prompt entirely. Its text
      // cursor is not the beginning of the independent navigation index.
      indexInitialized: !page.has_more && (turns.length > 0 || !page.latest_event_id),
      indexHasMore: page.has_more || Boolean(page.latest_event_id && !turns.length),
      indexBefore: turns[0]?.first_event_id || page.next_before,
      loadingHistory: false, historyError: null }) };
}

async function refreshSnapshot(token) {
  cancelRefresh();
  const controller = new AbortController();
  refreshAbort = controller;
  const request = refreshVersion;
  const isCurrent = () => token === generation && request === refreshVersion;
  try {
    for (let i = 0; i < MAX_PAGES_PER_REFRESH; ++i) {
      const current = timelineStore.get().data;
      // Stream previews can be ahead of the journal. A quiet check must not
      // replace them with an older non-delta snapshot or duplicate a draft.
      const after = liveConnection.isConnected() ? committedCursor(current) : current.cursor;
      const page = await readConversation(current, `after=${after}&epoch=${current.epoch}&limit=4`, controller.signal);
      if (!isCurrent()) return;
      if (page.delta && page.next_cursor < after) throw new Error(uiErrorText("error.detail.conversationCursorMovedBackwards", {}, "Conversation cursor moved backwards"));
      const behindPreview = after < current.cursor && page.epoch === current.epoch && page.next_cursor < current.cursor;
      if (behindPreview && !finishingRun) break;
      if (!page.delta || page.items.some(event => historyRemovalRange(event)?.first === 1))
        resetHistoryReads();
      // Older pages and the navigation index can finish during this GET.
      // A delta owns the live cursor, not the history window it started with.
      // A stopped run can leave a preview that will never be committed.
      // On its final read reconcile from the last durable cursor instead.
      const latest = behindPreview ? committedTimeline(timelineStore.get().data) : timelineStore.get().data;
      if (page.delta && page.next_cursor < latest.cursor) break;
      finishingRun = null;
      if (behindPreview || !page.delta || page.items.length || page.notices.length || latest.syncing || latest.syncError ||
          page.has_more || page.next_cursor !== latest.cursor || page.latest_event_id !== latest.latestEventId ||
          page.history_lost !== latest.historyLost)
        timelineStore.setData(snapshotData(latest, page));
      if (!page.delta || !page.has_more) break;
      if (page.next_cursor === current.cursor) throw new Error(uiErrorText("error.detail.conversationCursorDidNotAdvance", {}, "Conversation cursor did not advance"));
    }
    pollDelay = FALLBACK_POLL_MS;
  } catch (error) {
    if (!isCurrent() || error.name === "AbortError") return;
    timelineStore.setData({ ...timelineStore.get().data, syncing: false, syncError: error });
    pollDelay = Math.min(pollDelay * 2, 15_000);
  } finally { if (isCurrent()) { refreshAbort = null; schedulePoll(token); } }
}

export function selectTimeline(projectId, sessionId) {
  const project = resourceId(projectId, "project");
  const session = resourceId(sessionId, "session");
  const current = timelineStore.get().data;
  if (current?.projectId === project && current?.sessionId === session) return;
  return reloadTimeline(project, session);
}

async function reloadTimeline(projectId, sessionId, force = false) {
  finishingRun = null;
  if (force) sessionCache.delete(cacheKey({ projectId, sessionId }));
  else rememberTimeline();
  generation += 1;
  const token = generation;
  cancelRefresh();
  resetHistoryReads();
  initialRequest = null;
  liveConnection.select("", "");
  stopTimer();
  pollDelay = FALLBACK_POLL_MS;
  const cached = force ? null : sessionCache.get(cacheKey({ projectId, sessionId }));
  if (cached) {
    timelineStore.setData({ ...cached, cached: true, syncing: true, syncError: null, loadingHistory: false, historyError: null });
    await refreshTimeline(token);
    if (token === generation) subscribeLiveTimeline();
    return;
  }
  timelineStore.setData({
    projectId,
    sessionId,
    cursor: 0,
    latestEventId: 0,
    historyLost: false,
    events: [],
    turns: [],
    initializing: true,
    hasOlder: false,
    ...(force && timelineStore.get().data?.projectId === projectId && timelineStore.get().data?.sessionId === sessionId
      ? { events: timelineStore.get().data.events, cached: true, syncing: true } : {}),
  });
  return loadInitialTimeline(token);
}

function loadInitialTimeline(token) {
  if (token !== generation || paused) return Promise.resolve();
  if (initialRequest) return initialRequest;
  const request = Promise.resolve().then(async () => {
    if (token !== generation) return;
    try {
      const current = timelineStore.get().data;
      if (snapshotAvailable) {
        try {
          const page = await readConversation(current, "limit=1", selectionAbort.signal);
          if (token !== generation) return;
          timelineStore.setData(snapshotData(current, page));
          subscribeLiveTimeline();
          if (!liveConnection.isConnected()) await refreshTimeline(token);
          return;
        } catch (error) {
          if (error.status !== 404 || error.code === "session_not_found") throw error;
          snapshotAvailable = false;
        }
      }
      const page = (await readTimeline(`${endpoint(current)}/turns?limit=64`)).data;
      if (token !== generation) return;
      const selected = page.items.slice(-4);
      const start = selected[0]?.first_event_id ?? Math.max(1, page.latest_event_id);
      const events = await readHistoryRange(current, start, page.latest_event_id, token);
      if (token !== generation) return;
      timelineStore.setData({ ...current, initializing: false, cursor: page.latest_event_id,
        latestEventId: page.latest_event_id, events, turns: page.items,
        firstLoadedTurn: selected[0]?.first_event_id ?? 0,
        hasOlder: Boolean(page.has_more || page.items.length > selected.length),
        indexInitialized: true, indexHasMore: page.has_more, indexBefore: page.next_before,
        historyLost: Boolean(page.history_lost) });
      subscribeLiveTimeline();
      if (!liveConnection.isConnected()) await refreshTimeline(token);
    } catch (error) {
      if (token !== generation || error.name === "AbortError") return;
      if (isTransientTimelineError(error)) {
        timelineStore.setData({ ...timelineStore.get().data, syncError: error });
        pollDelay = Math.min(pollDelay * 2, 15_000);
        schedulePoll(token);
      } else timelineStore.setError(error);
    } finally {
      if (initialRequest === request) initialRequest = null;
    }
  });
  initialRequest = request;
  return request;
}

// Historical pages never advance the live cursor. New pushes may arrive while
// older pages load; merge into the current state at commit, not its old copy.
async function readHistoryRange(data, first, end, token, signal = selectionAbort?.signal) {
  let cursor = first - 1;
  const events = [];
  while (cursor < end && historyCurrent(token, data, signal)) {
    const page = (await readTimeline(`${endpoint(data)}/events?after=${cursor}&limit=32${data.epoch ? `&epoch=${data.epoch}` : ""}`, signal)).data;
    if (!historyCurrent(token, data, signal)) return [];
    const next = Number(page.next_cursor);
    if (!Number.isSafeInteger(next) || next <= cursor)
      throw new Error(t("messageAction.historyChanged", {}, "消息已不在当前会话历史中，请刷新会话"));
    events.push(...(page.items ?? []).filter(event => event.event_id >= first && event.event_id <= end));
    cursor = next;
  }
  return events;
}

export function loadOlderTimeline() {
  const data = timelineStore.get().data;
  if (!data?.sessionId || !data.hasOlder || data.initializing || paused) return Promise.resolve();
  if (historyRequest) return historyRequest;
  const token = generation;
  const signal = selectionAbort?.signal;
  timelineStore.setData({ ...data, loadingHistory: true, historyError: null });
  const request = (async () => {
    try {
      if (data.epoch) {
        const scan = data.olderScanBefore === undefined ? "" :
          `&scan_before=${data.olderScanBefore}&epoch=${data.epoch}`;
        const page = await readConversation(data, `before=${data.firstLoadedTurn}&limit=1${scan}`, signal);
        if (!historyCurrent(token, data, signal)) return;
        if (page.epoch !== data.epoch) { await reloadSelectedTimeline(); return; }
        const current = timelineStore.get().data;
        const events = mergeTimelineEvents(current.events, page.items).events;
        const ownsBoundary = current.firstLoadedTurn === data.firstLoadedTurn &&
          current.olderScanBefore === data.olderScanBefore;
        timelineStore.setData({ ...current, events, turns: updateTurns(current, events),
          // Only establish an unknown live cursor from rows actually read.
          // A newer append observed by an older-page GET still needs replay.
          cursor: current.cursor || Math.max(0, ...page.items.map(item => item.aggregate_end_id || item.event_id)),
          latestEventId: Math.max(current.latestEventId, page.latest_event_id),
          historyNotices: mergeConversationNotices(current.historyNotices, page.notices),
          olderScanBefore: ownsBoundary ? page.next_scan_before : current.olderScanBefore,
          firstLoadedTurn: earlierCursor(current.firstLoadedTurn, page.next_before),
          hasOlder: ownsBoundary ? page.has_more : current.hasOlder,
          ...(!page.has_more || page.next_before <= current.indexBefore
            ? indexProgress(current, page.next_before, page.has_more) : {}), loadingHistory: false });
        return;
      }
      const page = (await readTimeline(`${endpoint(data)}/turns?before=${data.firstLoadedTurn}&limit=4`, signal)).data;
      if (!historyCurrent(token, data, signal)) return;
      const events = page.items.length ? await readHistoryRange(data,
        page.items[0].first_event_id, data.firstLoadedTurn - 1, token, signal) : [];
      if (!historyCurrent(token, data, signal)) return;
      const current = timelineStore.get().data;
      const merged = mergeTimelineEvents(current.events, events).events;
      const turns = updateTurns(current, merged, page.items);
      const valid = page.items.filter(item => turns.some(turn => turn.first_event_id === item.first_event_id));
      const before = valid[0]?.first_event_id ?? page.next_before ?? current.firstLoadedTurn;
      const stale = page.items.length && !valid.length;
      timelineStore.setData({ ...current, events: merged, turns,
        firstLoadedTurn: earlierCursor(current.firstLoadedTurn, before),
        hasOlder: stale || before > current.firstLoadedTurn ? current.hasOlder : Boolean(page.has_more),
        ...(!stale && before <= current.indexBefore ? indexProgress(current, before, page.has_more) : {}),
        loadingHistory: false });
    } catch (error) {
      if (historyCurrent(token, data, signal) && error.name !== "AbortError")
        timelineStore.setData({ ...timelineStore.get().data, loadingHistory: false, historyError: error });
    } finally { if (historyRequest === request) historyRequest = null; }
  })();
  historyRequest = request;
  return request;
}

export function loadOlderConversationIndex() {
  const data = timelineStore.get().data;
  if (!data?.indexHasMore || indexRequest || paused) return indexRequest ?? Promise.resolve();
  const token = generation;
  const signal = selectionAbort?.signal;
  const request = (async () => {
    try {
      const initial = data.indexInitialized === false;
      const before = initial ? 0 : data.indexBefore;
      const page = (await readTimeline(`${endpoint(data)}/turns?before=${before}&limit=64`, signal)).data;
      if (!historyCurrent(token, data, signal)) return;
      if (data.epoch && page.epoch !== data.epoch) { await reloadSelectedTimeline(); return; }
      const current = timelineStore.get().data;
      const turns = updateTurns(current, current.events, page.items.map(turn => ({ ...turn,
        indexed_through: page.latest_event_id ?? data.latestEventId })));
      const stale = page.items.length && !page.items.some(item => turns.some(turn =>
        turn.first_event_id === item.first_event_id));
      timelineStore.setData({ ...current, turns,
        ...(stale ? {} : initial && current.indexInitialized === false
          ? { indexBefore: page.next_before, indexHasMore: page.has_more, indexInitialized: true }
          : { ...indexProgress(current, page.next_before, page.has_more), indexInitialized: true }) });
    } finally { if (indexRequest === request) indexRequest = null; }
  })();
  indexRequest = request;
  return request;
}

export async function revealConversationTurn(id) {
  const data = timelineStore.get().data;
  const turn = data?.turns?.find(item => item.first_event_id === id);
  if (!turn || paused) return;
  if (data.events.some(event => event.event_id === id)) return;
  const token = generation;
  const signal = selectionAbort?.signal;
  const events = await readHistoryRange(data, id, turn.end_event_id, token, signal);
  if (!historyCurrent(token, data, signal)) return;
  const current = timelineStore.get().data;
  const merged = mergeTimelineEvents(current.events, events).events;
  const first = Math.min(current.firstLoadedTurn || id, id);
  timelineStore.setData({ ...current, events: merged, turns: updateTurns(current, merged),
    firstLoadedTurn: first, olderScanBefore: undefined, hasOlder: Boolean(current.indexHasMore ||
      current.turns.some(item => item.first_event_id < first)) });
}

export function reloadSelectedTimeline() {
  const current = timelineStore.get().data;
  if (!current?.sessionId) return Promise.resolve();
  return reloadTimeline(current.projectId, current.sessionId, true);
}

export function refreshSelectedTimeline() {
  if (timelineStore.get().data?.initializing) return Promise.resolve();
  if (liveConnection.isConnected()) { subscribeLiveTimeline(); return Promise.resolve(); }
  pollDelay = FALLBACK_POLL_MS;
  return refreshTimeline(generation);
}

export function clearTimeline() {
  rememberTimeline();
  watchedRun = null;
  finishingRun = null;
  generation += 1;
  cancelRefresh();
  stopTimer();
  selectionAbort?.abort();
  selectionAbort = null;
  historyRequest = indexRequest = null;
  initialRequest = null;
  liveConnection.select("", "");
  timelineStore.setData({ projectId: "", sessionId: "", cursor: 0, latestEventId: 0, historyLost: false, events: [], turns: [] });
}

function subscribeLiveTimeline() {
  const current = timelineStore.get().data;
  if (!current?.sessionId) return;
  cancelRefresh();
  stopTimer();
  liveConnection.select(current.projectId, current.sessionId, () => timelineStore.get().data?.cursor ?? 0);
  schedulePoll(generation);
}

// WebSocket and HTTP replay share the same merge rules, retention and renderer.
// A newer push invalidates in-flight fallback reads, preventing stale overwrites.
export function applyLiveTimeline(replay) {
  const current = timelineStore.get().data;
  if (!current?.sessionId || current.initializing || current.projectId !== replay.project_id || current.sessionId !== replay.session_id ||
      !Array.isArray(replay.items)) return;
  if (current.epoch && replay.epoch && replay.epoch !== current.epoch) {
    void reloadSelectedTimeline(); return;
  }
  const next = Number(replay.next_cursor);
  const announced = Number(replay.latest_event_id);
  if (!Number.isSafeInteger(next) || next < current.cursor ||
      !Number.isSafeInteger(announced) || announced < next) return;
  const latest = Math.max(announced, current.latestEventId ?? 0);
  // The server's baseline, unlike adjacent event IDs, must be contiguous.
  // Don't advance over a missing batch, even if later frames keep arriving.
  if (Number.isSafeInteger(replay.after) && replay.after > current.cursor) {
    if (liveConnection.isConnected()) subscribeLiveTimeline();
    else if (!refreshAbort) void refreshTimeline(generation);
    return;
  }
  // A subscription acknowledgement can overlap a newer replay. Do not
  // interrupt its read or hide an already announced gap at this cursor.
  if (next === current.cursor && latest <= current.latestEventId &&
      (!replay.history_lost || current.historyLost)) return;
  const additions = replay.items.filter((item) => Number.isSafeInteger(Number(item.event_id)) &&
    Number(item.event_id) > current.cursor && Number(item.event_id) <= next);
  const merged = mergeTimelineEvents(current.events, additions);
  let historyLost = merged.cleared ? false : current.historyLost || Boolean(replay.history_lost);
  const events = merged.events;
  cancelRefresh();
  stopTimer();
  if (merged.cleared) resetHistoryReads();
  const turns = updateTurns(current, events);
  timelineStore.setData({ ...current, cursor: next, latestEventId: latest, historyLost, events, turns,
    syncing: next < latest, syncError: null,
    ...(merged.cleared ? { hasOlder: false, loadingHistory: false, historyError: null,
      indexHasMore: false, indexBefore: 0,
      olderScanBefore: undefined, historyNotices: [],
      firstLoadedTurn: turns[0]?.first_event_id ?? 0 } : {}) });
  const updated = timelineStore.get().data;
  if (finishingRun && runAwaitingRelease(finishingRun, updated)) finishingRun = null;
  if (next < latest || finishingRun || matchesRun(current, watchedRun)) schedulePoll(generation);
}

liveConnection.subscribe((event) => {
  if (event.type === "runtime_changed") { clearTimelineCache(); void reloadSelectedTimeline(); }
  else if (event.type === "events") applyLiveTimeline(event);
  else if (event.type === "status") {
    if (event.connected) {
      stopTimer();
      if (timelineStore.get().data?.initializing) void loadInitialTimeline(generation);
      else schedulePoll(generation);
    }
    else {
      const current = timelineStore.get().data;
      if (current?.events?.some(event => event.stream_volatile))
        timelineStore.setData(committedTimeline(current));
      pollDelay = FALLBACK_POLL_MS; schedulePoll(generation);
    }
  }
});

function pauseTimelineReads() {
  paused = true;
  cancelRefresh();
  stopTimer(); selectionAbort?.abort();
  historyRequest = indexRequest = initialRequest = null;
  const current = timelineStore.get().data;
  if (current?.loadingHistory) timelineStore.setData({ ...current, loadingHistory: false });
}
function resumeTimelineReads() {
  if (document.hidden) return;
  if (paused) { paused = false; selectionAbort = new AbortController(); }
  if (timelineStore.get().data?.initializing) void loadInitialTimeline(generation);
  else if (!liveConnection.isConnected()) void refreshTimeline(generation);
  else schedulePoll(generation);
}
window.addEventListener("pagehide", pauseTimelineReads);
window.addEventListener("pageshow", resumeTimelineReads);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) pauseTimelineReads(); else resumeTimelineReads();
});

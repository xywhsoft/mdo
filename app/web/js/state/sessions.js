import { t as uiErrorText, t } from "../i18n.js";
import { ApiError, api, resourceId } from "../api/client.js";
import { createResourceStore } from "./store.js";

import { downloadSessionBackup } from "../api/backup-download.js";
import { isTransientReadError } from "../api/read-recovery.js";
import { createRequestRecovery } from "../api/request-recovery.js";
import { runSessionFork } from "./session-fork.js";
import { runSessionProfileUpdate, runSessionPermissionUpdate } from "./session-profile.js";
import { withSessionRuntime } from "./session-runtime.js";

const readRecovery = { recoverRead: isTransientReadError,
  retainDataOnError: isTransientReadError };
export const sessionsStore = createResourceStore({ generation: 0, items: [] }, readRecovery);
export const sessionDetailStore = createResourceStore(null, readRecovery);

export function loadSessions({ retry = false } = {}) {
  return sessionsStore.load(async signal => {
    const data = (await api.get("/sessions", { signal })).data;
    if (!Array.isArray(data?.items))
      throw new Error(t("sessionList.invalidResponse", {}, "会话列表响应无效"));
    return data;
  }, { background: !retry });
}

export function loadSession(projectId, sessionId) {
  const previous = sessionDetailStore.get().data;
  if (previous && (previous.project_id !== projectId || previous.id !== sessionId))
    sessionDetailStore.reset();
  return sessionDetailStore.load(signal => readSession(projectId, sessionId, { signal }));
}

export async function readSession(projectId, sessionId, options = {}) {
  const project = resourceId(projectId, "project");
  const session = resourceId(sessionId, "session");
  const response = await api.get(`/projects/${project}/sessions/${session}`, options);
  if (response.data?.project_id !== projectId || response.data?.id !== sessionId)
    throw new Error(t("sessionLoad.invalidDetail", {}, "会话响应与当前任务不符，请重新读取"));
  return { ...response.data, etag: response.etag };
}

export async function createSession(input) {
  const body = { project_id: resourceId(input.project_id, "project") };
  for (const key of ["title", "agent_id", "model_id", "reasoning_effort",
    "permission_profile", "client_session_id"]) {
    if (input[key]) body[key] = input[key];
  }
  const response = await api.post("/sessions", body);
  void loadSessions({ retry: true });
  return response.data;
}

function endpoint(session) {
  const project = resourceId(session.project_id, "project");
  const id = resourceId(session.id, "session");
  return `/projects/${project}/sessions/${id}`;
}

function etag(session) {
  if (session.etag) return session.etag;
  const id = resourceId(session.id, "session");
  const revision = Number(session.revision);
  if (!Number.isSafeInteger(revision) || revision < 1) throw new TypeError(uiErrorText("error.detail.sessionRevisionIsInvalid", {}, "session revision is invalid"));
  return `"mdo-session-${id}-${revision}"`;
}

function refreshAfter(response, refresh = true) {
  // The write is already acknowledged. Sidebar recovery must not delay it,
  // and this fresh read supersedes any snapshot started before the write.
  if (refresh) void loadSessions({ retry: true });
  return { ...response.data, etag: response.etag };
}

export async function patchSession(session, patch, { refresh = true } = {}) {
  return refreshAfter(await api.patch(endpoint(session), patch, { ifMatch: etag(session) }), refresh);
}

export async function updateSessionPermission(session, profile, options) {
  return runSessionPermissionUpdate(session, profile, options);
}

export async function updateSessionProfile(session, profile, options) {
  try { return await runSessionProfileUpdate(session, profile, options); }
  finally { void loadSessions({ retry: true }); }
}

export async function trashSession(session, { refresh = true } = {}) {
  const updated = refreshAfter(await api.delete(endpoint(session), { ifMatch: etag(session) }), refresh);
  const selected = sessionDetailStore.get().data;
  // The acknowledgement closes this session for sending immediately, even
  // if an older detail read is still in flight. Leave other selections alone.
  if (selected?.project_id === session.project_id && selected.id === session.id)
    sessionDetailStore.setData(updated);
  return updated;
}

export async function purgeSession(session, { refresh = true } = {}) {
  if (session.status !== "trash") throw new TypeError(uiErrorText("error.detail.onlyTrashedSessionsCanBePermanentlyDeleted", {}, "only trashed sessions can be permanently deleted"));
  let data;
  try {
    data = (await api.post(`${endpoint(session)}/purge`, undefined, { ifMatch: etag(session) })).data;
    if (data?.deleted !== true || data.project_id !== session.project_id || data.id !== session.id)
      throw new ApiError(uiErrorText("error.detail.invalidSessionDeletionAcknowledgement", {}, "Invalid session deletion acknowledgement"), { code: "invalid_response" });
  } catch (error) {
    // A lost acknowledgement may follow a committed deletion. Check absence;
    // never repeat the destructive POST automatically.
    if (!isTransientReadError(error)) throw error;
    try { await readSession(session.project_id, session.id); }
    catch (readError) {
      if (readError?.status === 404 && readError?.code === "session_not_found")
        data = { project_id: session.project_id, id: session.id, deleted: true };
    }
    if (!data) throw error;
  }
  const catalog = sessionsStore.get().data;
  if (refresh && Array.isArray(catalog?.items)) sessionsStore.setData({ ...catalog,
    items: catalog.items.filter(item => item.project_id !== session.project_id || item.id !== session.id) });
  if (refresh) void loadSessions({ retry: true });
  return data;
}

export async function restoreSession(session, { refresh = true } = {}) {
  return refreshAfter(await api.post(`${endpoint(session)}/restore`, undefined, { ifMatch: etag(session) }), refresh);
}

export async function loadSessionHistory(session, { signal, fork = false,
  createRecovery = createRequestRecovery } = {}) {
  const project = resourceId(session.project_id, "project"), id = resourceId(session.id, "session");
  const path = `${endpoint({ project_id: project, id })}/history${fork ? "?fork=1" : ""}`;
  const read = async signal => {
    const response = await withSessionRuntime(project, id, () => api.get(path, { signal }), { signal });
    const data = response.data;
    if (data?.project_id !== project || data?.session_id !== id ||
        !Number.isSafeInteger(data.revision) || data.revision < 1 ||
        !Number.isSafeInteger(data.last_sequence) || data.last_sequence < 0 ||
        response.etag !== `"mdo-session-${id}-${data.revision}"`)
      throw new ApiError(uiErrorText("error.detail.invalidSessionHistoryBoundary", {}, "Invalid session history boundary"), { code: "session_history_unavailable" });
    return { ...data, etag: response.etag };
  };
  // Edit/retry already owns a shared deadline. Its supplied signal requests
  // one attempt, avoiding nested recovery budgets around the same history GET.
  if (signal) return read(signal);
  const recovery = createRecovery();
  try { return await recovery.request(read); }
  catch (error) {
    if (!isTransientReadError(error)) throw error;
    const final = new ApiError(uiErrorText("error.detail.theSessionHistoryBoundaryCouldNotBeRead", {}, "The session history boundary could not be read"), {
      code: "session_history_unavailable", status: error.status });
    final.cause = error; throw final;
  } finally { recovery.dispose(); }
}

function sequence(value) {
  const number = Number(value);
  if (!Number.isSafeInteger(number) || number < 0) throw new TypeError(uiErrorText("error.detail.sessionSequenceIsInvalid", {}, "session sequence is invalid"));
  return number;
}

export async function forkSession(session, input, options) {
  try { return await runSessionFork(session, input, options); }
  finally {
    // A cancelled or uncertain acknowledgement may already have created the
    // child. Keep it discoverable without treating cancellation as a success.
    void loadSessions({ retry: true });
  }
}

export async function truncateSession(session, throughSequence, sourceEventId, options = {}) {
  const body = { through_sequence: sequence(throughSequence) };
  if (sourceEventId !== undefined) {
    body.source_event_id = sequence(sourceEventId);
    if (!body.source_event_id) throw new TypeError(uiErrorText("error.detail.sourceEventIdMustBePositive", {}, "source event ID must be positive"));
  }
  if (options.editId) {
    if (!/^[0-9a-f]{32}$/.test(options.editId) || !body.source_event_id)
      throw new TypeError(uiErrorText("error.detail.guardedEditIdentityIsInvalid", {}, "Guarded edit identity is invalid"));
    body.client_edit_id = options.editId;
    if (options.replacement) body.replacement = options.replacement;
    if (options.historyToken) body.history_token = options.historyToken;
  }
  const response = await withSessionRuntime(session.project_id, session.id,
    () => api.post(`${endpoint(session)}/truncate`, body,
      { ifMatch: etag(session), signal: options.signal }), { signal: options.signal });
  // The acknowledged cut is enough to continue. A sidebar refresh must not
  // delay the next run or convert a successful history edit into a timeout.
  void loadSessions({ retry: true });
  return { ...response.data, etag: response.etag };
}

export async function clearSession(session) {
  return refreshAfter(await api.post(`${endpoint(session)}/clear`, undefined, { ifMatch: etag(session) }));
}

export function exportSession(session, options) {
  return downloadSessionBackup(session.project_id, session.id, options);
}

// The event list stays small. A copy action may fetch one original event on
// demand, but must never accept a neighbouring event after journal compaction.
export async function readCompleteSessionEventText(projectId, sessionId,
  eventId, kind, { recovery, createRecovery = createRequestRecovery, ...options } = {}) {
  const reader = recovery ?? createRecovery();
  try { return await readCompleteEventText(projectId, sessionId, eventId, kind, options, reader); }
  finally { if (!recovery) reader.dispose(); }
}

function historyChanged() {
  return new ApiError(t("messageAction.historyChanged", {},
    "消息已不在当前会话历史中，请刷新会话"), { code: "conversation_changed", status: 409 });
}

async function readCompleteEventText(projectId, sessionId,
  eventId, kind, { endEventId = eventId, epoch = "" }, recovery) {
  if (!Number.isSafeInteger(eventId) || eventId < 1 || typeof kind !== "string")
    throw new TypeError(uiErrorText("error.detail.sessionEventIdentityIsInvalid", {}, "session event identity is invalid"));
  const path = `${endpoint({ project_id: projectId, id: sessionId })}/events`;
  const fence = epoch ? `&epoch=${resourceId(epoch, "history epoch")}` : "";
  if (endEventId !== undefined && endEventId > eventId) {
    if (!Number.isSafeInteger(endEventId) || endEventId - eventId > 4096 || !/^[0-9a-f]{64}$/.test(epoch)) return null;
    let cursor = eventId - 1, first = null, last = null, text = "";
    while (cursor < endEventId) {
      const page = (await recovery.request(signal =>
        api.get(`${path}?after=${cursor}&limit=32${fence}`, { signal }))).data;
      if (page.epoch !== epoch || !page.items?.length || page.next_cursor <= cursor) return null;
      for (const event of page.items) {
        if (event.event_id > endEventId) break;
        first ??= event;
        if (first.event_id !== eventId || first.kind !== kind) return null;
        if (event.kind !== kind || event.run_id !== first.run_id || event.agent_id !== first.agent_id ||
            event.agent_turn !== first.agent_turn || event.agent_depth !== first.agent_depth) continue;
        const part = event.text_truncated
          ? await readCompleteSessionEventText(projectId, sessionId, event.event_id, kind,
            { epoch, recovery }) : event.text;
        if (typeof part !== "string" || text.length + part.length > 1048576) return null;
        text += part; last = event;
      }
      cursor = page.next_cursor;
    }
    return last?.event_id === endEventId ? text : null;
  }
  const data = (await recovery.request(signal =>
    api.get(`${path}?after=${eventId - 1}&limit=1&full_text=1${fence}`, { signal }))).data;
  if (epoch && data?.epoch !== epoch) throw historyChanged();
  const [event] = data?.items ?? [];
  if (data?.items?.length !== 1 || event?.event_id !== eventId ||
      event?.kind !== kind || event?.text_truncated !== false ||
      typeof event?.text !== "string") return null;
  return event.text;
}

// Session events are durable but served in small pages. Keep a one-click
// transcript export bounded, and report when its source cannot be complete.
const TRANSCRIPT_PAGE_SIZE = 32;
const TRANSCRIPT_MAX_EVENTS = 4096;
const TRANSCRIPT_MAX_FULL_TEXT_EVENTS = 64;
const TRANSCRIPT_MAX_FULL_TEXT_BYTES = 2 * 1024 * 1024;

export async function loadSessionTranscript(session, { createRecovery = createRequestRecovery } = {}) {
  // Pages and complete bodies belong to one export, not one deadline per GET.
  const recovery = createRecovery();
  try {
    // A history edit may race an export. Discard that whole snapshot and read
    // once more quietly, sharing the existing deadline rather than mixing pages.
    for (let attempt = 0; ; attempt++) {
      try { return await readSessionTranscript(session, recovery); }
      catch (error) {
        if (error?.code !== "conversation_changed") throw error;
        if (attempt) throw historyChanged();
      }
    }
  }
  finally { recovery.dispose(); }
}

async function readSessionTranscript(session, recovery) {
  let cursor = 0;
  let latestEventId = null;
  let historyLost = false;
  let epoch = "";
  const events = [];
  const path = `${endpoint(session)}/events`;
  while (events.length < TRANSCRIPT_MAX_EVENTS) {
    const replay = (await recovery.request(signal =>
      api.get(`${path}?after=${cursor}&limit=${TRANSCRIPT_PAGE_SIZE}${epoch ? `&epoch=${epoch}` : ""}`, { signal }))).data;
    if (!/^[0-9a-f]{64}$/.test(replay?.epoch))
      throw new ApiError(uiErrorText("error.detail.invalidConversationHistoryIdentity", {}, "Invalid conversation history identity"), { code: "invalid_response" });
    if (epoch && replay.epoch !== epoch) throw historyChanged();
    epoch = replay.epoch;
    const latest = Number(replay.latest_event_id);
    const next = Number(replay.next_cursor);
    if (!Number.isSafeInteger(latest) || !Number.isSafeInteger(next) ||
        latest < 0 || next < cursor) throw new Error(t("session.exportInvalidCursor", {},
          "会话事件游标无效，无法导出 Markdown"));
    if (latestEventId === null) latestEventId = latest;
    historyLost ||= Boolean(replay.history_lost);
    for (const event of replay.items ?? []) {
      const id = Number(event.event_id);
      if (!Number.isSafeInteger(id) || id <= cursor || id > latestEventId) continue;
      events.push(event);
    }
    const previous = cursor;
    cursor = next;
    if (cursor >= latestEventId) break;
    if (next === previous || !(replay.items?.length)) {
      historyLost = true;
      break;
    }
  }
  let fullTextReads = 0;
  let fullTextBytes = 0;
  for (let index = 0; index < events.length; index += 1) {
    const event = events[index];
    // Reasoning is omitted by the Markdown formatter. Leave its bounded
    // preview alone and reserve the read budget for exported content.
    if (!event.text_truncated || event.kind === "model_reasoning_delta" ||
        fullTextReads >= TRANSCRIPT_MAX_FULL_TEXT_EVENTS ||
        fullTextBytes >= TRANSCRIPT_MAX_FULL_TEXT_BYTES) continue;
    fullTextReads += 1;
    try {
      const full = await readCompleteSessionEventText(session.project_id,
        session.id, Number(event.event_id), event.kind, { epoch, recovery });
      if (full === null || !full.startsWith(event.text ?? "")) continue;
      const bytes = new TextEncoder().encode(full).length;
      if (bytes > TRANSCRIPT_MAX_FULL_TEXT_BYTES - fullTextBytes) continue;
      fullTextBytes += bytes;
      events[index] = { ...event, text: full, text_truncated: false };
    } catch (error) {
      if (error?.name === "AbortError" || error?.code === "conversation_changed") throw error;
      // Preserve the visible preview and report an incomplete export.
    }
  }
  const textTruncated = events.some((event) => event.text_truncated &&
    event.kind !== "model_reasoning_delta");
  return { events, historyLost, textTruncated,
    limitReached: events.length >= TRANSCRIPT_MAX_EVENTS && cursor < latestEventId };
}

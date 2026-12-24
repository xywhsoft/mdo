import { t as uiErrorText, t } from "../i18n.js";
import { api } from "../api/client.js";
import { createResourceStore } from "./store.js";
import { validateAskAnswer } from "./asks.js";

import { runTaskStopAction } from "./task-stop-action.js";
import { isTransientReadError } from "../api/read-recovery.js";
import { runDecisionAction } from "./decision-action.js";

const OUTPUT_PAGE_BYTES = 32 * 1024;
const OUTPUT_PAGES_PER_REFRESH = 4;
const OUTPUT_RETAINED_BYTES = 256 * 1024;
const ARTIFACT_PREVIEW_BYTES = 64 * 1024;
const STREAM_NAMES = Object.freeze(["stdout", "stderr", "result"]);

// Temporary reads keep known progress; a permanent refusal or missing task
// must not leave its old questions/output usable during a later retry.
const readOptions = { recoverRead: isTransientReadError, retainDataOnError: isTransientReadError };
export const tasksStore = createResourceStore({ total: 0, items: [] }, readOptions);
export const taskDetailStore = createResourceStore(null, readOptions);
export const artifactPreviewStore = createResourceStore();

let selectedTaskId = "";
// Attach transport provenance to the exact published objects without adding
// metadata to server DTOs. setData()/reset() cannot invent a verified read.
const taskReadTokens = new WeakMap();

function taskId(value) {
  const id = String(value ?? "");
  if (!/^[1-9][0-9]*$/.test(id)) throw new TypeError(uiErrorText("error.detail.taskIdIsInvalid", {}, "task ID is invalid"));
  return id;
}

function decodeBase64(value) {
  const binary = window.atob(value || "");
  const bytes = new Uint8Array(binary.length);
  for (let index = 0; index < binary.length; index += 1) bytes[index] = binary.charCodeAt(index);
  return bytes;
}

function appendBytes(previous, chunk) {
  const incoming = decodeBase64(chunk.data);
  const contiguous = previous && !chunk.dropped && Number(chunk.start) === previous.next;
  const base = contiguous ? previous.bytes : new Uint8Array();
  let bytes = new Uint8Array(base.length + incoming.length);
  bytes.set(base);
  bytes.set(incoming, base.length);
  let clientDropped = previous?.clientDropped ?? false;
  if (bytes.length > OUTPUT_RETAINED_BYTES) {
    bytes = bytes.slice(bytes.length - OUTPUT_RETAINED_BYTES);
    clientDropped = true;
  }
  return {
    bytes,
    text: new TextDecoder().decode(bytes),
    start: Number(chunk.start),
    next: Number(chunk.next),
    dropped: Boolean(chunk.dropped) || Boolean(previous?.dropped) || Boolean(previous && !contiguous),
    clientDropped,
  };
}

async function readOutput(id, previous, signal) {
  let streams = previous?.streams ?? {};
  for (let page = 1; ; page++) {
    const offsets = STREAM_NAMES.map(name => `${name}=${streams[name]?.next ?? 0}`).join("&");
    const { data } = await api.get(`/tasks/${id}/output?${offsets}&limit=${OUTPUT_PAGE_BYTES}`, { signal });
    if (signal.aborted) throw new DOMException("Task read cancelled", "AbortError");
    const next = {};
    let received = 0, advanced = false;
    for (const name of STREAM_NAMES) {
      const chunk = data[name];
      next[name] = appendBytes(streams[name], chunk);
      received += next[name].next - Number(chunk.start);
      if (next[name].next > (streams[name]?.next ?? 0)) advanced = true;
    }
    // The server shares one page budget across all streams. "complete"
    // describes the process, so even a terminal full page needs a lookahead.
    const more = advanced && received >= OUTPUT_PAGE_BYTES;
    if (!more || page >= OUTPUT_PAGES_PER_REFRESH)
      return { complete: Boolean(data.complete) && !more, more, streams: next };
    streams = next;
  }
}

export function loadTasks({ retry = false } = {}) {
  const state = tasksStore.get();
  if (tasksStore.isPending()) return Promise.resolve(state);
  return tasksStore.load(async signal => {
    const reply = await api.get("/tasks", { signal });
    if (reply.data && typeof reply.data === "object") taskReadTokens.set(reply.data, reply.writeToken);
    return reply.data;
  }, { background: !retry });
}

export function selectedTask() {
  return selectedTaskId;
}

export function clearSelectedTask() {
  selectedTaskId = "";
  taskDetailStore.reset();
  artifactPreviewStore.reset();
}

export async function selectTask(value) {
  const id = taskId(value);
  if (selectedTaskId !== id) {
    selectedTaskId = id;
    taskDetailStore.reset();
    artifactPreviewStore.reset();
  }
  return refreshSelectedTask({ retry: true });
}

export function refreshSelectedTask({ retry = false } = {}) {
  if (!selectedTaskId) return Promise.resolve(taskDetailStore.get());
  const state = taskDetailStore.get();
  if (taskDetailStore.isPending()) return Promise.resolve(state);
  const id = selectedTaskId;
  const previous = taskDetailStore.get().data?.id === id ? taskDetailStore.get().data : null;
  return taskDetailStore.load(async signal => {
    const [detail, output, artifacts, asks] = await Promise.all([
      api.get(`/tasks/${id}`, { signal }),
      readOutput(id, previous?.output, signal),
      api.get("/artifacts", { signal }),
      api.get(`/tasks/${id}/asks`, { signal }),
    ]);
    if (!Array.isArray(asks.data?.items))
      throw new TypeError(t("ask.invalidResponse", {}, "询问响应无效"));
    const data = {
      id,
      detail: detail.data,
      asks: asks.data,
      output,
      artifacts: (artifacts.data?.items ?? []).filter((item) => String(item.task_id) === id).reverse(),
    };
    taskReadTokens.set(data, detail.writeToken);
    return data;
  }, { background: !retry });
}

export async function answerTaskAsk(value, askId, answer) {
  const id = taskId(value);
  const validated = validateAskAnswer(askId, answer);
  // Return the acknowledgement before reading again so the card can lock an
  // accepted answer even when the following snapshot cannot be retrieved.
  return runDecisionAction({ path: `/tasks/${id}/asks/${validated.id}`,
    id: validated.id, field: "answer", value: validated.answer });
}

export function readArtifactPreview(artifact) {
  const id = taskId(artifact?.id);
  const ownerTask = taskId(artifact?.task_id);
  if (!selectedTaskId || ownerTask !== selectedTaskId) throw new TypeError(uiErrorText("error.detail.artifactDoesNotBelongToTheSelectedTask", {}, "artifact does not belong to the selected task"));
  artifactPreviewStore.reset();
  return artifactPreviewStore.load(async () => {
    const response = await api.get(`/artifacts/${id}?offset=0&limit=${ARTIFACT_PREVIEW_BYTES}`);
    const chunk = response.data;
    const bytes = decodeBase64(chunk.data);
    const textual = /^(text\/|application\/(json|xml|javascript))/.test(chunk.media_type || "");
    return {
      artifact,
      bytes,
      text: textual ? new TextDecoder().decode(bytes) : "",
      eof: Boolean(chunk.eof),
      totalSize: Number(chunk.total_size),
      mediaType: chunk.media_type || artifact.media_type || "application/octet-stream",
      sha256: chunk.sha256 || artifact.sha256 || "",
    };
  });
}

export async function cancelTask(value) {
  const id = taskId(value);
  const known = tasksStore.get().data?.items?.find(item => String(item.id) === id) ??
    (taskDetailStore.get().data?.id === id ? taskDetailStore.get().data.detail : null);
  const stopped = await runTaskStopAction({ id, task: known, observe: () => {
    const list = tasksStore.get().data, detail = taskDetailStore.get().data;
    if (list && taskReadTokens.has(list)) {
      const item = list.items?.find(item => String(item.id) === id);
      if (item?.terminal || item?.stop_requested)
        return { data: item, writeToken: taskReadTokens.get(list) };
    }
    return detail?.id === id && taskReadTokens.has(detail)
      ? { data: detail.detail, writeToken: taskReadTokens.get(detail) } : null;
  } });
  // The acknowledged snapshot remains authoritative even if the subsequent
  // read fails. Do not make an accepted stop look available for resubmission.
  const list = tasksStore.get().data;
  if (list?.items) tasksStore.setData({ ...list,
    items: list.items.map((item) => String(item.id) === id ? stopped : item) });
  const detail = taskDetailStore.get().data;
  if (detail?.id === id) taskDetailStore.setData({ ...detail, detail: stopped });
  // Confirmation must not wait for secondary list/output/ask reads. Those
  // stores preserve the acknowledged data if a later refresh is unavailable.
  void loadTasks().then(() => {
    if (selectedTaskId === id) return refreshSelectedTask();
  });
  return stopped;
}

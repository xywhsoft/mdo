import { t as uiErrorText } from "../../i18n.js";
import { ApiError, api, currentPageWriteToken, resourceId } from "../../api/client.js";
import { createRequestRecovery } from "../../api/request-recovery.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { targetState } from "../../api/target.js";

export const MAX_QUEUE_ITEMS = 256;

const epoch = () => JSON.stringify([targetState().selected,
  targetState().runtimeChanged, currentPageWriteToken()]);
const definite = new Set(["quota_exceeded", "daily_token_limit", "service_quota_exceeded", "insufficient_balance"]);
const uncertain = error => !definite.has(error?.code) && (isTransientReadError(error) ||
  ["invalid_response", "queue_unavailable", "remote_result_unconfirmed"].includes(error?.code));
const pending = () => new ApiError(uiErrorText("error.detail.queueWriteConfirmationIsPending", {}, "Queue write confirmation is pending"), { code: "queue_confirmation_pending" });

function path(key, id = "") {
  const [project, session] = key.split("/");
  return `/projects/${resourceId(project, "project")}/sessions/${resourceId(session, "session")}/queue` +
    (id ? `/${resourceId(id, "queue item")}` : "");
}

export function queueResponse(response) {
  const items = response?.data?.items;
  const ids = new Set();
  if (!Array.isArray(items) || items.length > MAX_QUEUE_ITEMS || items.some(item => {
    if (typeof item?.id !== "string" || !/^[A-Za-z0-9_-][A-Za-z0-9._-]*$/.test(item.id) ||
        ids.has(item.id) || typeof item.text !== "string" ||
        !["pending", "staged", "sending", "editing", "cancelled"].includes(item.state) ||
        (item.hold_for_edit !== undefined && (typeof item.hold_for_edit !== "boolean" || item.state !== "staged")) ||
        typeof item.priority !== "boolean" || !Array.isArray(item.attachments) ||
        item.attachments.some(id => typeof id !== "string" || !/^[0-9a-f]{32}$/.test(id))) return true;
    ids.add(item.id); return false;
  })) throw new ApiError(uiErrorText("error.detail.invalidPromptQueueResponse", {}, "Invalid prompt queue response"), { code: "invalid_response" });
  const data = response.data;
  if ((data.revision !== undefined && (!Number.isSafeInteger(data.revision) || data.revision < 0)) ||
      [data.remaining_items, data.remaining_text_bytes].some(value =>
        value !== undefined && (!Number.isSafeInteger(value) || value < 0)) ||
      (data.managed !== undefined && typeof data.managed !== "boolean") ||
      (data.compact_actions !== undefined && typeof data.compact_actions !== "boolean") ||
      (data.native_dispatch !== undefined && typeof data.native_dispatch !== "boolean") ||
      (data.actions !== undefined && (!Array.isArray(data.actions) || data.actions.length > 32)))
    throw new ApiError(uiErrorText("error.detail.invalidPromptQueueMetadata", {}, "Invalid prompt queue metadata"), { code: "invalid_response" });
  return response;
}

export function queueDelta(data) {
  const action = data?.action;
  const id = value => typeof value === "string" && /^[0-9a-f]{32}$/.test(value);
  return action && ["move", "remove"].includes(action.kind) && id(action.id) && id(action.item) &&
    (action.before === "" || (action.kind === "move" && id(action.before))) &&
    Number.isSafeInteger(data.previous_revision) && data.previous_revision >= 0 &&
    data.revision === data.previous_revision + 1 && Number.isSafeInteger(data.revision) &&
    typeof data.managed === "boolean" && Number.isSafeInteger(data.remaining_items) &&
    data.remaining_items >= 0 && data.remaining_items <= MAX_QUEUE_ITEMS;
}

function validReceipt(value, id) {
  return value?.id === id && ["starting", "accepted", "cancelled"].includes(value.state) &&
    (!value.run_id || /^run-[A-Za-z0-9_.-]+$/.test(value.run_id)) &&
    (value.state !== "accepted" || Boolean(value.run_id));
}

async function receipt(key, id, signal, verify, detailed = false) {
  try {
    const reply = await api.get(path(key, id), { signal });
    verify?.(reply, signal);
    const value = reply.data;
    if (!validReceipt(value, id))
      throw new ApiError(uiErrorText("error.detail.invalidPromptQueueReceipt", {}, "Invalid prompt queue receipt"), { code: "invalid_response" });
    return detailed || value.state !== "starting" ? value : null;
  } catch (error) {
    if (error?.status === 404 && error.code === "queue_receipt_not_found") return null;
    throw error;
  }
}

export function createPromptQueueTransport({ createRecovery = createRequestRecovery,
  stamp = epoch } = {}) {
  async function read(operation) {
    const recovery = createRecovery();
    try { return await recovery.request(operation); }
    finally { recovery.dispose(); }
  }

  // A lost write acknowledgement is not permission to repeat a write. An
  // absent item may have been removed by another page. Confirm by exact ID,
  // desired state or its immutable run receipt, sharing one bounded budget.
  async function mutate(key, id, send, proves, { origin = stamp(),
    runReceipt = false, conflicts = [], acceptsReceipt } = {}) {
    const recovery = createRecovery(), token = currentPageWriteToken();
    let submitted = false, confirming = false;
    function assertOwner(signal) {
      recovery.assertActive();
      if (signal?.aborted || stamp() !== origin)
        throw new DOMException("Queue write target changed", "AbortError");
    }
    function verify(reply, signal) {
      assertOwner(signal);
      if (token && reply?.writeToken !== token)
        throw new ApiError(uiErrorText("error.detail.queueServiceRestarted", {}, "Queue service restarted"), { code: "write_token_conflict" });
    }
    function checked(reply, signal) {
      verify(reply, signal);
      return queueResponse(reply);
    }
    let original;
    try {
      try {
        const reply = await recovery.request(signal => {
          assertOwner(signal); submitted = true; return send(signal);
        }, { retry: false });
        verify(reply);
        if (acceptsReceipt?.(reply.data)) return reply;
        checked(reply);
        if (proves(reply.data.items, reply.data)) return reply;
        throw new ApiError(uiErrorText("error.detail.invalidQueueWriteAcknowledgement", {}, "Invalid queue write acknowledgement"), { code: "invalid_response" });
      } catch (error) {
        if (error?.name === "AbortError" || (!uncertain(error) && !conflicts.includes(error?.code))) throw error;
        original = error; confirming = true;
      }
      try {
        return await recovery.request(async signal => {
          assertOwner(signal);
          const reply = checked(await api.get(path(key), { signal }), signal);
          if (proves(reply.data.items, reply.data)) return reply;
          if (runReceipt && !reply.data.items.some(item => item.id === id) &&
              await receipt(key, id, signal, verify)) {
            assertOwner(signal); return reply;
          }
          throw pending();
        }, { retryable: error => isTransientReadError(error) || error?.code === "queue_confirmation_pending" });
      } catch (failure) { original.confirmationError = failure; throw original; }
    } catch (error) {
      if (confirming || (submitted && (uncertain(error) || error?.name === "AbortError"))) {
        error.queueAdmissionUncertain = true; error.queueItemId = id;
      }
      throw error;
    } finally { recovery.dispose(); }
  }

  function state(key, id, next, states, runReceipt = false) {
    return mutate(key, id, signal => api.put(path(key, id), { state: next }, { signal }),
      items => items.some(item => item.id === id && states.includes(item.state)),
      { runReceipt, conflicts: ["queue_state_conflict"] });
  }

  return Object.freeze({
    stamp,
    readQueue: key => read(async signal => queueResponse(await api.get(path(key), { signal }))),
    readReceipt: (key, id) => read(signal => receipt(key, resourceId(id, "queue item"), signal)),
    async readStatus(key, id) {
      const origin = stamp();
      const value = await read(signal => receipt(key, resourceId(id, "queue item"), signal, null, true));
      if (stamp() !== origin) throw new DOMException("Message target changed", "AbortError");
      return value;
    },
    async cancel(key, id) {
      const origin = stamp(), recovery = createRecovery();
      const guard = () => { recovery.assertActive(); if (stamp() !== origin) throw new DOMException("Message target changed", "AbortError"); };
      try {
        guard();
        try {
          const { data } = await recovery.request(signal => { guard(); return api.post(`${path(key, id)}/cancel`, undefined, { signal }); }, { retry: false, mutation: true });
          guard();
          // The current host returns the same receipt as GET. Older or
          // incomplete acknowledgements still require a status read.
          if (validReceipt(data, id) && data.cancel_requested === true &&
              typeof data.terminal === "boolean" && typeof data.executed === "boolean" &&
              typeof data.phase === "string" && data.phase) return data;
        } catch (error) {
          guard();
          if (!uncertain(error) && error?.name !== "AbortError") throw error;
          // A lost cancellation ACK only permits status reads, never an
          // unbounded replay of writes or a replacement run.
        }
        return await recovery.request(async signal => {
          guard(); const status = await receipt(key, id, signal, guard, true); guard();
          if (!status?.cancel_requested) throw pending();
          return status;
        }, { retryable: error => isTransientReadError(error) || error?.code === "queue_confirmation_pending" });
      } finally { recovery.dispose(); }
    },
    post(key, body, { keepalive = false, origin = stamp() } = {}) {
      return mutate(key, body.id, signal => api.post(path(key), body, { keepalive, signal }), items => {
        const item = items.find(item => item.id === body.id);
        if (!item) return false;
        const sameProfile = (!item.profile && !body.profile) || (item.profile && body.profile &&
          ["model_id", "reasoning_effort", "permission_profile"].every(name => item.profile[name] === body.profile[name]));
        if (item.text !== body.text || item.priority !== body.priority ||
            JSON.stringify(item.attachments) !== JSON.stringify(body.attachments) || !sameProfile)
          throw new ApiError(uiErrorText("error.detail.theQueuedMessageIdHasDifferentContent", {}, "The queued message ID has different content"), { code: "queue_id_conflict", status: 409 });
        return true;
      }, { origin, runReceipt: true, conflicts: ["queue_item_consumed"] });
    },
    promote: (key, id) => state(key, id, "pending", ["pending", "sending"], true),
    markSending: (key, id) => state(key, id, "sending", ["sending"], true),
    retry: (key, id) => state(key, id, "pending", ["pending"]),
    action(key, body, { compact = false, origin = stamp() } = {}) {
      const matches = action => ["id", "kind", "item", "before", "revision", "draft_revision"]
        .every(name => action[name] === body[name]);
      return mutate(key, body.item || body.id, signal => api.post(
        `${path(key)}/actions${compact ? "?response=delta" : ""}`, body, { signal }), (_items, data) => {
          const accepted = data.actions?.find(action => action.id === body.id);
          if (!accepted) return false;
          if (!matches(accepted))
            throw new ApiError(uiErrorText("error.detail.queueActionIdHasDifferentContent", {}, "Queue action ID has different content"), { code: "queue_action_conflict", status: 409 });
          return true;
        }, { origin, acceptsReceipt: compact ? data => queueDelta(data) && matches(data.action) : undefined });
    },
    remove: (key, id) => mutate(key, id, signal => api.delete(path(key, id), { signal }),
      items => !items.some(item => item.id === id)),
  });
}

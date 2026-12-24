import { setUiAttribute as writeUiAttribute, setUiText as writeUiText, uiMessage, t as uiText, subscribeLocale, t } from "../../i18n.js";

import { api, resourceId } from "../../api/client.js";
import { createPromptQueueTransport, MAX_QUEUE_ITEMS, queueDelta, queueResponse } from "./prompt-queue-transport.js";

import { clear, element, errorMessage } from "../../utils/dom.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { createUnusedImageCleanup } from "./unused-image-cleanup.js";
import { findModel } from "../../utils/models.js";
import { createQueueReorder } from "./queue-reorder.js";
import { promptContextSummary, promptContextText } from "./prompt-context.js";

function sessionKey(projectId, sessionId) {
  return projectId && sessionId
    ? `${resourceId(projectId, "project")}/${resourceId(sessionId, "session")}` : "";
}

function newId() {
  return Array.from(crypto.getRandomValues(new Uint8Array(16)),
    (byte) => byte.toString(16).padStart(2, "0")).join("");
}

function stagedStatus(entry) {
  if (entry?.state === "rejected") return "queue.rejected";
  if (entry?.state === "waiting_capacity") return "queue.waitingCapacity";
  if (entry?.waitingPredecessor) return "queue.waitingPredecessor";
  return "queue.awaitingAdmission";
}

function applyQueueEdit(items, { kind, item, before }) {
  const entry = items.find(row => row.id === item);
  if (!entry) return items;
  const rest = items.filter(row => row.id !== item);
  if (kind === "remove") return rest;
  const position = before ? rest.findIndex(row => row.id === before) : rest.length;
  if (position < 0) return items;
  rest.splice(position, 0, entry);
  return rest;
}

export function createPromptQueue({ container, navigation, isRunActive, stagedEntries,
  createRecovery, stamp,
  isRunFinishing = () => false, storageWaitKey = () => "", onUpdated = () => {},
  isMessagePresented = () => false,
  isProfileBusy = () => false,
  isRunReviewPending = () => false, isSessionWritable = () => true,
  isSessionRunActive = () => false, modelsStore,
  onRetry, onRemoved, onWithdraw, onChanged = () => {}, onFeedback = () => {} }) {
  const snapshots = new Map();
  const loads = new Map();
  const expanded = new Map();
  const busy = new Set();
  const actionBusy = new Set();
  const edits = new Map();
  // Cache only mounted rows. A receipt or delete should not parse every
  // remaining prompt and rebuild its controls to compare serialized HTML.
  let cards = new WeakMap();
  const transport = createPromptQueueTransport({ createRecovery, stamp });
  function snapshotFor(key, origin = transport.stamp()) {
    const snapshot = snapshots.get(key);
    return snapshot?.origin === origin ? snapshot : undefined;
  }
  function loading(key, origin = transport.stamp()) {
    const load = loads.get(key);
    return load?.origin === origin ? load : undefined;
  }
  function dispatchOwner(key) {
    return snapshotFor(key)?.mode ?? "unknown";
  }
  function feedback(key, origin, error, refresh = false) {
    if (key !== selectedKey() || origin !== transport.stamp() || error?.name === "AbortError" ||
        (refresh && isTransientReadError(error))) return;
    onFeedback(error);
  }
  const unusedImages = createUnusedImageCleanup({
    deleteImage: api.deleteImage, isRunActive: isSessionRunActive,
  });
  const reorder = createQueueReorder({ container,
    snapshot: () => {
      const key = selectedKey(), origin = transport.stamp();
      const paused = snapshotFor(key, origin)?.data.paused;
      return { key, origin, ids: visibleItems(key, origin).filter(item =>
        item.state === "pending" && canChange(item, paused) && !isMessagePresented(item.id)).map(item => item.id) };
    },
    onMove: (id, before, owner) => editQueue(owner.key, "move", id, before, owner.origin),
    onEnd: () => render(),
  });

  function canChange(item, paused = false) {
    return ["pending", "cancelled"].includes(item.state) && (!item.priority || paused) &&
      !item.start_claimed && !item.run_id;
  }

  function visibleItems(key, origin = transport.stamp(), items = snapshotFor(key, origin)?.data.items ?? []) {
    const pending = edits.get(key);
    return pending && pending.origin === origin
      ? pending.operations.reduce(applyQueueEdit, items) : items;
  }

  function editQueue(key, kind, item, before, origin) {
    const row = visibleItems(key).find(entry => entry.id === item);
    if (!key || transport.stamp() !== origin || (kind !== "remove" && !isSessionWritable()) || busy.has(key) ||
        actionBusy.has(key) || !row) return;
    let pending = edits.get(key);
    const start = pending?.origin !== origin;
    if (start) {
      pending = { origin, operations: [], sent: new Map() };
      edits.set(key, pending);
    }
    const edit = { id: newId(), kind, item, before, draft_revision: 0 };
    feedback(key, origin, null);
    pending.operations.push(edit);
    render();
    const meta = snapshotFor(key, origin)?.data;
    // Independent removals commute. A slow acknowledgement must not give the
    // scheduler time to claim another row the user already removed.
    if (kind === "remove" && row.state !== "sending" && meta?.compact_actions && isSessionWritable() &&
        pending.operations.every(operation => operation.kind === "remove")) {
      const body = { ...edit, revision: meta.revision ?? 0 };
      pending.sent.set(edit, transport.action(key, body, { compact: true, origin })
        .then(reply => ({ reply }), error => ({ error })));
    }
    if (start) void commitEdits(key, pending);
  }

  async function commitEdits(key, pending) {
    while (pending.operations.length && transport.stamp() === pending.origin) {
      const edit = pending.operations[0];
      const meta = snapshotFor(key, pending.origin)?.data ?? {};
      const body = { ...edit, revision: meta.revision ?? 0 };
      const removed = edit.kind === "remove" && meta.items?.find(entry => entry.id === edit.item);
      try {
        const compact = meta.compact_actions === true && removed?.state !== "sending" && isSessionWritable();
        const sent = pending.sent.get(edit);
        let reply;
        if (sent) {
          const result = await sent;
          pending.sent.delete(edit);
          if (result.error) throw result.error;
          reply = result.reply;
        } else reply = edit.kind === "remove" && !compact ? await transport.remove(key, edit.item) :
          await transport.action(key, body, { compact, origin: pending.origin });
        if (transport.stamp() !== pending.origin) break;
        pending.operations.shift();
        if (reply.data.action) applyDelta(key, reply.data);
        else update(key, reply);
        if (removed) {
          unusedImages.remember(key, removed.attachments);
          void Promise.resolve(onRemoved?.(key, removed)).catch(error => feedback(key, pending.origin, error, true));
        }
      } catch (error) {
        if (pending.operations[0] === edit) pending.operations.shift();
        if (error?.name !== "AbortError" && transport.stamp() === pending.origin) {
          feedback(key, pending.origin, error);
          await resyncQueue(key);
        }
      }
      render();
    }
    if (edits.get(key) === pending) edits.delete(key);
    render();
  }

  function applyDelta(key, delta) {
    const current = snapshotFor(key)?.data;
    if (!queueDelta(delta) || !Number.isSafeInteger(current?.revision)) {
      void resyncQueue(key);
      return;
    }
    if (current.revision >= delta.revision) return;
    // Never attest to a revision whose predecessors are missing. Applying
    // the last removal alone would also make its delayed predecessor look old.
    const items = current.items;
    const changed = current.revision === delta.previous_revision && items
      ? applyQueueEdit(items, delta.action) : items;
    if (changed === items) {
      void resyncQueue(key);
      return;
    }
    update(key, { data: { ...current,
      items: changed, revision: delta.revision,
      managed: delta.managed, remaining_items: delta.remaining_items, remaining_text_bytes: undefined } }, true);
  }

  async function resyncQueue(key) {
    const origin = transport.stamp();
    try {
      // A read already in flight may predate the command. Join it and then
      // start one fresh read rather than letting it overwrite the receipt.
      await loading(key, origin)?.request.catch(() => {});
      if (transport.stamp() === origin) await load(key, true);
    } catch { /* The next resource refresh can reconcile the confirmed revision. */ }
  }

  async function performAction(key, kind, item = "", before = "", draftRevision = 0,
    revision = snapshotFor(key)?.data.revision ?? 0) {
    const body = { id: newId(), kind, item, before, revision, draft_revision: draftRevision };
    const origin = transport.stamp();
    update(key, await transport.action(key, body));
    void Promise.resolve(onChanged(key)).catch(error => feedback(key, origin, error, true));
  }

  async function runAction(key, operation, origin = transport.stamp()) {
    if (transport.stamp() !== origin || !isSessionWritable() || actionBusy.has(key) || busy.has(key)) return;
    feedback(key, origin, null);
    actionBusy.add(key); render();
    try { await operation(); }
    catch (error) {
      if (transport.stamp() !== origin) return;
      feedback(key, origin, error);
      try { await load(key, true); } catch { /* Retain the original error and saved messages. */ }
    } finally { actionBusy.delete(key); render(); }
  }

  function selectedKey() {
    const { projectId, sessionId } = navigation.get();
    return sessionKey(projectId, sessionId);
  }

  function profileLabel(profile) {
    if (!profile) return null;
    const model = findModel(modelsStore?.get().data?.models ?? [], profile.model_id);
    const permission = {
      "read-only": ["shell.permission.readOnly", uiText("shell.permission.readOnly", {}, "只读")],
      balanced: ["shell.permission.balanced", uiText("shell.permission.balanced", {}, "询问")],
      "full-access": ["shell.permission.fullAccess", uiText("shell.permission.fullAccess", {}, "完全访问")],
    }[profile.permission_profile];
    const reasoning = t(`reasoning.${profile.reasoning_effort}`, {},
      profile.reasoning_effort);
    const permissionText = permission ? t(permission[0], {}, permission[1]) :
      profile.permission_profile;
    return t("queue.profileSnapshot", {
        model: model?.name || profile.model_id, effort: reasoning,
        permission: permissionText,
      }, `已固定：${model?.name || profile.model_id} · ${reasoning} · ${permissionText}`);
  }

  function update(key, response, delta = false) {
    queueResponse(response);
    const data = response.data;
    const origin = transport.stamp();
    const previous = snapshotFor(key, origin);
    if (data.revision !== undefined && previous?.data.revision > data.revision) return;
    // A partial response, failed read, or changed device can never hand
    // dispatch to the page. Native ownership is sticky for this host epoch.
    const prior = previous?.mode ?? "unknown";
    const mode = prior === "native" || data.native_dispatch === true || data.managed === true
      ? "native" : delta ? prior : data.native_dispatch === false ? "legacy" : "unknown";
    snapshots.set(key, { origin, mode, data });
    if (!previous?.data.items.length && data.items.length) expanded.set(key, true);
    render();
    onUpdated();
  }

  async function load(key, force = false, afterCancel = false) {
    if (!key) return;
    const origin = transport.stamp();
    const previous = snapshotFor(key, origin);
    if (!force && previous) return;
    const current = loading(key, origin);
    if (current && !afterCancel) return current.request;
    // Cancellation can change a receipt without advancing the queue revision.
    // Only a read begun after its confirmation may release this load gate.
    const entry = { origin };
    entry.request = (async () => {
      const response = await transport.readQueue(key);
      if (transport.stamp() !== origin) throw new DOMException("Queue target changed", "AbortError");
      if (loads.get(key) !== entry) return;
      const latest = snapshotFor(key, origin);
      const known = latest?.data.revision;
      const received = response.data?.revision;
      if (latest === previous ||
          (Number.isSafeInteger(known) && Number.isSafeInteger(received) && received > known)) {
        update(key, response);
        unusedImages.remember(key, response.data?.discard_images);
      }
    })();
    loads.set(key, entry);
    try { await entry.request; }
    catch (error) {
      if (loads.get(key) === entry && transport.stamp() === origin && previous?.mode === "legacy" &&
          snapshotFor(key, origin) === previous) previous.mode = "unknown";
      throw error;
    }
    finally { if (loads.get(key) === entry) loads.delete(key); }
  }

  async function postItem(projectId, sessionId, text,
    { id = newId(), first = false, priority = false, attachments = [],
      stage = false, profile = null, direct = false, resumeStopped = direct } = {}) {
    const key = sessionKey(projectId, sessionId);
    if (!key || (!text.trim() && !attachments.length)) return null;
    const origin = transport.stamp();
    if (!direct) await load(key);
    const items = snapshotFor(key, origin)?.data.items ?? [];
    if (!direct && !stage && items.length >= MAX_QUEUE_ITEMS && !items.some(item => item.id === id)) return null;
    const body = { id, text: text.trim(), attachments, first, priority, managed: true };
    if (stage) body.stage = true;
    if (resumeStopped) body.resume_stopped = true;
    if (profile) body.profile = profile;
    const keepalive = new TextEncoder().encode(JSON.stringify(body)).length <= 60 * 1024;
    update(key, await transport.post(key, body, { keepalive, origin }));
    return id;
  }

  function render() {
    const key = selectedKey();
    if (reorder?.active()) {
      if (container.dataset.queueKey !== key) reorder.cancel();
      else return;
    }
    const origin = transport.stamp();
    const meta = snapshotFor(key, origin)?.data ?? {};
    const saved = meta.items ?? [];
    const staged = stagedEntries?.() ?? [];
    // Display ownership is independent of durable queue ownership. Retain
    // every item for dispatch/receipts, but never repeat a conversation row.
    const visible = visibleItems(key, origin, saved);
    const route = navigation.get();
    const presented = id => isMessagePresented(id, route);
    const entries = [...visible, ...staged].filter(item => !presented(item.id));
    const pendingCount = entries.filter(item => item.state !== "cancelled").length;
    const head = visible.find(item => item.state !== "cancelled");
    const uncertain = head?.state === "sending";
    // This page still owns the dispatch while exclusive() is running. A
    // persisted sending item without that owner needs review after reload.
    const sendingLocally = uncertain && (busy.has(key) || meta.managed && !meta.paused);
    const acceptedRun = uncertain && Boolean(head?.run_id);
    const claimedRun = uncertain && head?.start_claimed === true;
    const stagedHead = head?.state === "staged";
    const reviewHead = head && presented(head.id) &&
      (meta.paused || uncertain && !sendingLocally || stagedHead && !meta.managed);
    const reviewOnly = reviewHead && !entries.length;
    const focused = container.dataset.queueKey === key &&
      container.contains(document.activeElement) ? document.activeElement : null;
    const previousList = container.dataset.queueKey === key &&
      !container.hidden ? container.querySelector("#prompt-queue-list") : null;
    const scroll = previousList && !previousList.hidden ? {
      top: previousList.scrollTop,
      atBottom: previousList.scrollHeight - previousList.clientHeight -
        previousList.scrollTop <= 8,
    } : null;
    if (scroll && !scroll.atBottom) {
      const viewport = previousList.getBoundingClientRect();
      const previousItems = [...previousList.children];
      const anchorIndex = previousItems.findIndex((item) => {
        const bounds = item.getBoundingClientRect();
        return item.dataset.queueItemId && bounds.bottom > viewport.top + 1 &&
          bounds.top < viewport.bottom - 1;
      });
      if (anchorIndex >= 0) {
        const anchor = previousItems[anchorIndex];
        scroll.anchorId = anchor.dataset.queueItemId;
        scroll.anchorTop = anchor.getBoundingClientRect().top - viewport.top;
        scroll.nextIds = previousItems.slice(anchorIndex + 1)
          .map((item) => item.dataset.queueItemId).filter(Boolean);
      }
    }
    const focusKey = focused?.dataset.queueFocus;
    const imageRef = focused?.dataset.imageRef;
    const focusIndex = Number(focused?.dataset.queueIndex ?? 0);
    if (previousList && (entries.length || reviewOnly)) {
      for (const child of [...container.children]) {
        if (child !== previousList) child.remove();
      }
    } else clear(container);
    container.dataset.queueKey = key;
    container.hidden = !entries.length && !reviewOnly;
    if (container.hidden) {
      if (focused) document.querySelector("#prompt")?.focus({ preventScroll: true });
      return;
    }
    const reviewPending = isRunReviewPending(key);
    const writable = isSessionWritable();
    let open = expanded.get(key) ?? true;
    const toggle = element(reviewOnly ? "span" : "button", {
      className: reviewOnly ? "prompt-queue-waiting" : "prompt-queue-toggle",
      text: reviewOnly ? uiMessage(meta.paused ? "queue.paused" : "queue.reviewRun") :
        pendingCount ? uiMessage("queue.count", { count: pendingCount }) : uiMessage("timeline.stopped"),
      attrs: reviewOnly ? { tabindex: "-1", "data-queue-focus": "toggle" } : {
        type: "button", "aria-expanded": String(open),
        "aria-controls": "prompt-queue-list", "data-queue-focus": "toggle" },
    });
    const active = isRunActive();
    const waitingForRun = !meta.paused && !uncertain && !stagedHead && active;
    const storageWait = active ? storageWaitKey() : "";
    const waitingForProfile = !waitingForRun && isProfileBusy();
    const retry = !writable || waitingForRun || waitingForProfile || !head || reviewPending ||
      sendingLocally ||
      acceptedRun || claimedRun || saved[0]?.hold_for_edit || (meta.managed && !meta.paused) || saved[0]?.state === "editing" ? null : element("button", {
      text: uiMessage(uncertain ? "queue.retryUncertain" : stagedHead
        ? "queue.continueStaged" : "queue.sendNext"),
      attrs: { type: "button", "data-queue-focus": "retry" },
    });
    if (retry) {
      retry.disabled = busy.has(key) || actionBusy.has(key);
      retry.addEventListener("click", async () => {
        if (!isSessionWritable() || busy.has(key) || actionBusy.has(key) || origin !== transport.stamp()) return;
        feedback(key, origin, null);
        actionBusy.add(key);
        render();
        try { await onRetry(); }
        catch (error) { feedback(key, origin, error); }
        finally { actionBusy.delete(key); render(); }
      });
    }
    const header = element("div", { className: "prompt-queue-header" }, [
      toggle, retry ?? element("span", { className: "prompt-queue-waiting",
        text: !head && !pendingCount || reviewOnly && meta.paused ? "" : meta.paused ? uiMessage("queue.paused", {}, "队列已暂停") : uiMessage(!writable ? "queue.restoreToSend" :
          storageWait ? storageWait :
          saved[0]?.priority && !stagedHead ? "submission.steering" :
          entries.length && !reviewHead && saved[0] && isMessagePresented(saved[0].id) ? "queue.waitForRun" : sendingLocally ? "queue.sending" :
          acceptedRun ? "queue.runAccepted" : claimedRun
          ? "queue.runStarting" : reviewPending
          ? "queue.reviewRun" : waitingForProfile ? "queue.waitForProfile" : saved.length
          ? (waitingForRun && isRunFinishing() ? "queue.waitForRelease" : "queue.waitForRun") : stagedStatus(entries[0])) }),
    ]);
    let reviewRemove = null;
    if (reviewHead) {
      const entry = head;
      reviewRemove = element("button", { text: uiMessage("queue.removeNumber", { number: 1 }), attrs: {
        type: "button", "data-queue-focus": "review-remove" } });
      reviewRemove.disabled = !writable || busy.has(key) || actionBusy.has(key) ||
        (!canChange(entry, meta.paused) && !(meta.paused && entry.state === "sending"));
      reviewRemove.addEventListener("click", () => editQueue(key, "remove", entry.id, "", origin));
      header.append(reviewRemove);
    }
    container.insertBefore(header, previousList);
    // A paused admission needs the specific review instructions below.
    // The transport's temporary "refresh later" advice no longer applies.
    const reviewing = uncertain && !sendingLocally && meta.error === "queue_confirmation_pending";
    if (head && meta.paused && meta.error && !reviewing) container.insertBefore(element("p", {
      className: "prompt-queue-warning", text: errorMessage({ code: meta.error }),
    }), previousList);
    if (uncertain && !sendingLocally) container.insertBefore(element("p", {
      className: "prompt-queue-warning",
      text: uiMessage(acceptedRun ? "queue.runAcceptedWarning" : claimedRun
        ? "queue.runStartingWarning" :
        "queue.uncertainWarning"),
    }), previousList);
    const list = previousList ?? element("ol", { className: "prompt-queue-list",
      attrs: { id: "prompt-queue-list" } });
    const nextCards = [];
    const oldCards = new Map([...list.children]
      .filter(card => card.dataset.queueItemId)
      .map(card => [card.dataset.queueItemId, card]));
    list.hidden = !open || !entries.length;
    if (!reviewOnly) toggle.addEventListener("click", () => {
      open = !open;
      expanded.set(key, open);
      toggle.setAttribute("aria-expanded", String(open));
      list.hidden = !open;
    });
    for (const [index, entry] of entries.entries()) {
      const itemAttrs = typeof entry.id === "string" && entry.id
        ? { "data-queue-item-id": entry.id } : {};
      if (entry.staged) {
        nextCards.push(element("li", { attrs: itemAttrs }, [
          element("span", { className: "prompt-queue-index",
            text: String(index + 1) }),
          element("div", { className: "prompt-queue-item-body" }, [
            element("span", { className: "prompt-queue-text",
              text: promptContextSummary(entry.text) || uiMessage("queue.imageMessage"),
              attrs: { title: promptContextText(entry.text) || uiMessage("queue.imageMessage") } }),
            element("span", { className: "prompt-queue-state",
              text: uiMessage(stagedStatus(entry)) }),
          ]),
        ]));
        continue;
      }
      const changeable = canChange(entry, meta.paused);
      const locked = !changeable || !writable || busy.has(key) || actionBusy.has(key);
      const disableRemove = (!changeable && !(meta.paused && entry.state === "sending")) ||
        busy.has(key) || actionBusy.has(key);
      const previous = oldCards.get(entry.id);
      const cached = cards.get(previous);
      if (cached && cached.origin === origin && cached.locked === locked &&
          cached.disableRemove === disableRemove && (cached.entry === entry ||
          (cached.entry.text === entry.text && cached.entry.state === entry.state &&
           cached.entry.priority === entry.priority && cached.entry.run_id === entry.run_id &&
           cached.entry.start_claimed === entry.start_claimed &&
           JSON.stringify(cached.entry.profile) === JSON.stringify(entry.profile) &&
           JSON.stringify(cached.entry.attachments) === JSON.stringify(entry.attachments)))) {
        if (cached.index !== index) {
          const button = cached.remove;
          writeUiText(previous.querySelector(".prompt-queue-index"), String(index + 1));
          writeUiAttribute(button, "aria-label", uiMessage("queue.removeNumber", { number: index + 1 }));
          button.setAttribute("data-queue-index", String(index));
          cached.index = index;
        }
        nextCards.push(previous);
        continue;
      }
      const handle = element("button", { className: "prompt-queue-drag", text: "⠿",
        attrs: { type: "button", "data-queue-drag": "", "data-queue-focus": `${entry.id}:drag`,
          "aria-label": uiMessage("queue.drag", {}, "拖动排序，或按上下方向键调整顺序"),
          title: uiMessage("queue.drag", {}, "拖动排序，或按上下方向键调整顺序") } });
      handle.disabled = locked;
      if (entry.state === "cancelled") handle.disabled = true;
      const remove = element("button", {
        text: uiMessage("queue.remove"),
        attrs: { type: "button", "aria-label": uiMessage("queue.removeNumber", { number: index + 1 }),
          title: uiMessage("queue.remove"),
          "data-queue-focus": entry.id, "data-queue-index": String(index) },
      });
      remove.disabled = disableRemove;
      remove.addEventListener("click", () => editQueue(key, "remove", entry.id, "", origin));
      const body = element("div", { className: "prompt-queue-item-body" }, [
        element("span", { className: "prompt-queue-text",
          text: promptContextSummary(entry.text) || uiMessage("queue.imageMessage"), attrs: {
            title: [promptContextText(entry.text) || t("queue.imageMessage"), profileLabel(entry.profile)].filter(Boolean).join("\n\n") } }),
      ]);
      if (entry.state === "cancelled") body.append(element("span", {
        className: "prompt-queue-state", text: uiMessage("timeline.stopped") }));
      if (entry.attachments?.length) {
        body.append(element("span", { className: "prompt-queue-attachments",
          text: `▧ ${entry.attachments.length}`,
          attrs: { "aria-label": uiMessage("queue.imageMessage") } }));
      }
      const actions = element("div", { className: "prompt-queue-actions" });
      function action(label, fallback, suffix, callback, text = null) {
        const button = element("button", { text: text ?? uiMessage(label, {}, fallback), attrs: {
          type: "button", "aria-label": uiMessage(label, {}, fallback), title: uiMessage(label, {}, fallback),
          "data-queue-focus": `${entry.id}:${suffix}` } });
        button.disabled = locked;
        button.addEventListener("click", () => void runAction(key, callback, origin));
        actions.append(button);
        return button;
      }
      const steer = action("queue.steer", uiMessage("queue.steer", {}, "引导"), "steer", () => performAction(key, "steer", entry.id));
      if (entry.state === "cancelled") steer.hidden = true;
      writeUiAttribute(steer, "title", uiMessage("queue.steerHint", {}, "停止当前执行并优先发送此消息"));
      if (onWithdraw) action("queue.edit", uiMessage("queue.edit", {}, "撤回编辑"), "edit", () =>
        onWithdraw(key, entry, draftRevision => performAction(key, "withdraw", entry.id, "", draftRevision)), "✎");
      writeUiText(remove, "×");
      actions.append(remove);
      nextCards.push(element("li", { attrs: itemAttrs }, [
        handle, element("span", { className: "prompt-queue-index",
          text: String(index + 1) }),
        body,
        actions,
      ]));
      cards.set(nextCards.at(-1), { origin, entry, index, locked, disableRemove, remove });
    }
    // Keep an unchanged card connected while queue polls or siblings change.
    // Replacing it discards the user's text selection, even when scroll is restored.
    const retained = new Set(nextCards);
    for (const old of [...list.children]) {
      if (!retained.has(old)) old.remove();
    }
    for (const [index, card] of nextCards.entries()) {
      if (list.children[index] !== card)
        list.insertBefore(card, list.children[index] ?? null);
    }
    while (list.children.length > nextCards.length) list.lastElementChild.remove();
    if (list.parentElement !== container) container.append(list);
    if (scroll && !list.hidden) {
      list.scrollTop = scroll.atBottom ? list.scrollHeight : scroll.top;
      if (!scroll.atBottom && scroll.anchorId) {
        const items = [...list.children];
        const anchor = items.find((item) =>
          item.dataset.queueItemId === scroll.anchorId);
        if (anchor) list.scrollTop += anchor.getBoundingClientRect().top -
          list.getBoundingClientRect().top - scroll.anchorTop;
        else {
          // The item being read was removed; show the next item from its start.
          const next = scroll.nextIds.map((id) => items.find((item) =>
            item.dataset.queueItemId === id)).find(Boolean);
          if (next) list.scrollTop += next.getBoundingClientRect().top -
            list.getBoundingClientRect().top;
          else list.scrollTop = list.scrollHeight;
        }
      }
    }
    if (focused) {
      const removes = [...list.querySelectorAll("button[data-queue-index]")];
      const target = focusKey === "toggle" ? toggle :
        focusKey === "retry" ? retry ?? toggle :
        focusKey === "review-remove" ? reviewRemove ?? toggle :
        imageRef ? [...list.querySelectorAll("button[data-image-ref]")]
          .find((item) => item.dataset.imageRef === imageRef) :
        [...list.querySelectorAll("button[data-queue-focus]")].find(item => item.dataset.queueFocus === focusKey) ??
          removes[Math.min(focusIndex, removes.length - 1)];
      const restored = target?.disabled ? toggle : target ?? toggle;
      restored.focus({ preventScroll: true });
      if (!list.hidden && list.contains(restored)) {
        const viewport = list.getBoundingClientRect();
        const bounds = restored.getBoundingClientRect();
        if (bounds.top < viewport.top)
          list.scrollTop += bounds.top - viewport.top;
        else if (bounds.bottom > viewport.bottom)
          list.scrollTop += bounds.bottom - viewport.bottom;
      }
    }
  }

  navigation.subscribe(render);
  function invalidateCards() { cards = new WeakMap(); render(); }
  modelsStore?.subscribe(invalidateCards);
  subscribeLocale(invalidateCards);
  return Object.freeze({
    newId,
    stamp: () => transport.stamp(),
    applyDelta(data) {
      const key = selectedKey();
      if (key) applyDelta(key, data);
    },
    usesNativeDispatch(projectId, sessionId) {
      return dispatchOwner(sessionKey(projectId, sessionId)) === "native";
    },
    allowsLegacyDispatch(projectId, sessionId) {
      const key = sessionKey(projectId, sessionId);
      return !loading(key) && dispatchOwner(key) === "legacy";
    },
    prepareAdmission: (projectId, sessionId) => load(sessionKey(projectId, sessionId)),
    async resume(projectId, sessionId) { return performAction(sessionKey(projectId, sessionId), "resume"); },
    async select(projectId, sessionId) {
      const key = sessionKey(projectId, sessionId);
      await load(key, true);
      render();
    },
    async enqueue(projectId, sessionId, text,
      { first = false, priority = false, attachments = [],
        profile = null } = {}) {
      return Boolean(await postItem(projectId, sessionId, text,
        { first, priority, attachments, profile }));
    },
    async stage(projectId, sessionId, submission,
      { first = false } = {}) {
      return postItem(projectId, sessionId, submission.text, {
        id: submission.id, first, priority: submission.interrupt,
        attachments: submission.attachments, stage: true,
        profile: submission.profile,
      });
    },
    async admit(projectId, sessionId, submission, { resumeStopped = true } = {}) {
      return postItem(projectId, sessionId, submission.text, {
        id: submission.id, first: submission.interrupt, priority: submission.interrupt,
        attachments: submission.attachments, profile: submission.profile, direct: true, resumeStopped,
      });
    },
    find(projectId, sessionId, id) {
      return snapshotFor(sessionKey(projectId, sessionId))?.data.items.find((item) =>
        item.id === id) ?? null;
    },
    snapshot(projectId, sessionId) {
      const key = sessionKey(projectId, sessionId);
      const data = snapshotFor(key)?.data;
      return { ...data, items: [...(data?.items ?? [])] };
    },
    capacityFor(projectId, sessionId, text) {
      const queue = snapshotFor(sessionKey(projectId, sessionId))?.data;
      if (queue?.remaining_items === undefined) return null;
      // Older peers also advertise a text budget for their own queue.
      return queue.remaining_items > 0 &&
        (queue.remaining_text_bytes === undefined ||
          queue.remaining_text_bytes >= new TextEncoder().encode(text.trim()).length);
    },
    receipt(projectId, sessionId, id) {
      return transport.readReceipt(sessionKey(projectId, sessionId), id);
    },
    status(projectId, sessionId, id) { return transport.readStatus(sessionKey(projectId, sessionId), id); },
    async cancel(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId), origin = transport.stamp();
      const result = await transport.cancel(key, id);
      // A failed list refresh cannot invalidate an acknowledged stop.
      if (transport.stamp() === origin)
        void load(key, true, true).catch(error => feedback(key, origin, error, true));
      return result;
    },
    async withdraw(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId);
      const item = snapshotFor(key)?.data.items.find(entry => entry.id === id);
      if (!item) return false;
      await onWithdraw(key, item, revision => performAction(key, "withdraw", id, "", revision));
      return true;
    },
    hasStaged(projectId, sessionId) {
      return snapshotFor(sessionKey(projectId, sessionId))?.data.items.some((item) =>
        item.state === "staged") ?? false;
    },
    hasUnsettled(projectId, sessionId) {
      const key = sessionKey(projectId, sessionId);
      return Boolean(key && (loading(key) || busy.has(key) || edits.has(key) ||
        snapshotFor(key)?.data.items.some(item => item.state !== "cancelled")));
    },
    async promote(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId);
      update(key, await transport.promote(key, id));
      return true;
    },
    peek(projectId, sessionId) {
      const key = sessionKey(projectId, sessionId);
      return loading(key) ? null : (snapshotFor(key)?.data.items.find(item => item.state !== "cancelled") ?? null);
    },
    async markSending(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId);
      update(key, await transport.markSending(key, id));
    },
    async retry(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId);
      update(key, await transport.retry(key, id));
    },
    async remove(projectId, sessionId, id) {
      const key = sessionKey(projectId, sessionId);
      update(key, await transport.remove(key, id));
      // Dispatch has transferred any images to the run and its history.
    },
    async exclusive(projectId, sessionId, callback) {
      const key = sessionKey(projectId, sessionId);
      if (!key || busy.has(key)) return false;
      busy.add(key);
      render();
      try { await callback(); return true; }
      finally { busy.delete(key); render(); }
    },
    hasInFlight: () => Boolean(busy.size || actionBusy.size || edits.size || reorder.active()),
    render,
    rememberUnusedImages(projectId, sessionId, ids) {
      unusedImages.remember(sessionKey(projectId, sessionId), ids);
    },
    flushUnusedImages: () => unusedImages.flush(),
  });
}

import { t } from "../../i18n.js";

function owner(key) {
  const [projectId, sessionId] = key.split("/");
  return { projectId, sessionId };
}

function matches(item, submission) {
  return item?.id === submission.id &&
    item.text === submission.text.trim() &&
    (item.state === "cancelled" || item.priority === submission.interrupt) &&
    JSON.stringify(item.attachments ?? []) ===
      JSON.stringify(submission.attachments) &&
    ((!item.profile && !submission.profile) ||
      (item.profile && submission.profile &&
        item.profile.model_id === submission.profile.model_id &&
        item.profile.reasoning_effort === submission.profile.reasoning_effort &&
        item.profile.permission_profile ===
          submission.profile.permission_profile));
}

// Resume any saved draft intents in order. New sends go straight to the
// queue when there is no older intent to recover.
export function createSubmissionController({ draftStore, promptQueue,
  onPersisted, onPromoted, onConsumed, onReview, onRestored, onChange, onBuffered, onBufferChange,
  isWritePaused = () => false }) {
  const pumping = new Set();
  const releasing = new Set();
  const submitting = new Set();
  const buffers = new Map();
  const unacknowledged = new Map();
  const reviewed = new Map();
  const capacityWaits = new Map();

  function capacityFor(key, submission) {
    const { projectId, sessionId } = owner(key);
    return promptQueue.capacityFor?.(projectId, sessionId, submission.text) ?? null;
  }

  function capacityKeys(origin = promptQueue.stamp?.()) {
    for (const [key, stamp] of capacityWaits)
      if (stamp !== origin) capacityWaits.delete(key);
    return [...capacityWaits.keys()];
  }

  async function refreshCapacityWaits(selectedKey) {
    if (isWritePaused()) return;
    const origin = promptQueue.stamp?.();
    await Promise.allSettled(capacityKeys(origin).filter(key => key !== selectedKey)
      .map(async key => {
        if (pumping.has(key)) return;
        const first = draftStore.submissions(key)[0];
        if (first?.state !== "waiting_capacity") { capacityWaits.delete(key); return; }
        const { projectId, sessionId } = owner(key);
        try { await promptQueue.select(projectId, sessionId); }
        catch (error) {
          if (error?.code === "session_not_found" && capacityWaits.get(key) === origin)
            capacityWaits.delete(key);
          return;
        }
        if (promptQueue.stamp?.() === origin && capacityFor(key, first) === true)
          await reconcile(key);
      }));
  }

  function acknowledge(key, submission) {
    if (unacknowledged.get(key)?.id !== submission.id) return;
    unacknowledged.delete(key);
    reviewed.delete(key);
    onPersisted(key, submission);
    onChange(key);
  }

  async function verifyUnacknowledged(key) {
    const submission = unacknowledged.get(key);
    if (!submission) return;
    const { projectId, sessionId } = owner(key);
    let confirmed = matches(promptQueue.find(projectId, sessionId, submission.id), submission);
    if (!confirmed) {
      try { confirmed = Boolean(await promptQueue.receipt(projectId,
        sessionId, submission.id)); }
      catch { /* An unreadable receipt is not proof of acceptance. */ }
    }
    if (!confirmed) return;
    acknowledge(key, submission);
    try { await draftStore.refreshSessionSubmissions(key); }
    catch { /* The next bounded refresh can clear a stale draft conflict. */ }
  }

  function requestReview(key, submission, error) {
    if (reviewed.get(key) === submission.id) return;
    reviewed.set(key, submission.id);
    onReview(key, submission, error);
  }

  async function release(key, submission) {
    releasing.add(key);
    onChange(key);
    try {
      if (await draftStore.removeSessionSubmission(key, submission.id)) {
        reviewed.delete(key);
        return true;
      }
      return false;
    } finally {
      releasing.delete(key);
      onChange(key);
    }
  }

  async function consumeReceipt(key, submission, receipt) {
    if (!receipt || !await release(key, submission)) return false;
    onConsumed?.(key, receipt);
    return true;
  }

  async function pump(key) {
    if (isWritePaused()) return false;
    if (!key || pumping.has(key)) return;
    const origin = promptQueue.stamp?.();
    const canWrite = () => !isWritePaused() && promptQueue.stamp?.() === origin;
    pumping.add(key);
    onChange(key);
    try {
      const { projectId, sessionId } = owner(key);
      if (!await draftStore.refreshSessionSubmissions(key)) return;
      if (!canWrite() || !draftStore.submissions(key).length) return;
      try { await promptQueue.prepareAdmission?.(projectId, sessionId); }
      catch { return; } // No claim was made; a queue read can be retried safely.
      while (canWrite() && draftStore.submissions(key).length) {
        const submission = draftStore.submissions(key)[0];
        const capacity = capacityFor(key, submission);
        if (submission.state === "waiting_capacity") {
          capacityWaits.set(key, origin);
          if (capacity !== true) return;
        } else capacityWaits.delete(key);
        if (promptQueue.hasStaged(projectId, sessionId)) return;
        if (submission.state === "posting" || submission.state === "rejected") {
          requestReview(key, submission);
          return;
        }
        try {
          if (!await draftStore.changeSessionSubmissionState(key,
              submission.id, "posting", capacity !== null ? submission.state : undefined)) {
            // Another tab may have claimed this intent and be staging it now.
            // Queue reconciliation will resolve its outcome; this tab must
            // neither send a second POST nor report a premature failure.
            const current = draftStore.submissions(key).find((item) =>
              item.id === submission.id);
            if (current?.state === "rejected")
              requestReview(key, current);
            return;
          }
        } catch (error) {
          requestReview(key, submission, error);
          return;
        }
        if (!canWrite()) return;
        const posting = { ...submission, state: "posting" };
        let admissionPending = true;
        try {
          // Old saved intents use the same durable admission as a new send.
          // Their existing ID is the deduplication key across application versions.
          if (!await promptQueue.admit(projectId, sessionId, posting, { resumeStopped: false })) {
            requestReview(key, posting);
            return;
          }
          if (!canWrite()) return;
          admissionPending = false;
          const item = promptQueue.find(projectId, sessionId, posting.id);
          if (!item) {
            if (await consumeReceipt(key, posting,
                await promptQueue.receipt(projectId, sessionId, posting.id)))
              continue;
            requestReview(key, posting);
            return;
          }
          if (!matches(item, posting) || !await release(key, posting)) {
            requestReview(key, posting);
            return;
          }
          if (item.state === "staged") return;
          if (item.state !== "cancelled") onPromoted(key, posting);
        } catch (error) {
          if (["queue_item_consumed", "queue_state_conflict", "queue_run_conflict"].includes(error?.code)) {
            try {
              if (await consumeReceipt(key, posting,
                  await promptQueue.receipt(projectId, sessionId,
                    posting.id))) continue;
            } catch { /* Keep the original admission error for review. */ }
          }
          if (!canWrite()) return;
          // Only a confirmed capacity rejection allows automatic replay.
          const queueFull = error?.status === 422 && error?.code === "queue_full";
          const documentTooLarge = error?.status === 413 &&
            ["body_too_large", "input_document_too_large"].includes(error?.code);
          if (admissionPending && (queueFull || documentTooLarge)) {
            const state = queueFull && capacityFor(key, posting) !== null ? "waiting_capacity" : "rejected";
            let saved = false;
            try { saved = await draftStore.changeSessionSubmissionState(key,
              posting.id, state); }
            catch { /* Keep the original admission error for review. */ }
            if (!canWrite()) return;
            if (saved) {
              if (state === "waiting_capacity") capacityWaits.set(key, origin);
              else requestReview(key, { ...posting, state }, error);
              return;
            }
          }
          requestReview(key, posting, error);
          return;
        }
      }
      if (canWrite()) capacityWaits.delete(key);
    } finally {
      pumping.delete(key);
      onChange(key);
    }
  }

  async function reconcile(key) {
    if (isWritePaused()) return false;
    if (!key || pumping.has(key)) return false;
    const origin = promptQueue.stamp?.();
    const canReconcile = () => !isWritePaused() && !pumping.has(key) &&
      promptQueue.stamp?.() === origin;
    if (!await draftStore.ensureLoaded(key)) return false;
    if (!await draftStore.refreshSessionSubmissions(key)) return false;
    if (!canReconcile()) return false;
    await verifyUnacknowledged(key);
    if (!canReconcile()) return false;
    onChange(key);
    const first = draftStore.submissions(key)[0];
    if (first?.state !== "waiting_capacity") capacityWaits.delete(key);
    if (!first) return true;
    const { projectId, sessionId } = owner(key);
    const item = promptQueue.find(projectId, sessionId, first.id);
    if (item) {
      if (!matches(item, first) || !await release(key, first)) {
        requestReview(key, first);
        return false;
      }
      // A surviving staged item needs a deliberate continue after a reload.
      // A pending/sending item already has its place in the queue.
      if (item.state !== "staged") void pump(key);
      return true;
    }
    if (first.state === "waiting_capacity") {
      capacityWaits.set(key, origin);
      onChange(key);
      if (capacityFor(key, first) !== true) return true;
    }
    try {
      const receipt = await promptQueue.receipt(projectId, sessionId, first.id);
      if (!canReconcile()) return false;
      if (await consumeReceipt(key, first, receipt)) {
        void pump(key);
        return true;
      }
    } catch (error) {
      if (!canReconcile()) return false;
      if (first.state === "waiting_capacity") return true;
      requestReview(key, first, error);
      return false;
    }
    if (first.state === "posting" || first.state === "rejected") {
      requestReview(key, first);
      return false;
    }
    if (!promptQueue.hasStaged(projectId, sessionId)) void pump(key);
    return true;
  }

  function buffered(key) {
    const buffer = buffers.get(key);
    return buffer && buffer.origin === promptQueue.stamp?.() ? [...buffer.items] : [];
  }

  // Release the text editor synchronously but keep exactly one outstanding
  // admission per session. A lost receipt must never let a later send pass it.
  async function bufferSend(key, submission) {
    const origin = promptQueue.stamp?.();
    const buffer = buffers.get(key) ?? { origin, items: [], tail: null };
    if (buffer.origin !== origin || buffer.items.length >= 32 || buffer.blocked)
      throw new Error(t("composer.submissionBusy"));
    const previous = buffer.tail;
    submitting.add(key);
    buffers.set(key, buffer);
    buffer.items.push(submission);
    let release;
    buffer.tail = new Promise(resolve => { release = resolve; });
    let accepted = false;
    try {
      onBuffered(key, submission);
      onBufferChange?.(key);
      if (previous) await previous;
      if (buffer.blocked || promptQueue.stamp?.() !== origin || isWritePaused())
        throw Object.assign(new Error(t("composer.notQueued")), { notQueued: true });
      accepted = await admit(key, submission);
      if (!accepted && !unacknowledged.has(key))
        throw Object.assign(new Error(t("composer.submissionUncertain")), { deliveryUnknown: true });
      return accepted;
    } finally {
      if (!accepted) buffer.blocked = true;
      buffer.items.splice(buffer.items.indexOf(submission), 1);
      if (!buffer.items.length) {
        buffers.delete(key);
        submitting.delete(key);
      }
      release();
      onBufferChange?.(key);
    }
  }

  async function submit(key, text, attachments, interrupt, profile = null, submissionId, rapid = false) {
    if (isWritePaused()) {
      if (rapid) throw new Error(t("composer.submissionBusy"));
      return false;
    }
    const quick = rapid && onBuffered && !interrupt && !attachments.length &&
      key && !draftStore.submissions(key).length;
    if (!key || releasing.has(key) || (submitting.has(key) && !(quick && buffers.has(key))) ||
        unacknowledged.has(key))
      throw new Error(t("composer.submissionBusy"));
    const submission = { id: submissionId || promptQueue.newId(), text,
      attachments: [...attachments], interrupt, state: "prepared",
      ...(profile ? { profile: { ...profile } } : {}) };
    if (quick) return bufferSend(key, { ...submission, rapid: true });
    submitting.add(key);
    try {
      if (draftStore.submissions(key).length) {
        await pump(key);
        if (draftStore.submissions(key).length) throw new Error(t("composer.submissionBusy"));
      }
      return await admit(key, submission);
    } finally {
      submitting.delete(key);
    }
  }

  async function admit(key, submission) {
    const { projectId, sessionId } = owner(key);
    const origin = promptQueue.stamp?.();
    try {
      await promptQueue.admit(projectId, sessionId, submission);
    } catch (error) {
      if (promptQueue.stamp?.() !== origin) return false;
      const retryable = !error?.status || error.status >= 500 ||
        error.code === "queue_item_consumed" || error.code === "remote_result_unconfirmed";
      if (!retryable) {
        unacknowledged.delete(key);
        reviewed.delete(key);
        throw error;
      }
      if (error.queueAdmissionUncertain) {
        // The transport already used its confirmation budget for this ID.
        unacknowledged.set(key, submission);
        requestReview(key, submission, error);
        return false;
      }
      let receipt = null;
      try {
        await promptQueue.select(projectId, sessionId);
        if (promptQueue.stamp?.() === origin &&
            !matches(promptQueue.find(projectId, sessionId, submission.id), submission))
          receipt = await promptQueue.receipt(projectId, sessionId, submission.id);
      } catch { /* Retain the exact ID when the queue cannot confirm delivery. */ }
      if (promptQueue.stamp?.() !== origin) return false;
      if (!receipt && !matches(promptQueue.find(projectId, sessionId, submission.id), submission)) {
        unacknowledged.set(key, submission);
        requestReview(key, submission, error);
        return false;
      }
      if (receipt) onConsumed?.(key, receipt);
    }
    if (promptQueue.stamp?.() !== origin) return false;
    unacknowledged.delete(key);
    reviewed.delete(key);
    onPersisted(key, submission);
    onPromoted(key, submission);
    return true;
  }

  async function review(key) {
    if (isWritePaused()) return false;
    if (!key || pumping.has(key) || releasing.has(key) || submitting.has(key)) return false;
    const pending = unacknowledged.get(key);
    if (pending) {
      submitting.add(key);
      reviewed.delete(key);
      try { return await admit(key, pending); }
      finally { submitting.delete(key); }
    }
    const first = draftStore.submissions(key)[0];
    if (!first) return true;
    reviewed.delete(key);
    const { projectId, sessionId } = owner(key);
    await promptQueue.select(projectId, sessionId);
    if (promptQueue.find(projectId, sessionId, first.id))
      return reconcile(key);
    try {
      if (await consumeReceipt(key, first,
          await promptQueue.receipt(projectId, sessionId, first.id))) {
        void pump(key);
        return true;
      }
    } catch (error) {
      requestReview(key, first, error);
      return false;
    }
    if (first.state !== "posting" && first.state !== "rejected") {
      void pump(key);
      return true;
    }
    if (draftStore.submissions(key).length > 1) {
      // The user has checked the trace and explicitly retries the same ID.
      if (!await draftStore.changeSessionSubmissionState(key,
          first.id, "prepared")) return false;
      void pump(key);
      return true;
    }
    if (!await release(key, first)) return false;
    if (unacknowledged.get(key)?.id === first.id)
      unacknowledged.delete(key);
    const restored = draftStore.restoreUnsent(key, first.text,
      first.attachments);
    onRestored(key, restored);
    return true;
  }

  return Object.freeze({
    submit, buffered, pump, reconcile, review, refreshCapacityWaits,
    needsReview: key => unacknowledged.has(key),
    hasCapacityWaits: () => capacityKeys().length > 0,
    hasInFlight: () => Boolean(pumping.size || releasing.size || submitting.size),
    isBusy(key) { return pumping.has(key) || buffers.has(key); },
    isSettling(key) { return submitting.has(key) || pumping.has(key) || releasing.has(key); },
    isReleasing(key) { return releasing.has(key); },
  });
}

// Background read failures do not prove that a run failed or needs recovery.
// Keep mutation uncertainty and permanent access failures visible separately.
export const SESSION_RECOVERY_REQUEST_MS = 30_000;

export function isTransientReadError(error) {
  return ["network_error", "remote_offline", "remote_timeout", "target_changing", "session_runtime_busy"].includes(error?.code) ||
    [408, 425, 429, 500, 502, 503, 504].includes(error?.status);
}

export function conversationContinuing(queue, runs, projectId, sessionId) {
  if (!sessionId) return false;
  return Boolean(runs?.some(run => run && run.project_id === projectId &&
    run.session_id === sessionId && !run.terminal) || queue?.managed === true &&
    !queue.paused && ["pending", "sending"].includes(queue.items?.[0]?.state));
}

export function needsRecoveryCard(state, projectId, sessionId, continuing = false) {
  if (!sessionId || continuing) return false;
  const data = state?.data;
  if (data?.session_id && (data.project_id !== projectId || data.session_id !== sessionId)) return false;
  if (state?.status === "ready" && data?.resume_required && !data.continue_pending &&
      !data.unavailable && data.project_id === projectId && data.session_id === sessionId) {
    return !!data.recovery_action && data.recovery_action !== "none" &&
      (!data.user_stopped || data.items?.some(item => !item.automatic_retry_safe));
  }
  return state?.status === "error" && !isTransientReadError(state.error);
}

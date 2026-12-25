function sessionKey(data) {
  return JSON.stringify([data?.project_id ?? "", data?.session_id ?? ""]);
}

function bindingKey(data) {
  return JSON.stringify([data?.project_id ?? "", data?.session_id ?? "",
    data?.turn_run_id ?? "", data?.history_epoch ?? "", data?.recovery_token ?? ""]);
}

export function defaultRecoveryAction(item) {
  if (item?.tool_available === true && item.result_saved === true) return "restore";
  return item?.tool_available === true && item.automatic_retry_safe === true
    ? "retry" : "record_uncertain";
}

export function recoveryMatchesWorkspace(data, route) {
  return Boolean(data?.project_id && data?.session_id && route?.view === "workspace" &&
    data.project_id === route.projectId && data.session_id === route.sessionId);
}

// Each continuation belongs to one snapshot. Recompute the plan from the latest
// descriptors and never replay a write with unknown effects.
export function createRecoveryDecisions() {
  let binding = "";
  let current = null;
  const flights = new Map();
  const submittedBindings = new Map();
  const submittedInspections = new Map();
  const isCurrent = (data) => bindingKey(data) === binding;
  const isBusy = (data) => flights.has(sessionKey(data));
  const isSubmitted = (data) => submittedBindings.get(sessionKey(data)) === bindingKey(data);
  const ready = (data) => isCurrent(data) && !isSubmitted(data) && !!current?.resume_required && !current.unavailable;
  function select(data) {
    const next = bindingKey(data);
    const key = sessionKey(data);
    const inspection = submittedInspections.get(key);
    const refreshed = submittedBindings.get(key) === next &&
      Number.isSafeInteger(inspection) && Number.isSafeInteger(data?.inspection_id) &&
      data.inspection_id > inspection;
    if (refreshed) {
      submittedBindings.delete(key);
      submittedInspections.delete(key);
    }
    binding = next;
    current = data;
  }
  return Object.freeze({
    select, isCurrent, isBusy, isSubmitted, ready,
    begin(data) {
      if (!ready(data) || isBusy(data)) return null;
      const choices = new Map((current.items ?? []).map(item =>
        [String(item.tool_call_id), defaultRecoveryAction(item)]));
      const operation = Object.freeze({ data: current, binding, session: sessionKey(current), choices });
      flights.set(operation.session, operation);
      return operation;
    },
    finish(operation, accepted) {
      if (flights.get(operation?.session) !== operation) return false;
      flights.delete(operation.session);
      if (accepted) {
        // Keep a confirmed request locked even if refreshing its status fails
        // or the user leaves this session and returns to an older snapshot.
        submittedBindings.set(operation.session, operation.binding);
        submittedInspections.set(operation.session, operation.data.inspection_id);
      }
      return true;
    },
  });
}

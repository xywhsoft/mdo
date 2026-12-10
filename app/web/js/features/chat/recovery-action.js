import { t as uiErrorText } from "../../i18n.js";
import { ApiError, api, currentPageWriteToken } from "../../api/client.js";
import { isTransientReadError, SESSION_RECOVERY_REQUEST_MS } from "../../api/read-recovery.js";
import { createRequestRecovery, clientActionId } from "../../api/request-recovery.js";
import { targetState } from "../../api/target.js";
import { resumeRecovery } from "../../state/recovery.js";

const uncertain = error => isTransientReadError(error) ||
  ["invalid_response", "remote_result_unconfirmed", "run_result_unavailable",
    "recovery_result_unavailable"].includes(error?.code);
const stamp = () => JSON.stringify([targetState().selected, targetState().runtimeChanged,
  currentPageWriteToken()]);
const pending = () => new ApiError(uiErrorText("error.detail.recoveryAcknowledgementIsPending", {}, "Recovery acknowledgement is pending"), {
  code: "recovery_confirmation_pending", status: 425,
});
function resumed(run, owner, id, profile) {
  return run?.resume === true && run.client_resume_id === id &&
    run.project_id === owner.project_id && run.session_id === owner.session_id &&
    (!profile || (run.model_id === profile.model_id && run.reasoning_effort === profile.reasoning_effort)) &&
    typeof run.id === "string" && /^[A-Za-z0-9_-][A-Za-z0-9._-]*$/.test(run.id) &&
    typeof run.terminal === "boolean";
}
// Only an exact run acknowledgement can confirm a possibly accepted resume.
export async function runRecoveryAction({ data, choices, expectedProfile,
  id = clientActionId(), submitResume = resumeRecovery,
  inspectRuns = options => api.get("/runs", options),
  epoch = stamp, token = currentPageWriteToken(), recoveryOptions } = {}) {
  const recovery = createRequestRecovery(recoveryOptions), original = epoch();
  let submitted = false, confirming = false;
  function assertOwner() {
    recovery.assertActive();
    if (epoch() !== original) throw new DOMException("Recovery target changed", "AbortError");
  }
  function verifyEpoch(reply) {
    assertOwner();
    if (token && reply?.writeToken !== token)
      throw new ApiError(uiErrorText("error.detail.recoveryServiceRestarted", {}, "Recovery service restarted"), { code: "write_token_conflict" });
  }
  try {
    try {
      const result = await recovery.request(signal => {
        assertOwner(); submitted = true;
        return submitResume(data, choices, { clientResumeId: id, signal, expectedProfile });
      }, { retry: false, attemptMs: recoveryOptions?.requestMs ?? SESSION_RECOVERY_REQUEST_MS });
      assertOwner();
      if (resumed(result, data, id, expectedProfile)) return result;
      throw new ApiError(uiErrorText("error.detail.invalidRecoveryAcknowledgement", {}, "Invalid recovery acknowledgement"), { code: "invalid_response" });
    } catch (error) {
      if (error?.name === "AbortError" || !uncertain(error) ||
          ["run_limit_reached", "recovery_state_conflict", "session_runtime_busy"].includes(error?.code)) throw error;
      confirming = true;
    }
    return await recovery.request(async signal => {
      assertOwner();
      let reply;
      try { reply = await inspectRuns({ signal }); }
      catch (error) { if (error?.code === "invalid_response") throw pending(); throw error; }
      verifyEpoch(reply);
      const run = reply?.data?.items?.find(item => resumed(item, data, id, expectedProfile));
      if (run) return run;
      throw pending();
    });
  } catch (error) {
    // Preserve definite rejections. After a possibly accepted write, an
    // exhausted confirmation gets one accurate final message, never a replay.
    if (confirming && (uncertain(error) || error?.code === "recovery_confirmation_pending")) {
      const final = new ApiError(uiErrorText("error.detail.recoveryActionAcknowledgementCouldNotBeConfirmed", {}, "Recovery action acknowledgement could not be confirmed"), {
        code: "recovery_resume_unconfirmed",
      });
      final.cause = error; final.recoveryActionUncertain = true; throw final;
    }
    if (confirming || (submitted && error?.name === "AbortError")) error.recoveryActionUncertain = true;
    throw error;
  } finally { recovery.dispose(); }
}

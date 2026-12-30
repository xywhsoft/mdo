#include "../../include/mdo/recovery.h"

static void MdoTurnDisposition(MdoTurnRecovery* Turn, cstr State, cstr Action, cstr Reason)
{
    snprintf(Turn->State, sizeof(Turn->State), "%s", State);
    snprintf(Turn->Action, sizeof(Turn->Action), "%s", Action);
    snprintf(Turn->Reason, sizeof(Turn->Reason), "%s", Reason);
    Turn->RetryAt = 0u;
}

/* The durable tail wins over the last HTTP response. Never replay an
 * unconfirmed operation on the strength of its transport status. */
static void MdoTurnDecide(MdoTurnRecovery* Turn, xwork_run_state State,
    const xwork_error* Error, bool Stopped, bool Known, bool Required, cstr SummaryReason)
{
    if (State == XWORK_RUN_SUCCEEDED || (Known && !Required)) {
        if (State == XWORK_RUN_SUCCEEDED)
            MdoTurnDisposition(Turn, "completed", "none", "none");
        else MdoTurnDisposition(Turn, "closed", "refresh", "no_pending_input");
        return;
    }
    if (Stopped || State == XWORK_RUN_CANCELLED || Error->eCode == XWORK_ERROR_CANCELLED) {
        MdoTurnDisposition(Turn, "paused", "continue", Stopped ? "user_stopped" : "cancelled");
        return;
    }
    if (!Known || Error->eCode == XWORK_ERROR_RECOVERY_REQUIRED) {
        MdoTurnDisposition(Turn, "review", "reconcile", "outcome_unknown");
        return;
    }
    if (State == XWORK_RUN_TIMED_OUT || Error->eCode == XWORK_ERROR_TIMEOUT) {
        bool StreamTimeout=Error->tModelError.eCode==XLLM_ERROR_TIMEOUT &&
            (Error->tModelError.tDiagnostics.bModelDataDelivered || xworkModelIdleStream(&Error->tModelError));
        MdoTurnDisposition(Turn, "paused", "continue", StreamTimeout ? "stream_timeout" : "deadline");
        return;
    }
    if (!strcmp(Error->tModelError.sProviderCode, "partial_length")) {
        MdoTurnDisposition(Turn, "paused", "continue_text", "output_limit");
        return;
    }
    if (!strcmp(Error->tModelError.sProviderCode, "content_filter")) {
        MdoTurnDisposition(Turn, "review", "review_filter", "content_filter");
        return;
    }
    if (!strcmp(Error->tModelError.sProviderCode, "mdo_task_call_limit")) {
        MdoTurnDisposition(Turn, "paused", "extend_budget", "mdo_task_call_limit");
        return;
    }
    if (!strcmp(Error->tModelError.sProviderCode, "mdo_task_token_limit")) {
        MdoTurnDisposition(Turn, "paused", "extend_tokens", "mdo_task_token_limit");
        return;
    }
    if (Error->eCode == XWORK_ERROR_LIMIT || Error->eCode == XWORK_ERROR_LOOP_GUARD) {
        if (Error->eCode == XWORK_ERROR_LOOP_GUARD)
            MdoTurnDisposition(Turn, "paused", "revise_plan", "no_progress");
        else MdoTurnDisposition(Turn, "paused", "review_limit", "limit");
        return;
    }
    if (Error->eCode == XWORK_ERROR_CONTEXT) {
        MdoTurnDisposition(Turn, "waiting", "repair_context", "context");
        return;
    }
    if (Error->eCode == XWORK_ERROR_IO || Error->eCode == XWORK_ERROR_OUT_OF_MEMORY) {
        MdoTurnDisposition(Turn, "waiting", "check_storage",
            Error->eCode == XWORK_ERROR_IO ? "storage" : "resource");
        return;
    }
    if (Error->eCode == XWORK_ERROR_MODEL) {
        cstr Kind = MdoModelErrorKind(&Error->tModelError);
        uint32 Used=MdoTurnStreamStreak(Turn);
        cstr Reason=SummaryReason ? SummaryReason : MdoModelStreamReason(Error->tModelError.eCode,&Error->tModelError.tDiagnostics,Used);
        if (xworkModelHeaderEof(&Error->tModelError)) {
            uint32 Limit=MdoStreamRetryLimit();
            if (!MdoRegenerateOnHeaderEof()) Reason="header_eof_disabled";
            else if (Used>=Limit) Reason=Limit ? "stream_exhausted" : "stream_disabled";
        }
        if (!strcmp(Kind,"service_unavailable") && xworkModelToolDraftFault(&Error->tModelError)) {
            uint32 Limit=MdoStreamRetryLimit();
            if (Used>=Limit) {
                MdoTurnDisposition(Turn,"waiting","retry_model",Limit ? "stream_exhausted" : "stream_disabled");
                return;
            }
        }
        if (Reason && (!strcmp(Kind,"network") || !strcmp(Kind,"invalid_response"))) {
            MdoTurnDisposition(Turn,"waiting","retry_model",Reason);
            return;
        }
        cstr Action = MdoModelRecoveryAction(Kind);
        MdoTurnDisposition(Turn, !strcmp(Action, "check_request") ? "review" : "waiting",
            Action, !strncmp(Kind, "waiting_", 8) ? "model" : Kind);
        return;
    }
    MdoTurnDisposition(Turn, "review", "reconcile", xworkErrorCodeName(Error->eCode));
}

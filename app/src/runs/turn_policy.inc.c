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
    const xwork_error* Error, bool Stopped, bool Known, bool Required)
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
        MdoTurnDisposition(Turn, "paused", "continue", "deadline");
        return;
    }
    if (Error->eCode == XWORK_ERROR_LIMIT || Error->eCode == XWORK_ERROR_LOOP_GUARD) {
        if (!strcmp(Error->tModelError.sProviderCode, "mdo_task_call_limit"))
            MdoTurnDisposition(Turn, "paused", "extend_budget", "mdo_task_call_limit");
        else if (Error->eCode == XWORK_ERROR_LOOP_GUARD)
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
        if (!strcmp(Kind, "request_pending"))
            MdoTurnDisposition(Turn, "review", "check_request", Kind);
        else if (!strcmp(Kind, "insufficient_balance") || !strcmp(Kind, "quota_exceeded") ||
                 !strcmp(Kind, "daily_token_limit") || !strcmp(Kind, "daily_spending_limit") ||
                 !strcmp(Kind, "membership_required"))
            MdoTurnDisposition(Turn, "waiting", "check_allowance", Kind);
        else if (!strcmp(Kind, "account_restricted") || !strcmp(Kind, "permission_denied") ||
                 !strcmp(Kind, "authentication_failed") || !strcmp(Kind, "login_required"))
            MdoTurnDisposition(Turn, "waiting", "check_account", Kind);
        else if (!strcmp(Kind, "context_limit") || !strcmp(Kind, "request_too_large"))
            MdoTurnDisposition(Turn, "waiting", "repair_context", Kind);
        else if (!strcmp(Kind, "network") || !strcmp(Kind, "timeout") ||
                 !strcmp(Kind, "service_unavailable") || !strcmp(Kind, "service_configuration") ||
                 !strcmp(Kind, "rate_limited") || !strcmp(Kind, "upstream_rate_limited"))
            MdoTurnDisposition(Turn, "waiting", "retry_model", Kind);
        else MdoTurnDisposition(Turn, "waiting", "check_model",
            !strncmp(Kind, "waiting_", 8) ? "model" : Kind);
        return;
    }
    MdoTurnDisposition(Turn, "review", "reconcile", xworkErrorCodeName(Error->eCode));
}

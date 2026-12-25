#include "../../include/mdo/time.h"
#include "../../include/mdo/recovery.h"
static bool MdoModelsCode(const xllm_error* Error, const char* Code)
{
    return Error && (strcmp(Error->sProviderCode, Code) == 0 ||
        strcmp(Error->sProviderType, Code) == 0);
}

static const struct {
    const char* Kind;
    const char* Message;
} MdoModelsProfileErrors[] = {
    { "profile_login_pending", "Restoring account login and loading online models. Please wait before continuing." },
    { "profile_login_required", "Sign in to use the selected online model, or choose another model." },
    { "profile_login_unavailable", "The online model list could not be loaded. Check the connection and retry account refresh." },
    { "profile_image_unsupported", "The selected model cannot view images in this conversation. Choose a model with image input to continue." },
    { "profile_model_missing", "The selected model is no longer in the model list. Refresh the list or choose another model." },
    { "profile_local_model_stopped", "The local model is stopped or restarting. Start it from Settings > Local models, then retry." },
    { "profile_protocol_unsupported", "The selected model does not support this API protocol. Check the model protocol or choose another model." },
    { "profile_reasoning_unsupported", "The selected model does not support this reasoning level. Choose a supported level." },
    { "profile_output_limit", "The configured output limit exceeds this model's limit. Lower the output limit in the Agent or model settings." },
    { "profile_context_limit", "The Agent's context or input limit exceeds this model's limit. Adjust the Agent limits or choose a model with a larger context window." },
    { "profile_credential_unavailable", "The configured model credential is unavailable locally. Check the provider key or its secret reference in model settings." },
    { "profile_proxy_unavailable", "The configured proxy credential is unavailable locally. Check the proxy settings and its secret reference." },
    { "profile_headers_invalid", "Check the HTTP header templates, credential references and authentication mode in model settings." },
    { "profile_proxy_invalid", "The selected proxy configuration is invalid. Check the model, provider or global proxy settings." },
    { "profile_system_proxy_unavailable", "System proxy resolution failed. Check the system network proxy or PAC settings, or select a manual proxy. The request was not silently switched to a direct connection." },
    { "profile_ca_unavailable", "The configured CA certificate could not be loaded. Check the certificate file in network settings." },
    { "profile_endpoint_invalid", "The configured model endpoint is invalid. Check the provider API address in model settings." },
};

void MdoModelProfileErrorInit(xllm_error* Error, const char* Kind,
    const char* Diagnostic)
{
    if (!Error) return;
    xllmErrorInit(Error);
    Error->eCode = XLLM_ERROR_INVALID_ARGUMENT;
    snprintf(Error->sProviderCode, sizeof(Error->sProviderCode), "%s", Kind ? Kind : "");
    snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", Diagnostic ? Diagnostic : "");
}

static size_t MdoModelsProfileErrorIndex(const xllm_error* Error)
{
    size_t i;
    /* xwork's error events retain the code, HTTP status and model error enum.
     * Reserved local codes must survive that replay without an ABI change;
     * actual HTTP responses and resource/cancellation failures keep theirs. */
    if (Error && Error->iHttpStatus == 0 &&
        (Error->eCode == XLLM_ERROR_INVALID_ARGUMENT || Error->eCode == XLLM_ERROR_AUTH))
        for (i = 0u; i < sizeof(MdoModelsProfileErrors) /
                sizeof(MdoModelsProfileErrors[0]); ++i)
            if (!strcmp(Error->sProviderCode, MdoModelsProfileErrors[i].Kind))
                return i;
    return SIZE_MAX;
}

/* Stable product classifications; provider prose is not a user-facing API.
 * Specific business codes take precedence over ambiguous HTTP statuses. */
const char* MdoModelErrorKind(const xllm_error* Error)
{
    if (!Error || Error->eCode == XLLM_ERROR_NONE) return "unknown";
    /* Scope termination supersedes the last failed transport response. */
    if (Error->eCode == XLLM_ERROR_CANCELLED) return "cancelled";
    if (Error->eCode == XLLM_ERROR_TIMEOUT) return "timeout";
    if (Error->eCode == XLLM_ERROR_OUTPUT_LIMIT) return "output_limit";
    if (MdoModelsCode(Error, "repeated_output")) return "repeated_output";
    if (MdoModelsCode(Error, "empty_response")) return "empty_response";
    if (MdoModelsCode(Error, "content_filter")) return "content_filter";
    if (MdoModelsCode(Error, "partial_length")) return "partial_length";
    if (MdoModelsCode(Error, "context_limit") || MdoModelsCode(Error, "model_context_window_exceeded"))
        return "context_limit";
    if (MdoModelsCode(Error, "tool_arguments_conflict") || MdoModelsCode(Error, "unfinished_provider_item") ||
        MdoModelsCode(Error, "unfinished_tool_call")) return "unsafe_tool_response";
    if (MdoModelsCode(Error, "mdo_retry_storage")) return "mdo_retry_storage";
    if (MdoModelsCode(Error, "mdo_task_token_limit")) return "mdo_task_token_limit";
    if(!strncmp(Error->sProviderCode,"waiting_",8))return Error->sProviderCode;
    size_t Profile = MdoModelsProfileErrorIndex(Error);
    if (Profile != SIZE_MAX) return MdoModelsProfileErrors[Profile].Kind;
    if (MdoModelsCode(Error, "upstream_quota_exceeded")) return "service_quota_exceeded";
    if (MdoModelsCode(Error, "upstream_configuration_error")) return "service_configuration";
    if (MdoModelsCode(Error, "concurrency_limit")) return "concurrency_limit";
    if (MdoModelsCode(Error, "rate_limit_exceeded")) return "upstream_rate_limited";
    if (MdoModelsCode(Error, "daily_token_limit")) return "daily_token_limit";
    if (MdoModelsCode(Error, "daily_spending_limit")) return "daily_spending_limit";
    if (MdoModelsCode(Error, "minute_request_limit")) return "minute_request_limit";
    if (MdoModelsCode(Error, "daily_request_limit")) return "daily_request_limit";
    if (MdoModelsCode(Error, "global_daily_request_limit")) return "global_daily_request_limit";
    if (MdoModelsCode(Error, "insufficient_balance")) return "insufficient_balance";
    if (MdoModelsCode(Error, "insufficient_quota") ||
        MdoModelsCode(Error, "quota_exceeded")) return "quota_exceeded";
    if (MdoModelsCode(Error, "membership_required")) return "membership_required";
    if (MdoModelsCode(Error, "login_required")) return "login_required";
    if (MdoModelsCode(Error, "request_already_exists")) return "request_pending";
    if (MdoModelsCode(Error, "price_changed")) return "model_changed";
    if (MdoModelsCode(Error, "1313")) return "account_restricted";
    if (xllmErrorIsContextLimit(Error)) return "context_limit";
    if (MdoModelsCode(Error,"request_too_large")) return "request_too_large";
    if (MdoModelsCode(Error, "model_unavailable") ||
        Error->eCode == XLLM_ERROR_MODEL_NOT_FOUND || Error->iHttpStatus == 404)
        return "model_unavailable";
    /* xllm uses its auth error for any HTTP 403, including unstructured
     * refusals from intermediaries. Require a credential diagnosis. */
    if (Error->iHttpStatus == 403)
        return MdoModelsCode(Error, "invalid_api_key") || MdoModelsCode(Error, "invalid_token") ||
            MdoModelsCode(Error, "authentication_error") ? "authentication_failed" : "permission_denied";
    if (Error->eCode == XLLM_ERROR_AUTH || Error->iHttpStatus == 401)
        return "authentication_failed";
    if (Error->iHttpStatus == 402) return "insufficient_balance";
    if (Error->iHttpStatus == 413) return "request_too_large";
    if (Error->iHttpStatus == 415) return "unsupported_media_type";
    if (Error->eCode == XLLM_ERROR_RATE_LIMIT || Error->iHttpStatus == 429)
        return "rate_limited";
    if (Error->iHttpStatus == 408 ||
        Error->iHttpStatus == 504) return "timeout";
    if (Error->eCode == XLLM_ERROR_NETWORK &&
        Error->tCause.eDomain != XLLM_ERROR_DOMAIN_RESOURCE) return "network";
    if (Error->iHttpStatus >= 500 && Error->iHttpStatus <= 599)
        return "service_unavailable";
    /* A provider may signal overload inside a successful HTTP event stream.
     * Keep typed business errors and HTTP rejections authoritative. */
    if (Error->eCode == XLLM_ERROR_UPSTREAM &&
        (!Error->iHttpStatus || (Error->iHttpStatus >= 200 && Error->iHttpStatus < 300))) {
        if (MdoModelsCode(Error, "rate_limit_error")) return "upstream_rate_limited";
        if (MdoModelsCode(Error, "server_error") || MdoModelsCode(Error, "overloaded_error") ||
            MdoModelsCode(Error, "internal_server_error") || MdoModelsCode(Error, "service_unavailable"))
            return "service_unavailable";
    }
    if (Error->eCode == XLLM_ERROR_PARSE || Error->eCode == XLLM_ERROR_PROTOCOL ||
        Error->eCode == XLLM_ERROR_INCOMPLETE_RESPONSE)
        return "invalid_response";
    /* Local validation has no upstream status. Do not imply that the model
     * service rejected a request which could not be prepared in this client. */
    if (Error->eCode == XLLM_ERROR_INVALID_ARGUMENT && Error->iHttpStatus == 0)
        return "request_configuration";
    if (Error->iHttpStatus == 400 || Error->iHttpStatus == 422 ||
        Error->eCode == XLLM_ERROR_INVALID_ARGUMENT) return "invalid_request";
    return "unknown";
}

const char* MdoModelErrorMessage(const xllm_error* Error)
{
    const char* Kind = MdoModelErrorKind(Error);
    size_t Profile = MdoModelsProfileErrorIndex(Error);
    if (Profile != SIZE_MAX && !strcmp(Kind, MdoModelsProfileErrors[Profile].Kind))
        return MdoModelsProfileErrors[Profile].Message;
    if (!strcmp(Kind, "daily_token_limit")) return
        "Today's model token allowance is exhausted or reserved by unfinished requests. Check account usage; it resets at 00:00 Asia/Shanghai.";
    if (!strcmp(Kind, "insufficient_balance")) return
        "The account has insufficient available balance for this request. Check the account balance or choose another model.";
    if (!strcmp(Kind, "minute_request_limit")) return "The account's per-minute request limit has been reached.";
    if (!strcmp(Kind, "daily_request_limit")) return "The account's daily request limit has been reached.";
    if (!strcmp(Kind, "global_daily_request_limit")) return "The service-wide daily request limit has been reached.";
    if (!strcmp(Kind, "quota_exceeded")) return
        "The model service's request or spending allowance has been reached. Check account usage or choose another model.";
    if (!strcmp(Kind, "daily_spending_limit")) return
        "The account's configured daily spending limit cannot cover this request's maximum reservation. Contact the service administrator to adjust the limit.";
    if (!strcmp(Kind, "service_quota_exceeded")) return
        "The upstream model provider's allowance is exhausted. Choose another model or wait for its allowance to reset.";
    if (!strcmp(Kind, "service_configuration")) return
        "The model service's credentials, permissions or subscription are unavailable. Choose another model or contact the service administrator.";
    if (!strcmp(Kind, "membership_required")) return
        "Your membership does not include this model. Choose an available model or update your membership.";
    if (!strcmp(Kind, "login_required")) return
        "Sign in to use online models, or wait for login renewal.";
    if (!strcmp(Kind, "authentication_failed")) return
        "The model service rejected the credentials. Check the provider key and its API permissions.";
    if (!strcmp(Kind, "permission_denied")) return
        "The model service refused this request. Check the provider's request restrictions or choose another model.";
    if (!strcmp(Kind, "account_restricted")) return
        "The model provider has restricted this account. Review the account with the provider before continuing.";
    if (!strcmp(Kind, "request_pending")) return
        "The service has already accepted this request. Check its existing receipt before submitting it again.";
    if (!strcmp(Kind, "model_changed")) return
        "The model price or configuration changed. Refresh the model list before continuing.";
    if (!strcmp(Kind, "model_unavailable")) return
        "This model is unavailable. Refresh the model list or choose another model.";
    if (!strcmp(Kind, "context_limit")) return
        "The request exceeds this model's context limit. Reduce the context or choose a model with a larger context window.";
    if (!strcmp(Kind, "request_too_large")) return
        "The model request exceeds the service's size limit. Reduce the context or attachments before continuing.";
    if (!strcmp(Kind, "concurrency_limit")) return "Another online model request is still active. Wait for it to finish.";
    if (!strcmp(Kind, "upstream_rate_limited") || !strcmp(Kind, "rate_limited")) return
        "The model service is still rate limiting requests after automatic retries. Please try again later.";
    if (!strcmp(Kind, "timeout")) return
        "The model did not finish within the allowed time. Your conversation is saved; you can continue when the service recovers.";
    if (!strcmp(Kind, "network")) return
        "The connection to the model service could not be restored. Check the network; your conversation is saved and can be continued.";
    if (!strcmp(Kind, "service_unavailable")) return
        "The model service is temporarily unavailable and automatic recovery did not succeed. Your conversation is saved; try again later.";
    if (!strcmp(Kind, "invalid_response")) return
        "The model service returned an incomplete or invalid response. Your conversation is saved; you can continue or choose another model.";
    if (!strcmp(Kind, "unsafe_tool_response")) return
        "The provider returned incomplete or conflicting tool data. No tool from this reply was executed.";
    if (!strcmp(Kind, "partial_length")) return "The answer reached the output limit. You can continue the draft.";
    if (!strcmp(Kind, "content_filter")) return "The provider declined or filtered the request.";
    if (!strcmp(Kind, "repeated_output")) return
        "The model kept repeating the same text, so generation stopped. You can continue or switch models.";
    if (!strcmp(Kind, "empty_response")) return
        "The model returned only reasoning or an empty reply. Your conversation is saved. You can continue or switch models.";
    if (!strcmp(Kind, "output_limit")) return
        "The model reached the output limit before completing a tool call. Increase the output limit or ask for smaller steps. Your conversation is saved.";
    if (!strcmp(Kind, "unsupported_media_type")) return "The model endpoint rejected the media type.";
    if (!strcmp(Kind, "invalid_request")) return
        "The model service rejected the request settings. Check the model, API protocol and supported options.";
    if (!strcmp(Kind, "request_configuration")) return
        "The saved model settings could not produce a valid request. Check the API endpoint, model capabilities, reasoning options and output limit.";
    if (!strcmp(Kind, "cancelled")) return "The model request was cancelled.";
    return Error && Error->sMessage[0] ? Error->sMessage :
        "The model request could not be completed. Your conversation is saved.";
}

#include "recovery_route.inc.c"

/* Shared classification for transport, run cleanup and the recovery UI.
 * The caller still has to prove delivery, identity and side-effect safety. */
cstr MdoModelRecoveryAction(cstr Kind)
{
    if (!strcmp(Kind, "mdo_retry_storage")) return "check_storage";
    if (!strcmp(Kind, "mdo_task_token_limit")) return "extend_tokens";
    if (!strcmp(Kind, "request_pending") || !strcmp(Kind, "unsafe_tool_response")) return "check_request";
    if (!strcmp(Kind, "insufficient_balance") || !strcmp(Kind, "quota_exceeded") ||
        !strcmp(Kind, "daily_token_limit") || !strcmp(Kind, "daily_spending_limit") ||
        !strcmp(Kind, "daily_request_limit") || !strcmp(Kind, "global_daily_request_limit") ||
        !strcmp(Kind, "membership_required") || !strcmp(Kind, "service_quota_exceeded"))
        return "check_allowance";
    if (!strcmp(Kind, "account_restricted") || !strcmp(Kind, "permission_denied") ||
        !strcmp(Kind, "authentication_failed") || !strcmp(Kind, "login_required") ||
        !strncmp(Kind, "profile_login_", 14)) return "check_account";
    if (!strcmp(Kind, "context_limit") || !strcmp(Kind, "request_too_large") ||
        !strcmp(Kind, "unsupported_media_type")) return "repair_context";
    if (!strcmp(Kind, "network") || !strcmp(Kind, "timeout") ||
        !strcmp(Kind, "service_unavailable") || !strcmp(Kind, "service_configuration") ||
        !strcmp(Kind, "minute_request_limit") || MdoModelsRateLimited(Kind)) return "retry_model";
    return "check_model";
}

#include "../../include/mdo/time.h"
#include "../../include/mdo/recovery.h"
/* Product retry policy. The transport performs one attempt; only this layer
 * decides whether another model generation is appropriate. No tool is replayed
 * here and no failed attempt is published as an Agent error. */
#ifndef MDO_MODEL_RETRY_BASE_MS
#define MDO_MODEL_RETRY_BASE_MS 1000u
#endif
#ifndef MDO_MODEL_RETRY_MAX_MS
#define MDO_MODEL_RETRY_MAX_MS 300000u
#endif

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
    if (MdoModelsCode(Error, "empty_response")) return "empty_response";
    if (MdoModelsCode(Error, "mdo_partial_length")) return "partial_length";
    if (MdoModelsCode(Error, "content_filter") || MdoModelsCode(Error, "mdo_filtered")) return "content_filter";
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
    if (MdoModelsCode(Error, "context_length_exceeded") ||
        MdoModelsCode(Error, "model_context_window_exceeded") ||
        MdoModelsCode(Error, "1261") ||
        MdoModelsCode(Error, "max_tokens_exceeded")) return "context_limit";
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
    if (!strcmp(Kind, "empty_response")) return
        "The model repeatedly returned only reasoning or no usable reply after automatic recovery. Your conversation is saved; you can continue or choose another model.";
    if (!strcmp(Kind, "output_limit")) return
        "The model reached its output limit before completing a tool call. Automatic recovery did not succeed; increase the output limit or ask for smaller steps. Your conversation is saved.";
    if (!strcmp(Kind, "unsupported_media_type")) return "The model endpoint rejected the media type.";
    if (!strcmp(Kind, "invalid_request")) return
        "The model service rejected the request settings. Check the model, API protocol and supported options.";
    if (!strcmp(Kind, "request_configuration")) return
        "The saved model settings could not produce a valid request. Check the API endpoint, model capabilities, reasoning options and output limit.";
    if (!strcmp(Kind, "cancelled")) return "The model request was cancelled.";
    return Error && Error->sMessage[0] ? Error->sMessage :
        "The model request could not be completed. Your conversation is saved.";
}

#include "stream_repetition.inc.c"

typedef struct MdoModelStreamGuard {
    MdoRepeatBlock* Block;
    bool Repeated;
    const xllm_stream_callbacks* Callbacks;
    xatomic32 Delivered;
    xatomic32 Stopped;
} MdoModelStreamGuard;

static bool MdoModelsStream(void* Data, const xllm_event* Event)
{
    MdoModelStreamGuard* Guard = Data;
    if (Event->eKind == XLLM_EVENT_TEXT_DELTA ||
        Event->eKind == XLLM_EVENT_REASONING_DELTA ||
        Event->eKind == XLLM_EVENT_TOOL_CALL_DELTA)
        xrtAtomic32Store(&Guard->Delivered, 1u, XMEMORY_RELEASE);
    if (Guard->Repeated || MdoRepeatingDraft(Guard->Block, Event)) {
        Guard->Repeated = true;
        return false;
    }
    if (Guard->Callbacks && Guard->Callbacks->OnEvent &&
        !Guard->Callbacks->OnEvent(Guard->Callbacks->pUserData, Event)) {
        xrtAtomic32Store(&Guard->Stopped, 1u, XMEMORY_RELEASE);
        return false;
    }
    return true;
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
        !strcmp(Kind, "membership_required") || !strcmp(Kind, "service_quota_exceeded"))
        return "check_allowance";
    if (!strcmp(Kind, "account_restricted") || !strcmp(Kind, "permission_denied") ||
        !strcmp(Kind, "authentication_failed") || !strcmp(Kind, "login_required") ||
        !strncmp(Kind, "profile_login_", 14)) return "check_account";
    if (!strcmp(Kind, "context_limit") || !strcmp(Kind, "request_too_large") ||
        !strcmp(Kind, "unsupported_media_type")) return "repair_context";
    if (!strcmp(Kind, "network") || !strcmp(Kind, "timeout") ||
        !strcmp(Kind, "service_unavailable") || !strcmp(Kind, "service_configuration") ||
        MdoModelsRateLimited(Kind)) return "retry_model";
    return "check_model";
}

static bool MdoModelsTransient(const char* Kind)
{
    return MdoModelsRateLimited(Kind) || !strcmp(Kind, "network") ||
        !strcmp(Kind, "service_unavailable") || !strcmp(Kind, "timeout");
}

static bool MdoModelsRetryable(const xllm_error* Error)
{
    const char* Kind = MdoModelErrorKind(Error);
    return MdoModelsTransient(Kind) ||
        (!strcmp(Kind, "unknown") && Error->eCode == XLLM_ERROR_UPSTREAM) ||
        Error->eCode == XLLM_ERROR_INCOMPLETE_RESPONSE;
}

static bool MdoModelsUsableResponse(const xllm_response* Response)
{
    const unsigned char* Text;
    if (!Response) return false;
    /* An output cap can consume the entire budget on reasoning. Only a
     * visible draft can be continued. A full context needs separate repair. */
    if (Response->iToolCallCount ||
        (Response->eFinish == XLLM_FINISH_LENGTH && Response->sFinishReason &&
         !strcmp(Response->sFinishReason, "model_context_window_exceeded")) ||
        Response->eFinish == XLLM_FINISH_REFUSAL ||
        Response->eFinish == XLLM_FINISH_CONTENT_FILTER) return true;
    Text = (const unsigned char*)Response->sContent;
    for (; Text && *Text; ++Text)
        if (*Text != ' ' && *Text != '\t' && *Text != '\r' && *Text != '\n') return true;
    return false;
}

static xllm_result MdoModelsScope(const xllm_request* Request, xllm_error* Error)
{
    if (Request->pCancel && xrtCancelRequested(Request->pCancel)) {
        Error->eCode = XLLM_ERROR_CANCELLED;
        return XLLM_RESULT_CANCELLED;
    }
    if (Request->uDeadline != MDO_DEADLINE_NEVER &&
        MdoDeadlineExpired(Request->uDeadline)) {
        Error->eCode = XLLM_ERROR_TIMEOUT;
        return XLLM_RESULT_TIMEOUT;
    }
    return XLLM_RESULT_OK;
}

static uint32 MdoModelsRetryDelay(uint32 Attempt, uint32 RetryAfter,
    uint32 PreviousDelay, uint64* Jitter)
{
    uint64 Delay = MDO_MODEL_RETRY_BASE_MS;
    for (uint32 i = 1u; i < Attempt && Delay < MDO_MODEL_RETRY_MAX_MS; ++i)
        Delay *= 2u;
    if (Delay > MDO_MODEL_RETRY_MAX_MS) Delay = MDO_MODEL_RETRY_MAX_MS;
    if (Delay <= PreviousDelay && PreviousDelay < MDO_MODEL_RETRY_MAX_MS)
        Delay = (uint64)PreviousDelay + MDO_MODEL_RETRY_BASE_MS;
    if (Delay > MDO_MODEL_RETRY_MAX_MS) Delay = MDO_MODEL_RETRY_MAX_MS;
    /* Positive jitter never retries earlier than the exponential base or the
     * provider's requested minimum. Retry-After is not clipped to our cap. */
    /* Local xorshift state is only scheduling jitter, not secret material. It
     * needs no global RNG state or additional optional runtime module. */
    *Jitter ^= *Jitter << 13u;
    *Jitter ^= *Jitter >> 7u;
    *Jitter ^= *Jitter << 17u;
    Delay += *Jitter % (Delay / 4u + 1u);
    if (Delay > MDO_MODEL_RETRY_MAX_MS) Delay = MDO_MODEL_RETRY_MAX_MS;
    /* A provider's larger minimum must not be followed by a shorter wait.
     * A successful completion starts a new local failure streak. */
    if (Delay < PreviousDelay) Delay = PreviousDelay;
    if (Delay < RetryAfter) Delay = RetryAfter;
    return Delay > UINT32_MAX ? UINT32_MAX : (uint32)Delay;
}

/* Online attempts can replace credentials while sharing the same recovery
 * policy. The adapter retains its client until the next attempt, so
 * retry hooks never receive an already destroyed client. */
typedef xllm_result (*MdoModelsAttemptFn)(void*, xllm_client**,
    const xllm_request*, const xllm_stream_callbacks*, xllm_response**, xllm_error*);

/* SDK/Agent request defaults are broader than a conservatively discovered
 * model. Borrow a view of the request and use only declared optional controls.
 * Messages, tool schemas, cancellation, hooks and the caller's request survive. */
static const xllm_request* MdoModelsClientRequest(xllm_client* Client,
    const xllm_request* Request, xllm_request* View)
{
    xllm_model_profile Profile;
    if (!Client || !Request || !xllmClientGetModelProfile(Client, &Profile)) return Request;
    *View = *Request;
    if (View->sReasoningEffort && !strcmp(View->sReasoningEffort, "default")) View->sReasoningEffort = NULL;
    if (!(Profile.uCapabilities & XLLM_CAP_PARALLEL_TOOL_CALL))
        View->bParallelToolCalls = false;
    if (!(Profile.uCapabilities & XLLM_CAP_REASONING_CONTROL) &&
        View->sReasoningEffort && !strcmp(View->sReasoningEffort, "none"))
        View->sReasoningEffort = NULL;
    return View;
}

#include "tool_schema.inc.c"
#include "stream_progress.inc.c"

static xllm_result MdoModelsClientCompleteInner(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error,
    size_t RequestBodyLimit, uint32 StreamWaitMs)
{
    xllm_request View; MdoModelHooks Context; xllm_hooks Hooks;
    const xllm_request* Prepared = MdoModelsClientRequest(Client, Request, &View);
    if (!Client || !Request || Prepared != &View)
        return MdoProgressComplete(Client, Prepared, Callbacks, Response, Error, StreamWaitMs);
    MdoModelsRequestHooks(&View, &Context, &Hooks,
        Request->sReasoningEffort && !strcmp(Request->sReasoningEffort, "default"), RequestBodyLimit);
    xllm_result Result = MdoProgressComplete(Client, &View, Callbacks, Response, Error, StreamWaitMs);
    if ( Context.RequestBodyTooLarge && Error ) {
        xllmErrorInit(Error);
        Error->eCode = XLLM_ERROR_UPSTREAM;
        Error->iHttpStatus = 413;
        snprintf(Error->sProviderCode, sizeof(Error->sProviderCode), "%s", "request_too_large");
        snprintf(Error->sMessage, sizeof(Error->sMessage),
            "serialized model request exceeds the service limit of %zu bytes", RequestBodyLimit);
    }
    return Result;
}
static xllm_result MdoModelsClientComplete(xllm_client* Client,const xllm_request* Request,const xllm_stream_callbacks* Callbacks,xllm_response** Response,xllm_error* Error){
 xllm_model_profile P;if(!Client||!Request||!xllmClientGetModelProfile(Client,&P)||!MdoModelsLocalOwned(P.sId))return MdoModelsClientCompleteInner(Client,Request,Callbacks,Response,Error,0u,0u);
 void* Handle=NULL;xcancel* Cancel=NULL;char Why[512]={0};MdoModelManagedEndpoint Endpoint={0};
 if (!g_MdoModelsLocal.Begin(P.sId,Request->pCancel,Request->uDeadline,&Endpoint,&Cancel,&Handle,Why)) {
  MdoModelProfileErrorInit(Error,"profile_local_model_stopped",Why);if(Response)*Response=NULL;return XLLM_RESULT_ERROR;
 }
 MdoModelCatalog* Current=MdoModelCatalogSnapshot();MdoModelClientOptions O;MdoModelClientOptionsInit(&O);O.ModelId=P.sId;O.ReasoningEffort=Request->sReasoningEffort;O.MaxOutputTokens=Request->uMaxOutputTokens;
 uint32 StreamWaitMs=0;
 xllm_client* Fresh=MdoModelClientCreateAuth(Current,&O,NULL,Error,NULL,&Endpoint,Request->bStream ? &StreamWaitMs : NULL);MdoModelCatalogRelease(Current);
 xrtSecureZero(Endpoint.Key,sizeof(Endpoint.Key));
 if(!Fresh){g_MdoModelsLocal.End(Handle);if(Response)*Response=NULL;return XLLM_RESULT_ERROR;}
 /* Agent history keeps the stable model ID; only this request targets the
  * nonce-bound runtime alias. Raw Agent wire IDs must not escape to transport. */
 xllm_request View=*Request;View.sModel=Endpoint.Alias;View.pCancel=Cancel;xllm_result R=MdoModelsClientCompleteInner(Fresh,&View,Callbacks,Response,Error,0u,StreamWaitMs);g_MdoModelsLocal.End(Handle);xllmClientDestroy(Fresh);return R;
}

static xllm_result MdoModelsWaitCooldown(const xllm_request* Request,
    const MdoModelRetryObserver* Observer, const char* Model, uint64 Member,
    uint32 Attempt, uint64 Jitter, xllm_error* Error)
{
    if (!Member || !Model) return XLLM_RESULT_OK;
    uint64 Now = MdoMonotonicUs();
    for (;;) {
        /* Account-wide gateway admission and model-specific upstream limits. */
        uint64 End = MdoModelsCooldown(Member, "", Now, 0);
        uint64 ModelEnd = MdoModelsCooldown(Member, Model, Now, 0);
        const char* Cause = "concurrency_limit";
        if (ModelEnd > End) { End = ModelEnd; Cause = "rate_limit_exceeded"; }
        if (End <= Now) return XLLM_RESULT_OK;
        End += (Jitter % 251u) * 1000u;
        xllm_error Notice = {0};
        Notice.eCode = XLLM_ERROR_RATE_LIMIT;
        snprintf(Notice.sProviderCode, sizeof(Notice.sProviderCode), "%s", Cause);
        uint64 Delay = (End - Now + 999u) / 1000u;
        if (Observer && Observer->Notify &&
            !Observer->Notify(Observer->UserData, &Notice, "waiting_rate_limit", Attempt,
                Delay > UINT32_MAX ? UINT32_MAX : (uint32)Delay)) {
            Error->eCode = XLLM_ERROR_HOOK;
            return XLLM_RESULT_ERROR;
        }
        while (Now < End) {
            xllm_result Scope = MdoModelsScope(Request, Error);
            if (Scope != XLLM_RESULT_OK) return Scope;
            if (Observer && Observer->ReplaceRequest && Observer->ReplaceRequest(Observer->UserData))
                return XLLM_RESULT_ERROR;
            uint64 Remaining = (End - Now + 999u) / 1000u;
            xrtSleep(Remaining > 20u ? 20u : (uint32)Remaining);
            Now = MdoMonotonicUs();
        }
        if (Observer && Observer->Notify &&
            !Observer->Notify(Observer->UserData, &Notice, "waiting_rate_limit", Attempt, 0u)) {
            Error->eCode = XLLM_ERROR_HOOK;
            return XLLM_RESULT_ERROR;
        }
    }
}

static xllm_result MdoModelsComplete(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response,
    xllm_error* OutError, bool Restartable, MdoModelsAttemptFn Complete, void* Data,
    const MdoModelRetryObserver* Observer, const MdoModelClientOptions* Route,
    uint64 Member)
{
    xllm_error Error;
    xllm_result Result = XLLM_RESULT_ERROR;
    uint64 Jitter = MdoMonotonicUs() ^ (uint64)(uintptr_t)Request ^
        (uint64)(uintptr_t)Client;
    if (!Jitter) Jitter = 1u;
    uint32 Attempt = 1u;
    uint32 AttemptsMade = 0u;
    uint32 MaxAttempts=MdoRecoveryRetryLimit()+1u;
    uint32 PreviousDelay = 0u;
    bool DeliveryObserved = false;
    if (Observer && Observer->RejectedWithoutDelivery) *Observer->RejectedWithoutDelivery = false;
    bool Retryable = false;
    xllm_request RepairRequest = {0};
    xllm_message* RepairMessages = NULL;
    const xllm_request* ActiveRequest = Request;
    if (Response) *Response = NULL;
    xllmErrorInit(&Error);
    if ((!Client && !Complete) || !Request || !Response) {
        Error.eCode = XLLM_ERROR_INVALID_ARGUMENT;
        goto done;
    }
    for (;;) {
        MdoModelStreamGuard Guard = {0};
        xllm_stream_callbacks Stream = {0};
        Guard.Callbacks = Callbacks;
        xrtAtomic32Init(&Guard.Delivered, 0u);
        xrtAtomic32Init(&Guard.Stopped, 0u);
        Stream.pUserData = &Guard;
        Stream.OnEvent = MdoModelsStream;
        xllm_request AttemptRequest = *ActiveRequest;
        const char* Model = Route ? Route->ModelId : NULL;
        MdoModelAccountFacts Before = {0};
        bool Retain = Observer && Observer->WaitForRecovery;
        bool Account = Member && g_MdoModelsOnline.RecoveryFacts;
        uint8 AttemptRoute[XRT_SHA256_SIZE] = {0};
        Result = MdoModelsScope(Request, &Error);
        if (Result != XLLM_RESULT_OK) { Retryable = false; break; }
        if (Observer && Observer->ReplaceRequest && Observer->ReplaceRequest(Observer->UserData)) {
            Result = XLLM_RESULT_ERROR;
            Retryable = false;
            break;
        }
        Result = MdoModelsWaitCooldown(Request, Observer, Model, Member, Attempt, Jitter, &Error);
        if (Result != XLLM_RESULT_OK) { Retryable = false; break; }
        if (Retain && Route) MdoModelsRouteStamp(Route, AttemptRoute);
        if (Account) g_MdoModelsOnline.RecoveryFacts(Model, &Before);
        xllmErrorInit(&Error);
        if (Observer && Observer->BeginAttempt &&
            !Observer->BeginAttempt(Observer->UserData,&AttemptRequest,AttemptsMade!=0,&Error)) {
            /* A local reservation may have waited for storage until stopped. */
            Result = MdoModelsScope(Request, &Error);
            if (Result == XLLM_RESULT_OK) Result = XLLM_RESULT_ERROR;
            Retryable = false;
            break;
        }
        if (AttemptsMade != UINT32_MAX) ++AttemptsMade;
        if (Callbacks && Retain && Restartable && AttemptRequest.bStream)
            Guard.Block = calloc(1u, sizeof(*Guard.Block));
        Result = Complete ? Complete(Data, &Client, &AttemptRequest,
            Callbacks ? &Stream : NULL, Response, &Error) :
            MdoModelsClientComplete(Client, &AttemptRequest, Callbacks ? &Stream : NULL,
                Response, &Error);
        free(Guard.Block);
        /* Preserve reported usage even if this reply is about to be rejected. */
        if (Observer && Observer->EndAttempt)
            Observer->EndAttempt(Observer->UserData,*Response,&Error);
        /* Our callback rejected a looping draft. This is distinct from a
         * caller veto and never cancels the task or replays completed tools. */
        bool Repeated = Guard.Repeated && !xrtAtomic32Load(&Guard.Stopped, XMEMORY_ACQUIRE) &&
            MdoModelsScope(Request, &Error) == XLLM_RESULT_OK;
        if (Repeated) {
            xllmResponseDestroy(*Response);
            *Response = NULL;
            Error.eCode = XLLM_ERROR_PROTOCOL;
            snprintf(Error.sProviderCode, sizeof(Error.sProviderCode), "mdo_repeated_output");
            snprintf(Error.sMessage, sizeof(Error.sMessage), "Model repeated the same output continuously");
            Result = XLLM_RESULT_ERROR;
        }
        /* Preserve filtered replies and the summary-specific shrink path.
         * A reasoning-only LENGTH reply has no text for the user to resume. */
        if (Result == XLLM_RESULT_OK && Restartable &&
            !(Observer && Observer->BeginAttempt && *Response &&
              ((*Response)->eFinish == XLLM_FINISH_CONTENT_FILTER ||
               (!Callbacks && (*Response)->eFinish == XLLM_FINISH_LENGTH))) &&
            !MdoModelsUsableResponse(*Response)) {
            xllmErrorInit(&Error);
            Error.eCode = XLLM_ERROR_PROTOCOL;
            snprintf(Error.sProviderCode, sizeof(Error.sProviderCode), "empty_response");
            snprintf(Error.sMessage, sizeof(Error.sMessage),
                "Model returned only reasoning or no usable text/tool calls");
            if (*Response) {
                Error.iHttpStatus = (int32)(*Response)->uHttpStatus;
                Error.tDiagnostics = (*Response)->tDiagnostics;
            }
            xllmResponseDestroy(*Response);
            *Response = NULL;
            Result = XLLM_RESULT_ERROR;
        }
        /* Waiting for credentials can end before transport starts. Do not
         * report that wait as another model request. */
        if (Complete && Result != XLLM_RESULT_OK && !Error.tDiagnostics.uAttemptCount)
            --AttemptsMade;
        if (Result == XLLM_RESULT_OK) break;
        /* Diagnostics can miss callback delivery. Preserve this evidence
         * across every short retry of the same model request. */
        bool Delivered = Error.tDiagnostics.bModelDataDelivered ||
            xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE);
        if (*Response || Delivered ||
            xrtAtomic32Load(&Guard.Stopped, XMEMORY_ACQUIRE)) DeliveryObserved = true;
        if (MdoModelsScope(Request, &Error) != XLLM_RESULT_OK) {
            Retryable = false;
            Result = Error.eCode == XLLM_ERROR_CANCELLED ?
                XLLM_RESULT_CANCELLED : XLLM_RESULT_TIMEOUT;
            break;
        }
        /* Invalid streamed drafts are also replaceable at the Agent boundary:
         * no tools execute until a valid complete response is returned. */
        /* Renewal waits and definite bearer rejections share the same ten
         * recoveries as network failures. Never replay business denials,
         * caller cancellation or authentication failures after delivery. */
        const char* Kind=MdoModelErrorKind(&Error);
        /* Context governance owns shrinking/rebuilding this request, including
         * summary calls. Holding it here would wait forever for a settings
         * change while the safe history prefix remains available to compact. */
        if (!strcmp(Kind,"context_limit") || !strcmp(Kind,"request_too_large")) break;
        if (Member && Model && Error.iHttpStatus == 429 &&
            (!strcmp(Kind, "concurrency_limit") || !strcmp(Kind, "upstream_rate_limited"))) {
            uint64 Now = MdoMonotonicUs();
            uint32 Delay = Error.tDiagnostics.uRetryAfterMs;
            if (Delay < MDO_MODEL_RETRY_BASE_MS) Delay = MDO_MODEL_RETRY_BASE_MS;
            MdoModelsCooldown(Member, !strcmp(Kind,"concurrency_limit") ? "" : Model,
                Now, Now + (uint64)Delay * 1000u);
        }
        bool RenewAuthentication = Account &&
            (!strcmp(Kind,"login_required") ||
             !strcmp(Kind,"profile_login_pending") || !strcmp(Kind,"profile_login_unavailable")) && !*Response &&
            !Error.tDiagnostics.bModelDataDelivered &&
            !xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE) &&
            !xrtAtomic32Load(&Guard.Stopped, XMEMORY_ACQUIRE);
        bool Resource=Error.eCode==XLLM_ERROR_OUT_OF_MEMORY;
        bool WaitAccount = Account && !strcmp(Kind, "profile_login_required");
        /* The old gateway reports request-count windows as quota_exceeded.
         * They expire independently of the account's token allowance. */
        bool RequestWindow = Error.iHttpStatus == 429 &&
            (!strcmp(Kind, "quota_exceeded") || !strcmp(Kind, "minute_request_limit") ||
             !strcmp(Kind, "daily_request_limit") || !strcmp(Kind, "global_daily_request_limit")) &&
            !Error.tDiagnostics.bModelDataDelivered &&
            !xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE);
        bool WaitAllowance = Account && (!strcmp(Kind,"insufficient_balance") ||
            !strcmp(Kind,"daily_token_limit") ||
            (!strcmp(Kind,"quota_exceeded") && Error.iHttpStatus != 429) ||
            !strcmp(Kind,"membership_required"));
        bool UpstreamQuota = !strcmp(Kind,"service_quota_exceeded") &&
            !Error.tDiagnostics.bModelDataDelivered &&
            !xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE);
        bool WaitReset = RequestWindow || (UpstreamQuota && (Error.iHttpStatus == 429 ||
            Error.tDiagnostics.uRetryAfterMs)) || (Error.tDiagnostics.uRetryAfterMs &&
            (!strcmp(Kind,"daily_token_limit") || !strcmp(Kind,"daily_spending_limit") ||
             (!strcmp(Kind,"quota_exceeded") && Error.iHttpStatus != 429)));
        bool Deferred = Observer && Observer->DeferRejected && !Member &&
            !DeliveryObserved;
        MaxAttempts=MdoRecoveryRetryLimit()+1u;
        bool Exhausted=Attempt>=MaxAttempts || (Deferred && Observer->RetryFromTimer);
        /* A provider or relay can briefly return 403 on a valid route. Once
         * the short retries are exhausted, retained runs periodically retry
         * the same model request. Typed account and quota denials use their
         * own recovery paths. */
        bool RetryForbidden = Route && Error.iHttpStatus == 403 &&
            (!strcmp(Kind,"authentication_failed") || !strcmp(Kind,"permission_denied")) &&
            !*Response && !Error.tDiagnostics.bModelDataDelivered &&
            !xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE) &&
            !xrtAtomic32Load(&Guard.Stopped, XMEMORY_ACQUIRE);
        bool WaitRoute = Route && !WaitAccount && !RenewAuthentication && !RetryForbidden &&
            (!strncmp(Kind,"profile_",8) || !strcmp(Kind,"model_changed") ||
             !strcmp(Kind,"model_unavailable") || !strcmp(Kind,"authentication_failed") ||
             !strcmp(Kind,"invalid_request"));
        bool ExternalWait=(WaitAccount||WaitAllowance||WaitRoute||WaitReset)&&Retain&&
            !*Response&&!xrtAtomic32Load(&Guard.Stopped,XMEMORY_ACQUIRE)&&
            (Restartable||(!Error.tDiagnostics.bModelDataDelivered&&!xrtAtomic32Load(&Guard.Delivered,XMEMORY_ACQUIRE)));
        bool Invalid = !strcmp(Kind, "invalid_response");
        bool Empty = !strcmp(Kind, "empty_response");
        /* xllm reports OUTPUT_LIMIT only for unfinished tool generations.
         * No tool from that draft has executed. Visible truncated prose
         * follows the distinct continue_text path. */
        bool RepairDraft = Repeated || Empty || Error.eCode == XLLM_ERROR_OUTPUT_LIMIT;
        bool DraftError = Invalid || RepairDraft;
        bool CanRetry = !*Response && !xrtAtomic32Load(&Guard.Stopped, XMEMORY_ACQUIRE);
        Retryable = RenewAuthentication || RetryForbidden || (CanRetry &&
            ((Resource && (Restartable || !xrtAtomic32Load(&Guard.Delivered, XMEMORY_ACQUIRE))) ||
             (MdoModelsRetryable(&Error) && (Restartable || !Delivered)) ||
             (Restartable && DraftError)));
        /* An earlier draft blocks whole-turn replay, not safe recovery of
         * the current request. Failures can change between attempts, e.g.
         * a broken stream followed by memory pressure or token renewal. */
        bool Interrupted = Invalid && Error.eCode == XLLM_ERROR_INCOMPLETE_RESPONSE;
        bool ParseFailure = Error.eCode == XLLM_ERROR_PARSE &&
            (!Error.iHttpStatus || (Error.iHttpStatus >= 200 && Error.iHttpStatus < 300));
        bool Regenerate = RepairDraft || (Invalid && (ParseFailure || (Request->bStream && Delivered)));
        bool Reconnect = Retain && Restartable && Retryable &&
            (MdoModelsTransient(Kind) || Interrupted || Regenerate ||
             RetryForbidden || Resource || RenewAuthentication);
        /* Only a known, undelivered rejection can be handed to a timer. */
        if (Deferred && !Reconnect && !ExternalWait && (!Retryable || Exhausted) &&
            (Error.iHttpStatus == 429 || (Error.iHttpStatus >= 500 &&
             Error.iHttpStatus < 600 && Error.iHttpStatus != 504)) &&
            (!strcmp(Kind, "service_configuration") || !strcmp(Kind, "service_unavailable") ||
             MdoModelsRateLimited(Kind))) {
            if (Observer->RejectedWithoutDelivery) *Observer->RejectedWithoutDelivery = true;
            break;
        }
        /* A background task cannot resolve an account prompt or a long
         * recovery timer on its own. Hand its failure back to the parent. */
        if (Observer && Observer->Delegate && (ExternalWait || Exhausted)) break;
        /* Keep the durable timer handoff above for explicit rejections.
         * A transport loss after a tool step can only retry this request,
         * never the entire turn. Service jobs have no interactive route UI. */
        if (Observer && Observer->WaitForTransport && Restartable && Retryable &&
            (MdoModelsTransient(Kind) || Interrupted || Resource))
            Retain = Reconnect = true;
        if(!Retryable&&!ExternalWait)break;
        /* Allow the bounded compatibility probe for an opaque provider
         * response, but never keep retrying an unclassified error forever. */
        if (Exhausted && !Resource && !strcmp(Kind, "unknown")) break;
        /* Keep ambiguous protocol errors and non-restartable requests bounded. */
        if (Observer && Observer->DeferRejected && Exhausted && !ExternalWait &&
            !Reconnect && (RetryForbidden || DraftError || DeliveryObserved)) break;
        /* A failed draft can be regenerated without executing its tools. Keep
         * retrying it at the retained-run interval after short retries expire. */
        bool RetryResponse = Restartable && Retryable && !Interrupted && DraftError;
        bool Waiting = Retain && (Exhausted || ExternalWait);
        bool NeedsRouteChange = WaitRoute || (Exhausted && !Resource && !RenewAuthentication && !RetryForbidden &&
            !RetryResponse && !MdoModelsRetryable(&Error) && !WaitAllowance && !WaitAccount && !WaitReset);
        if (NeedsRouteChange && !Route) Waiting = false;
        if(Exhausted&&!Waiting)break;
        if (RepairDraft) {
            /* Add one ephemeral instruction to a borrowed message overlay.
             * Keep the user's token limit and persisted history unchanged;
             * the failed draft has never committed or dispatched tools. */
            if (!RepairMessages && (Request->iMessageCount >= SIZE_MAX / sizeof(*RepairMessages) - 1u ||
                !(RepairMessages = calloc(Request->iMessageCount + 1u,
                    sizeof(*RepairMessages))))) {
                Error.eCode = XLLM_ERROR_OUT_OF_MEMORY;
                snprintf(Error.sMessage, sizeof(Error.sMessage),
                    "Cannot prepare model output-limit recovery");
                Retryable = false;
                break;
            }
            if (Request->iMessageCount) memcpy(RepairMessages, Request->pMessages,
                Request->iMessageCount * sizeof(*RepairMessages));
            RepairMessages[Request->iMessageCount].eRole = XLLM_ROLE_SYSTEM;
            RepairMessages[Request->iMessageCount].sContent = Repeated ?
                "The previous generation repeated the same output continuously. "
                "None of its draft tool calls executed. Keep reasoning brief, use "
                "the existing tool results and give a concise answer or one small "
                "complete tool call. Avoid repeating earlier output or actions." : Empty ?
                "The previous generation returned only reasoning or no usable reply. "
                "None of its draft tool calls executed. Continue from the existing "
                "tool results. Keep reasoning brief and return either a visible "
                "answer or one small complete tool call. Do not repeat completed "
                "tools or invent another user message." :
                "The previous generation hit the output token limit before completing "
                "its tool calls. None of those draft calls executed. Keep reasoning "
                "brief and emit only one small, complete tool call at a time. Split "
                "large file writes or edits into smaller steps. Do not repeat already "
                "completed work. The original output limit still applies.";
            RepairRequest = *Request;
            RepairRequest.pMessages = RepairMessages;
            RepairRequest.iMessageCount = Request->iMessageCount + 1u;
            RepairRequest.iMessageCap = RepairRequest.iMessageCount;
            RepairRequest.pbMessageBorrowed = NULL;
            RepairRequest.pStablePrefixOwner = NULL;
            RepairRequest.uStablePrefixStamp = 0u;
            RepairRequest.iStableMessages = 0u;
            ActiveRequest = &RepairRequest;
        }
        uint64 Now = MdoMonotonicUs();
        uint32 Delay = MdoModelsRetryDelay(Attempt,
            Error.tDiagnostics.uRetryAfterMs, PreviousDelay, &Jitter);
        if(Resource)Delay=MdoRecoveryResourceDelay(Attempt);
        /* Request quotas can clear without a token reset. Honor each new
         * window instead of carrying a previous window's backoff forward. */
        if (Waiting && RequestWindow && Error.tDiagnostics.uRetryAfterMs)
            Delay = Error.tDiagnostics.uRetryAfterMs;
        if (Waiting && (!WaitReset || !Error.tDiagnostics.uRetryAfterMs) &&
            Delay < MDO_RECOVERY_WAIT_MS) Delay = MDO_RECOVERY_WAIT_MS;
        /* Low-frequency waiting is not active retry backoff. After a real
         * condition change, don't impose another five-minute delay on a
         * subsequent credential rotation. The failure streak is retained. */
        if(!Waiting)PreviousDelay = Delay;
        Error.tDiagnostics.uAttemptCount = Attempt;
        Error.tDiagnostics.uMaxAttempts = MaxAttempts;
        Error.tDiagnostics.uRetryAfterMs = Delay;
        Error.tDiagnostics.bRetryable = true;
        if (Request->pHooks && Request->pHooks->pOnRetry &&
            !Request->pHooks->pOnRetry(Client, &Error.tDiagnostics,
                Attempt == UINT32_MAX ? Attempt : Attempt + 1u,
                Request->pHooks->pUserData)) {
            Retryable = false;
            break;
        }
        uint64 End = Now + (uint64)Delay * 1000u;
        uint64 NextProbe=Now;
        const char* WaitKind = !Waiting ? NULL : Resource ? "waiting_resource" :
            RenewAuthentication || WaitAccount ? "waiting_account" :
            RequestWindow && strcmp(Kind, "quota_exceeded") ? "waiting_request_limit" :
            WaitReset ? "waiting_quota_reset" :
            WaitAllowance ? "waiting_allowance" :
            MdoModelsRateLimited(Kind) ? "waiting_rate_limit" :
            RetryForbidden ? "waiting_forbidden" :
            RetryResponse ? "waiting_response" :
            MdoModelsRetryable(&Error) ? "waiting_network" : "waiting_model";
        if (Observer && Observer->Notify && !Observer->Notify(Observer->UserData,
                &Error, WaitKind, Attempt == UINT32_MAX ? Attempt : Attempt + 1u, Delay)) {
            Error.eCode = XLLM_ERROR_HOOK;
            Retryable = false;
            break;
        }
        for (;;) {
            Result = MdoModelsScope(Request, &Error);
            if (Result != XLLM_RESULT_OK) { Retryable = false; goto done; }
            if (Observer && Observer->ReplaceRequest && Observer->ReplaceRequest(Observer->UserData)) {
                Result = XLLM_RESULT_ERROR;
                Retryable = false;
                goto done;
            }
            uint64 Current = MdoMonotonicUs();
            if(Waiting&&Current>=NextProbe){
                NextProbe=Current+1000000u;
                /* Repeatedly issuing new tokens cannot bypass an exhausted
                 * streak of actual model-side 401s. Credential-only waits can
                 * still wake as soon as an account becomes usable. */
                if (WaitAccount || RenewAuthentication || WaitAllowance) {
                    MdoModelAccountFacts Facts = {0};
                    g_MdoModelsOnline.RecoveryFacts(Model, &Facts);
                    if (WaitAllowance && !WaitReset &&
                        MdoModelsAccountConditionChanged(Kind, &Before, &Facts)) break;
                    if ((WaitAccount || (RenewAuthentication && (!Exhausted || !Error.tDiagnostics.uAttemptCount))) &&
                        g_MdoModelsOnline.State && g_MdoModelsOnline.State()==MDO_MODEL_LOGIN_READY &&
                        Facts.LoginRevision != Before.LoginRevision) break;
                }
                if (NeedsRouteChange || RetryForbidden) {
                    uint8 CurrentRoute[XRT_SHA256_SIZE];
                    MdoModelsRouteStamp(Route, CurrentRoute);
                    if (memcmp(CurrentRoute, AttemptRoute, sizeof(AttemptRoute))) break;
                }
            }
            if (Current >= End) {
                if (!Waiting || WaitReset || (!NeedsRouteChange && !WaitAccount && !WaitAllowance)) break;
                End=Current+(uint64)MDO_RECOVERY_WAIT_MS*1000u;
            }
            uint64 Remaining = End - Current;
            xrtSleep(Remaining > 20000u ? 20u :
                (uint32)((Remaining + 999u) / 1000u));
        }
        if (Observer && Observer->Notify && !Observer->Notify(Observer->UserData,
                &Error, WaitKind, Attempt == UINT32_MAX ? Attempt : Attempt + 1u, 0u)) {
            Error.eCode = XLLM_ERROR_HOOK;
            Retryable = false;
            break;
        }
        if (Attempt != UINT32_MAX) ++Attempt;
    }
done:
    /* The overlay owns only its array; every string is borrowed. */
    free(RepairMessages);
    Error.tDiagnostics.uAttemptCount = AttemptsMade;
    Error.tDiagnostics.uMaxAttempts = MaxAttempts;
    Error.tDiagnostics.bRetryable = false;
    Error.tDiagnostics.bRetryExhausted = Retryable &&
        Result != XLLM_RESULT_OK && Result != XLLM_RESULT_CANCELLED;
    if (Response && *Response && Result == XLLM_RESULT_OK) {
        (*Response)->tDiagnostics.uAttemptCount = AttemptsMade;
        (*Response)->tDiagnostics.uMaxAttempts = MaxAttempts;
        (*Response)->tDiagnostics.bRetryable = false;
        (*Response)->tDiagnostics.bRetryExhausted = false;
    }
    if (Result != XLLM_RESULT_OK) {
        const char* Message = MdoModelErrorMessage(&Error);
        /* Parser/protocol prose is generated locally and explains the exact
         * defect to diagnostics. The timeline translates the structured kind;
         * provider prose/credentials are still replaced by a safe summary. */
        if (Message != Error.sMessage && Error.eCode != XLLM_ERROR_PARSE &&
            Error.eCode != XLLM_ERROR_PROTOCOL &&
            Error.eCode != XLLM_ERROR_INCOMPLETE_RESPONSE)
            snprintf(Error.sMessage, sizeof(Error.sMessage), "%s", Message);
    }
    if (OutError) *OutError = Error;
    return Result;
}

xllm_result MdoModelComplete(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error)
{
    return MdoModelsComplete(Client, Request, Callbacks, Response, Error, false, NULL, NULL, NULL, NULL, 0);
}

xllm_result MdoModelCompleteRestartable(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error)
{
    return MdoModelsComplete(Client, Request, Callbacks, Response, Error, true, NULL, NULL, NULL, NULL, 0);
}

xllm_result MdoModelCompleteRestartableObserved(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error,
    const MdoModelRetryObserver* Observer)
{
    return MdoModelsComplete(Client, Request, Callbacks, Response, Error, true, NULL, NULL, Observer, NULL, 0);
}

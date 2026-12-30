import { t } from "../i18n.js";

export const streamFailureKey = reason =>
  ["header_eof_disabled", "stream_disabled", "stream_exhausted", "stream_interrupted", "stream_timeout",
    "summary_disabled", "summary_exhausted", "summary_interrupted"].includes(reason)
    ? `model.error.${reason}` : "";

const kinds = new Set([
  "repeated_results", "mdo_task_call_limit",
  "daily_token_limit", "daily_spending_limit", "insufficient_balance", "quota_exceeded",
  "minute_request_limit", "daily_request_limit", "global_daily_request_limit",
  "membership_required", "login_required", "authentication_failed",
  "permission_denied", "account_restricted", "request_pending", "request_unconfirmed", "model_changed",
  "model_unavailable", "context_limit", "request_too_large", "rate_limited",
  "timeout", "network", "service_unavailable", "invalid_response", "empty_response", "repeated_output", "invalid_request",
  "output_limit", "context_compaction", "unsafe_tool_response", "invalid_tool_arguments", "content_filter", "partial_length",
  "service_quota_exceeded", "service_configuration", "request_configuration",
  "upstream_rate_limited", "concurrency_limit",
  "profile_model_missing", "profile_protocol_unsupported", "profile_reasoning_unsupported",
  "profile_login_pending", "profile_login_required", "profile_login_unavailable",
  "profile_output_limit", "profile_context_limit", "profile_credential_unavailable",
  "profile_proxy_unavailable", "profile_headers_invalid", "profile_proxy_invalid", "profile_system_proxy_unavailable", "profile_ca_unavailable", "profile_endpoint_invalid",
  "profile_image_unsupported", "profile_local_model_stopped",
]);

// Classifications come from the server; unknown/older records retain their
// original explanation. Provider prose is never guessed to be an account error.
export function modelErrorMessage(kind, fallback, failure) {
  const retry = failure?.retry;
  let key = ["network", "invalid_response", "timeout", "service_unavailable"].includes(kind) && streamFailureKey(failure?.reason);
  if (kind === "timeout" && retry?.decision === "stream_exhausted") key = "model.error.stream_timeout_exhausted";
  else if (kind === "timeout" && retry?.decision === "stream_disabled") key = "model.error.stream_timeout_disabled";
  else if (kind === "service_unavailable" && retry?.decision === "unclassified_stream") key = "model.error.stream_unclassified";
  let message = key ? t(key, {}, fallback) : kinds.has(kind) ? t(`model.error.${kind}`, {}, fallback) : fallback;
  if (key && Number.isSafeInteger(retry?.stream_used) && retry.stream_used > 0)
    message += " " + t("model.error.stream_retried", { count: retry.stream_used });
  const id = failure?.request_id;
  return id && /^[a-zA-Z0-9_.:-]{1,159}$/.test(id) ? message + " " + t("model.error.receipt", { id }) : message;
}

const titles = {
  repeated_results: "taskStopped", mdo_task_call_limit: "taskStopped",
  daily_token_limit: "allowance", quota_exceeded: "allowance",
  minute_request_limit: "requestQuota", daily_request_limit: "requestQuota", global_daily_request_limit: "requestQuota",
  service_quota_exceeded: "allowance", insufficient_balance: "balance",
  daily_spending_limit: "spendingLimit",
  login_required: "signIn", authentication_failed: "access",
  profile_login_pending: "pending", profile_login_required: "signIn", profile_login_unavailable: "temporary",
  membership_required: "access", permission_denied: "access",
  account_restricted: "access", service_configuration: "access",
  request_pending: "pending", request_unconfirmed: "pending", context_limit: "requestLimit",
  request_too_large: "requestLimit", output_limit: "outputLimit",
  context_compaction: "compaction", partial_length: "outputLimit",
  unsafe_tool_response: "toolBlocked", invalid_tool_arguments: "toolBlocked", content_filter: "declined",
  model_changed: "configuration", model_unavailable: "configuration",
  invalid_request: "configuration", request_configuration: "configuration",
  profile_model_missing: "configuration", profile_protocol_unsupported: "configuration",
  profile_reasoning_unsupported: "configuration", profile_output_limit: "configuration",
  profile_context_limit: "configuration", profile_credential_unavailable: "configuration",
  profile_proxy_unavailable: "configuration", profile_headers_invalid: "configuration", profile_proxy_invalid: "configuration", profile_system_proxy_unavailable: "configuration", profile_ca_unavailable: "configuration",
  profile_endpoint_invalid: "configuration",
  profile_image_unsupported: "configuration", profile_local_model_stopped: "configuration",
};

export function modelErrorTitle(kind, fallback) {
  return kinds.has(kind)
    ? t(`model.errorTitle.${titles[kind] || "temporary"}`, {}, fallback)
    : fallback;
}

import { element } from "../../utils/dom.js";
import { currentLocale, t } from "../../i18n.js";
import { modelErrorMessage } from "../../utils/model-errors.js";

const waitTitles = {
  waiting_network: "network", waiting_resource: "resource", recovering_resource: "resource",
  waiting_account: "account", waiting_allowance: "allowance", waiting_rate_limit: "rateLimit",
  waiting_quota_reset: "quotaReset", waiting_request_limit: "requestLimit",
  waiting_model: "model", waiting_response: "response", waiting_forbidden: "forbidden", waiting_storage: "storage", waiting_context: "context",
  waiting_compaction: "compaction", waiting_callback: "callback",
  waiting_verification: "verification", waiting_tools: "tools",
  waiting_delegate: "delegate",
};
const conditionWaits = new Set(["waiting_model", "waiting_allowance", "waiting_context"]);

export function modelWaitKey(state) {
  if (state === "retrying") return "model.retry.temporary";
  return Object.hasOwn(waitTitles, state) ? `recovery.waiting.${waitTitles[state]}` : "";
}

export function modelRetryCopy(item, now = Date.now()) {
  const status = Number(item.httpStatus || 0);
  const limited = item.errorKind === "rate_limited" || status === 429;
  const waitKind = item.waitKind || item.errorKind;
  const waiting = item.retryWaiting && modelWaitKey(waitKind);
  const title = waiting ? t(waiting)
    : limited
    ? t("model.retry.rateLimited", {}, "模型服务暂时限流，正在重试…")
    : item.errorKind === "timeout"
      ? t("model.retry.timeout", {}, "模型请求超时，正在重试…")
      : item.errorKind === "network"
        ? t("model.retry.network", {}, "模型连接暂时中断，正在重试…")
        : t("model.retry.temporary", {}, "模型请求暂时失败，正在重试…");
  const seconds = Math.max(0, Math.ceil((item.retryAt - now) / 1000));
  if (waiting && waitKind === "waiting_tools") {
    return { title, detail: seconds > 0 ? t("recovery.tools.delay", { seconds }) : t("recovery.tools.continue") };
  }
  const attempts = Math.max(0, Number(item.attempts) || 0);
  // Timed reconnects already describe the next step. Terminal error copy
  // would incorrectly tell the user to manually continue a running task.
  const automatic = waitKind === "waiting_network" || waitKind === "waiting_response" ||
    waitKind === "waiting_compaction" || waitKind === "waiting_verification" ||
    (waitKind === "waiting_rate_limit" && item.errorKind === "rate_limited");
  const reason = item.retryWaiting && !automatic && waitKind !== "waiting_forbidden" &&
      (item.waitKind || item.errorKind === "concurrency_limit" || item.errorKind === "upstream_rate_limited")
    ? modelErrorMessage(item.errorKind, "") : "";
  const needsChange = conditionWaits.has(waitKind) ||
    (waitKind === "waiting_account" && item.errorKind === "profile_login_required");
  const progress = needsChange && item.retryWaiting
    ? t("recovery.waiting.condition")
    : item.retryWaiting && seconds > 0
    ? t("model.retry.waiting", { attempts, seconds }, `已尝试 ${attempts} 次，${seconds} 秒后再次尝试`)
    : item.retryWaiting
      ? t("model.retry.scheduled", { attempts }, `已尝试 ${attempts} 次，即将再次尝试…`)
      : t("model.retry.connecting", { attempt: attempts + 1 }, `正在进行第 ${attempts + 1} 次尝试…`);
  const requestSize = status === 403 && item.requestBytes > 0
    ? t("model.retry.requestSize", { bytes: new Intl.NumberFormat(currentLocale()).format(item.requestBytes) }) : "";
  return { title: status ? `${title} (${status})` : title,
    detail: [reason, progress, requestSize].filter(Boolean).join(" ") };
}

export function modelRetryNode(item) {
  const copy = modelRetryCopy(item);
  return element("li", { className: "timeline-item model-retry-notice", attrs: {
    "data-kind": "retry", "data-state": "running", "data-model-retry": "",
    "data-retry-at": String(item.retryAt), "data-retry-waiting": String(item.retryWaiting),
    "data-retry-attempts": String(item.attempts), role: "status", "aria-live": "polite",
    "data-retry-kind": item.errorKind || "", "data-wait-kind": item.waitKind || "",
    "data-retry-status": String(item.httpStatus), "data-retry-request-bytes": String(item.requestBytes),
  } }, [element("span", { className: "model-retry-dot", attrs: { "aria-hidden": "true" } }),
    element("div", {}, [element("div", { className: "model-retry-title", text: copy.title }),
      element("div", { className: "model-retry-detail", text: copy.detail,
        attrs: { "aria-live": "off" } })])]);
}

// Remain visible in a collapsed tool group, with the same countdown contract.
export function modelRetryInlineNode(item) {
  const copy = modelRetryCopy(item);
  return element("span", { className: "conversation-process-retry", attrs: {
    "data-model-retry": "", "data-retry-at": String(item.retryAt),
    "data-retry-waiting": String(item.retryWaiting), "data-retry-attempts": String(item.attempts),
    "data-retry-kind": item.errorKind || "", "data-wait-kind": item.waitKind || "",
    "data-retry-status": String(item.httpStatus), "data-retry-request-bytes": String(item.requestBytes),
    role: "status", "aria-live": "polite",
  } }, [element("span", { className: "model-retry-title", text: copy.title }),
    element("span", { className: "model-retry-detail", text: copy.detail, attrs: { "aria-live": "off" } })]);
}

export function updateModelRetryCountdowns(container, now = Date.now()) {
  const notices = container.querySelectorAll("[data-model-retry]");
  for (const node of notices) {
    const copy = modelRetryCopy({ errorKind: node.dataset.retryKind, waitKind: node.dataset.waitKind,
      httpStatus: Number(node.dataset.retryStatus), requestBytes: Number(node.dataset.retryRequestBytes),
      retryAt: Number(node.dataset.retryAt),
      retryWaiting: node.dataset.retryWaiting === "true", attempts: Number(node.dataset.retryAttempts) }, now);
    const detail = node.querySelector(".model-retry-detail");
    if (detail && detail.textContent !== copy.detail) detail.textContent = copy.detail;
  }
  return notices.length;
}

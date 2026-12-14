import { uiMessage } from "../../i18n.js";
import { mcpFailureMessage } from "../../state/resource-operation.js";

export function mcpActivationLabel(item) {
  const state=item.enabled===false?"disabled":item.state||"starting";
  if(state==="ready"&&Number.isInteger(item.tool_count))
    return uiMessage("mcpActivation.readyTools",{count:item.tool_count},"已连接 · {count} 个工具");
  if((state==="waiting"||state==="starting")&&item.retry_after_seconds>0)
    return uiMessage("mcpActivation.retryIn",{seconds:item.retry_after_seconds},"暂时离线 · {seconds} 秒后重试");
  const fallback={starting:"正在连接…",waiting:"暂时离线 · 自动重试",ready:"可用",disconnected:"待连接",needs_configuration:"需要配置",needs_authorization:"需要登录",needs_approval:"需要确认",unsupported:"不支持此设备",disabled:"已停用",failed:"连接失败"};
  return uiMessage(`mcpActivation.${state}`,{},fallback[state]||fallback.failed);
}
export function mcpActivationAction(item) {
  if(!item.enabled)return null;
  if(item.state==="failed"&&["mcp_program_unavailable","mcp_directory_unavailable","mcp_sse_endpoint","mcp_dependency_missing","mcp_stdio_preamble"].includes(item.error_code))return "configure";
  if(item.state==="starting"&&item.retry_after_seconds>0)return "retry";
  return ({needs_configuration:"configure",needs_approval:"configure",needs_authorization:"authorize",failed:"retry",waiting:"retry",disconnected:"retry"})[item.state]||null;
}

export function mcpActivationDetails(item) {
  if (item.enabled === false) return "";
  if (item.state === "ready") {
    return [item.active_transport, item.negotiated_protocol && "MCP " + item.negotiated_protocol,
      item.catalog_at_limit ? uiMessage("mcpActivation.atLimit", {}, "已达到工具数量上限，可按名称筛选工具或提高上限。") : ""
    ].filter(Boolean).join(" · ");
  }
  const message = item.http_status === 429 ?
    uiMessage("mcpActivation.busy", {}, "服务正在限流，请稍后重试。") :
    item.state === "needs_authorization" ?
    uiMessage("ui.resourceOperation.completeServerAuthorizationInMcpSettingsAndCheckPermissions", {}, "请在 MCP 设置中完成该服务器授权，并检查权限配置。") :
    item.error_code ? mcpFailureMessage(item) : item.activation_error || "";
  if (!message) return "";
  const metadata = [item.http_status >= 400 ? `HTTP ${item.http_status}` : "",
    item.attempt > 0 ? String(uiMessage("mcpActivation.attempt", { count: item.attempt }, "第 {count} 次尝试")) : ""].filter(Boolean);
  return metadata.length ? `${message} · ${metadata.join(" · ")}` : message;
}

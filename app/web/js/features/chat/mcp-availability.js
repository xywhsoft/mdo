import { setUiText, uiMessage } from "../../i18n.js";
import { api } from "../../api/client.js";
import { subscribeTarget, targetState } from "../../api/target.js";
import { openLayer } from "../../components/layers.js";
import { element, errorMessage } from "../../utils/dom.js";
import { mcpActivationDetails, mcpActivationLabel } from "../settings/mcp-activation.js";

const label = (key, fallback, params = {}) => uiMessage(`mcpAvailability.${key}`, params, fallback);

export function mcpRoleRows(availability, connections) {
  const byId = new Map(connections.map(connection => [connection.id, connection]));
  return availability.map(row => {
    const connection = byId.get(row.id);
    const status = { state: "disconnected", enabled: connection?.enabled, ...connection?.activation };
    return { ...row, status, usable: !row.restriction && status.state === "ready" };
  });
}

export async function openMcpAvailability({ agent, project, navigation }) {
  const target = targetState().selected?.id;
  const route = navigation.get();
  const close = () => view.dispose();
  let stopTarget, stopRoute;
  const view = openLayer({ title: label("title", "会话 MCP"), icon: "globe", width: "44rem", height: "80%",
    onClosed() { stopTarget?.(); stopRoute?.(); } });
  view.element.classList.add("extension-authoring");
  const current = () => !view.signal.aborted && target === targetState().selected?.id;
  stopTarget = subscribeTarget(() => { if (!current()) close(); });
  stopRoute = navigation.subscribe(next => {
    if (next.view !== route.view || next.sessionId !== route.sessionId || next.projectId !== route.projectId) close();
  });
  const options = { signal: view.signal };
  const rows = element("div", { className: "extension-form" });
  const summary = element("p", { attrs: { role: "status" } });
  const select = element("select", { attrs: { "aria-label": label("role", "查看角色") } });
  const device = targetState().selected?.name || uiMessage("devices.local", {}, "本机");
  view.body.append(element("p", { className: "extension-help", text: uiMessage("mcpQuick.device", { name: device }, "运行设备：{name}") }),
    element("label", { className: "extension-field" }, [element("span", { text: label("role", "查看角色") }), select]),
    summary, rows);

  function settings(kind, id) {
    close();
    navigation.openSettings(kind);
    if (id) window.dispatchEvent(new CustomEvent("mdo-open-resource", { detail: { kind, id, connection: kind === "mcp" } }));
  }
  const button = (text, action) => {
    const control = element("button", { text, className: "secondary-button", attrs: { type: "button" } });
    control.addEventListener("click", () => void action());
    return control;
  };
  let roles = [];
  let request = 0;
  async function load() {
    if (!current()) return;
    const serial = ++request;
    const id = select.value || agent;
    rows.replaceChildren();
    setUiText(summary, label("loading", "正在读取当前角色可用的 MCP…"));
    try {
      const [availability, connections] = await Promise.all([
        api.get(`/mcp/availability/${encodeURIComponent(id)}?project=${encodeURIComponent(project)}`, options),
        api.get("/mcp/connections", options)
      ]);
      if (!current() || serial !== request) return;
      const entries = mcpRoleRows(availability.data, connections.data);
      const count = entries.filter(item => item.usable).length;
      setUiText(summary, label("summary", "当前角色已发现可用服务 {count} 个。具体调用仍受任务权限和父角色约束。", { count }));
      if (!entries.length) rows.append(element("p", { text: label("empty", "此设备还没有 MCP 连接。") }));
      for (const item of entries) {
        const reason = ({
          project: label("project", "此项目未启用该服务，或连接属于其他项目。"),
          role: label("excluded", "此角色未选用该服务。"),
          discovery: label("discovery", "此角色未开放 MCP 工具发现或加载。"),
          dependencies: label("dependencies", "服务依赖或项目绑定尚未就绪。")
        })[item.restriction];
        const detail = mcpActivationDetails(item.status);
        const card = element("article", { className: "resource-card" }, [
          element("h3", { text: item.name }),
          element("p", { text: mcpActivationLabel(item.status) }),
          reason ? element("small", { text: reason }) : null,
          detail ? element("small", { text: detail }) : null
        ]);
        const role = roles.find(candidate => candidate.id === id);
        if (["discovery", "role"].includes(item.restriction)) {
          const subagent = id.startsWith("subagent.");
          const alias = id.slice(id.indexOf(".") + 1);
          card.append(button(label("roleSettings", "打开角色设置"), () => settings(subagent ? "subagents" : "agents", role?.extension_id || alias)));
        } else if (item.extension_id) {
          card.append(button(label("serviceSettings", "打开服务配置"), () => settings("mcp", item.extension_id)));
        }
        rows.append(card);
      }
    } catch (error) {
      if (current() && serial === request && error.name !== "AbortError") setUiText(summary, errorMessage(error));
    }
  }
  view.footer.append(button(label("settings", "MCP 设置"), () => settings("mcp")),
    button(uiMessage("resource.refresh", {}, "刷新"), load), button(uiMessage("context.close", {}, "关闭"), close));
  select.append(element("option", { text: agent, attrs: { value: agent } }));
  select.value = agent;
  select.addEventListener("change", () => void load());
  void api.get("/agents", options).then(response => {
    if (!current()) return;
    roles = response.data.items;
    const selected = select.value;
    select.replaceChildren(element("option", { text: roles.find(role => role.id === agent)?.name || agent, attrs: { value: agent } }));
    for (const role of roles)
      if (role.id !== agent && role.id.startsWith("subagent.") && (role.flags & 2))
        select.append(element("option", { text: role.name || role.id, attrs: { value: role.id } }));
    select.value = selected;
  }).catch(() => {});
  await load();
}

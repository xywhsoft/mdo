import { readMcpDocument, normalizeMcpSource } from "./mcp-import.js";
import { t } from "../../i18n.js";
import { newMcpTemplate } from "./mcp-template.js";

const object = value => value !== null && typeof value === "object" && !Array.isArray(value);
const textSize = value => new TextEncoder().encode(value).length;
const validText = value => typeof value === "string" && !/[\x00-\x1f]/.test(value) && textSize(value) <= 4096;
const reservedHeader = /^(host|content-type|accept|content-length|transfer-encoding|connection|mcp-.*)$/i;

export function mcpEndpoint(address, allowLan = false) {
  const message = () => t("mcpQuick.addressInvalid", {}, "请使用 HTTPS 地址（本机回环可用 HTTP），并去除用户名、密码及片段。");
  let url;
  try {
    url = new URL(address.trim());
  } catch {
    throw Error(message());
  }
  if (allowLan) {
    const raw = /^http:\/\/([0-9.]+)(?::[0-9]+)?(?:\/|$)/i.exec(address.trim());
    if (!raw || raw[1] !== url.hostname || !/^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/.test(url.hostname) ||
        /[?#\\]/.test(address) || textSize(url.href) > 4096)
      throw Error(t("mcpQuick.lanInvalid", {}, "内网 HTTP 仅支持私有 IPv4 地址，不允许查询参数、凭据或自定义请求头。"));
    return url;
  }
  const loopback = ["localhost", "127.0.0.1", "[::1]"].includes(url.hostname);
  if ((url.protocol !== "https:" && !(loopback && url.protocol === "http:")) ||
      url.username || url.password || url.hash || textSize(url.href) > 4096)
    throw Error(message());
  return url;
}

export const protocolRevisions = Object.freeze([
  "auto", "2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05",
]);

export function mcpConnectionDraft(name, source, id, variables = {}, envFile, allowLan = false) {
  source = normalizeMcpSource(source, variables, envFile);
  if (!object(source)) throw Error(t("mcpQuick.objectRequired", {}, "服务配置必须是 JSON 对象。"));
  const unknown = Object.keys(source).find(key => !["name", "type", "url", "command", "args", "cwd", "headers", "env", "timeoutMs", "startupMs", "requestMs", "protocolVersion", "protocol_version", "enabled_tools", "disabled_tools", "oauth", "auth"].includes(key));
  if (unknown) throw Error(t("mcpQuick.unknownField", { field: unknown }, "不支持配置项 {field}。"));
  const http = Object.hasOwn(source, "url");
  if (http === Object.hasOwn(source, "command") ||
      (source.type != null && !(http ? ["http", "streamable-http", "sse"] : ["stdio"]).includes(source.type)))
    throw Error(t("mcpQuick.transportInvalid", {}, "请选择 Streamable HTTP、SSE 或本地程序，并检查对应的连接参数。"));

  const endpoint = http ? mcpEndpoint(String(source.url ?? ""), allowLan) : null;
  name = String(name || source.name || endpoint?.hostname || source.command || "").trim();
  if (!name || textSize(name) > 128 || /[\x00-\x1f]/.test(name))
    throw Error(t("mcpQuick.nameInvalid", {}, "请输入有效的服务名称（最多 128 字节）。"));
  const template = newMcpTemplate(id);
  template.inputs = [];
  const config = template.variants[0].config;
  config.name = name;
  const values = {};
  const secrets = {};
  function input(id, value, label, secret = false) {
    if (secret && Object.keys(secrets).length >= 32)
      throw Error(t("mcpQuick.pairLimit", {}, "最多 32 个请求头或环境变量，请求头名称不能重复。"));
    if (!validText(value) || (secret && !value) || template.inputs.length >= 292)
      throw Error(t("mcpQuick.inputInvalid", { field: label }, "参数 {field} 无效，单值最多 4 KiB，每项连接最多 292 个输入。"));
    // Device values never become template defaults or appear in a distributable ZIP.
    template.inputs.push({ id, type: "text", label, description: "", required: value !== "", secret });
    (secret ? secrets : values)[id] = value;
    return secret ? `input:${id}` : { input: id };
  }
  function pairs(sourcePairs, prefix, header) {
    if (sourcePairs === undefined) return [];
    if (!object(sourcePairs)) throw Error(t("mcpQuick.objectRequired", {}, "请求头和环境变量必须是 JSON 对象。"));
    const keys = Object.keys(sourcePairs);
    if (keys.length > 32 || header && new Set(keys.map(key => key.toLowerCase())).size !== keys.length)
      throw Error(t("mcpQuick.pairLimit", {}, "最多 32 个请求头或环境变量，请求头名称不能重复。"));
    return Object.entries(sourcePairs).map(([key, value], index) => {
      if (!(header ? /^[!#$%&'*+.^_`|~0-9A-Za-z-]{1,128}$/ : /^[A-Za-z_][A-Za-z0-9_]{0,127}$/).test(key) ||
          (header && reservedHeader.test(key)) ||
          (typeof value === "string" && /\$\{[^}]+\}/.test(value)))
        throw Error(t("mcpQuick.variableInvalid", { field: key }, "请检查 {field} 的名称，并把变量占位符替换为实际值。"));
      return { name: key, secret_ref: input(`${prefix}-${index+1}`, value, key, true) };
    });
  }

  if (http) {
    if (source.args !== undefined || source.cwd !== undefined || source.env !== undefined)
      throw Error(t("mcpQuick.mixedTransport", {}, "请将本地程序参数和 HTTP 服务分开配置。"));
    const headers = pairs(source.headers, "header", true);
    if (allowLan && (headers.length || source.oauth || source.auth))
      throw Error(t("mcpQuick.lanInvalid", {}, "内网 HTTP 仅支持私有 IPv4 地址，不允许查询参数、凭据或自定义请求头。"));
    const legacy = source.type === "sse" || (!source.type && /\/sse\/?$/.test(endpoint.pathname));
    config.transport = { type: allowLan ? "lan-http" : legacy ? "sse" : "streamable-http", endpoint: input("endpoint", endpoint.href, t("ui.mcpTemplate.serviceUrl", {}, "服务地址")), headers };
    const oauth = allowLan ? false : source.oauth ?? source.auth;
    // OAuth discovery is deferred until a protected resource challenges the connection.
    const staticAuthorization = headers.some(header => header.name.toLowerCase() === "authorization");
    if (staticAuthorization && oauth !== undefined && oauth !== false)
      throw Error(t("mcpQuick.authConflict", {}, "请选择 OAuth 或 Authorization 请求头中的一种。"));
    if (oauth !== false && !staticAuthorization) {
      if (oauth !== undefined && oauth !== true && !object(oauth))
        throw Error(t("mcpQuick.objectRequired", {}, "OAuth 配置必须是 JSON 对象。"));
      const fields = oauth === true || oauth === undefined ? {} : oauth;
      const allowed = ["client_id", "CLIENT_ID", "client_secret", "CLIENT_SECRET", "scope"];
      const unsupported = Object.keys(fields).find(key => !allowed.includes(key));
      if (unsupported) throw Error(t("mcpQuick.unknownField", { field: unsupported }, "不支持配置项 {field}。"));
      config.oauth = oauth === undefined ? { enabled: true, on_challenge: true } : { enabled: true };
      const client = fields.client_id ?? fields.CLIENT_ID, secret = fields.client_secret ?? fields.CLIENT_SECRET;
      if (client) config.oauth.client_id = input("client-id", client, "OAuth Client ID");
      if (secret) config.oauth.client_secret_ref = input("client-secret", secret, "OAuth Client Secret", true);
      if (fields.scope) config.oauth.scope = input("oauth-scope", fields.scope, "OAuth Scope");
    }
    if (!allowLan && !staticAuthorization && (oauth === undefined || oauth === false) && template.inputs.length < 32) {
      // The same private connection can switch to an API key after an HTTP 401.
      template.inputs.push({ id: "authorization", type: "text", label: "Authorization",
        description: t("mcpQuick.authorizationHelp", {}, "选填，填写完整的请求头值，例如 Bearer <token>。"), required: false, secret: true });
      headers.push({ name: "Authorization", secret_ref: "input:authorization" });
    }
  } else {
    if (source.headers !== undefined || source.oauth !== undefined || source.auth !== undefined)
      throw Error(t("mcpQuick.mixedTransport", {}, "请将本地程序参数和 HTTP 服务分开配置。"));
    if (!validText(source.command) || !source.command.trim() || !Array.isArray(source.args ?? []))
      throw Error(t("mcpQuick.programInvalid", {}, "请填写可执行程序，参数按顺序逐项填写。"));
    if (source.args?.length > 256) throw Error(t("mcpQuick.argvLimit", {}, "启动参数最多 256 项。"));
    const argumentsList = (source.args ?? []).map((argument, index) =>
      input(`argument-${index+1}`, argument, t("mcpQuick.argumentN", { number: index+1 }, "参数 {number}")));
    config.transport = { type: "stdio", program: input("program", source.command.trim(), t("mcpQuick.program", {}, "可执行程序")),
      arguments: argumentsList, environment: pairs(source.env, "env", false), inherit_environment: false };
    template.variants[0].label = t("mcpQuick.localProgram", {}, "本地程序");
    if (source.cwd) config.transport.working_directory = input("working-directory", source.cwd, t("mcpQuick.workingDirectory", {}, "工作目录"));
    config.security.default_effects = ["process"];
  }
  const revisions = ["protocolVersion", "protocol_version"].filter(key => Object.hasOwn(source, key));
  if (revisions.length) {
    const value = source[revisions[0]];
    if (!protocolRevisions.includes(value) || revisions.some(key => source[key] !== value) ||
        (config.transport.type === "sse" && !["auto", "2024-11-05"].includes(value)))
      throw Error(t("mcpQuick.invalidRevision"));
    config.protocol_version = value;
  }
  if (source.timeoutMs !== undefined) {
    if (!Number.isInteger(source.timeoutMs) || source.timeoutMs < 100 || source.timeoutMs > 300000)
      throw Error(t("mcpQuick.timeoutInvalid", {}, "连接超时必须是 100 至 300000 毫秒的整数。"));
    config.startup_timeout_ms = source.timeoutMs;
    config.request_timeout_ms = source.timeoutMs;
  }
  for (const [from, to] of [["startupMs", "startup_timeout_ms"], ["requestMs", "request_timeout_ms"]]) {
    if (source[from] === undefined) continue;
    if (!Number.isInteger(source[from]) || source[from] < 100 || source[from] > (from === "requestMs" ? 600000 : 300000))
      throw Error(t("mcpQuick.timeoutRange", {}, "启动超时范围为 100 至 300000 毫秒，调用超时范围为 100 至 600000 毫秒。"));
    config[to] = source[from];
  }
  for (const [from, to] of [["enabled_tools", "allow"], ["disabled_tools", "deny"]]) {
    const list = source[from];
    if (list === undefined) continue;
    if (!Array.isArray(list) || list.length > 256 || list.some(v => !validText(v) || !v || textSize(v) > 256) || (to === "allow" && !list.length))
      throw Error(t("mcpQuick.toolsInvalid", {}, "请检查工具列表，允许列表不能为空。"));
    config.tools[to] = [...new Set(list)];
  }
  return { name, template, values, secrets, transport: config.transport.type };
}

export function parseMcpConnectionImport(text) {
  if (textSize(text) > 131072) throw Error(t("mcpQuick.importSize", {}, "单次导入的配置最多 128 KiB。"));
  const raw = readMcpDocument(text);
  if (!object(raw)) throw Error(t("mcpQuick.objectRequired", {}, "服务配置必须是 JSON 对象。"));
  const group = raw.mcpServers ?? raw.servers ??
    (Object.hasOwn(raw, "url") || Object.hasOwn(raw, "command") ? { [raw.name || ""]: raw } : raw);
  if (!object(group) || !Object.keys(group).length || Object.keys(group).length > 32)
    throw Error(t("mcpQuick.importCount", {}, "每次可导入 1 至 32 个 MCP 服务。"));
  return Object.entries(group).map(([name, source]) => ({ name, source }));
}

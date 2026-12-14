import { t } from "../../i18n.js";

const bad = () => { throw Error(t("mcpQuick.syntax", {}, "请检查配置格式、引号和参数。仅支持单条启动命令。")); };
const safe = key => !["__proto__", "constructor", "prototype"].includes(key);
function put(object, key, value) {
  if (!safe(key) || Object.hasOwn(object, key)) bad();
  object[key] = value;
}

// Preserve quotes, empty argv entries and Windows paths. Never evaluate a shell.
export function splitMcpCommand(text) {
  const args = [];
  let quote = "", word = "", started = false;
  for (let i = 0; i < text.length; ++i) {
    const c = text[i], next = text[i+1];
    if (/[\r\n\0]/.test(c) || (!quote && /[|;&<>`]/.test(c)) || c === "$" && next === "(") bad();
    if (quote && c === quote) { quote = ""; continue; }
    if (!quote && (c === '"' || c === "'")) { quote = c; started = true; continue; }
    if (!quote && /\s/.test(c)) {
      if (started) args.push(word);
      started = false; word = "";
      continue;
    }
    if (c === "\\" && quote !== "'" && (next === '"' || !quote && next === " ")) ++i;
    word += text[i]; started = true;
  }
  if (quote) bad();
  if (started) args.push(word);
  if (!args[0] || args.length > 257) bad();
  return { command: args[0], args: args.slice(1) };
}

function jsonc(text) {
  // Remove comments and trailing commas only outside strings.
  let s = "", quoted = false, comma = -1;
  for (let i = 0; i < text.length; ++i) {
    const c = text[i];
    if (quoted) {
      s += c;
      if (c === "\\") s += text[++i];
      else if (c === '"') quoted = false;
      continue;
    }
    if (c === "/" && text[i+1] === "/") {
      i = text.indexOf("\n", i);
      if (i < 0) break;
      s += " "; continue;
    }
    if (c === "/" && text[i+1] === "*") {
      i = text.indexOf("*/", i+2);
      if (i < 0) bad();
      ++i; s += " "; continue;
    }
    if (comma >= 0 && (c === "}" || c === "]")) s = s.slice(0, comma);
    if (!/\s/.test(c)) comma = c === "," ? s.length : -1;
    if (c === '"') quoted = true;
    s += c;
  }
  try { return JSON.parse(s); } catch { bad(); }
}

// Deliberately parse only the mcp_servers subtree. Values are literals, arrays
// and inline tables. Unsupported TOML fails closed instead of losing an option.
function codex(text) {
  const servers = Object.create(null);
  let pos = 0, current = null;
  function space() {
    while (pos < text.length) {
      if (text[pos] === "#") while (pos < text.length && text[pos] !== "\n") ++pos;
      else if (/\s/.test(text[pos])) ++pos;
      else break;
    }
  }
  function expect(c) { space(); if (text[pos++] !== c) bad(); }
  function literal(key = false) {
    space();
    const start = pos, q = text[pos];
    if (q === "'" || q === '"') {
      ++pos;
      while (pos < text.length && text[pos] !== q) {
        if (text[pos] === "\n") bad();
        if (q === '"' && text[pos] === "\\") ++pos;
        ++pos;
      }
      if (text[pos++] !== q) bad();
      if (q === "'") return text.slice(start+1, pos-1);
      try { return JSON.parse(text.slice(start, pos)); } catch { bad(); }
    }
    while (pos < text.length && (key ? /[\w-]/ : /[\w.+-]/).test(text[pos])) ++pos;
    const token = text.slice(start, pos);
    if (key && token) return token;
    if (/^(true|false|-?\d+(\.\d+)?)$/.test(token)) return JSON.parse(token);
    bad();
  }
  function value(depth = 0) {
    if (depth > 12) bad();
    space();
    const array = text[pos] === "[";
    if (!array && text[pos] !== "{") return literal();
    const result = array ? [] : {}, end = array ? "]" : "}";
    ++pos; space();
    while (text[pos] !== end) {
      if (array) result.push(value(depth+1));
      else { const key = literal(true); expect("="); put(result, key, value(depth+1)); }
      space();
      if (text[pos] !== end) { expect(","); space(); }
    }
    ++pos;
    return result;
  }
  while (pos < text.length) {
    space();
    if (pos === text.length) break;
    if (text[pos] === "[" && /^\[\s*mcp_servers\s*\./.test(text.slice(pos))) {
      ++pos; literal(true); expect(".");
      const name = literal(true);
      if (!name || !safe(name)) bad();
      current = servers[name] ??= {};
      space();
      if (text[pos] === ".") {
        ++pos;
        const key = literal(true);
        put(current, key, {}); current = current[key];
      }
      expect("]");
    } else if (text[pos] === "[" || !current) {
      current = null;
      while (pos < text.length && text[pos] !== "\n") ++pos;
    } else {
      const key = literal(true); expect("="); put(current, key, value());
    }
  }
  return { mcpServers: servers };
}

export function readMcpDocument(text) {
  text = text.replace(/^\uFEFF/, "").trim();
  if (text.startsWith("{") || /^\/[/\*]/.test(text)) return jsonc(text);
  if (/^\s*\[\s*mcp_servers\s*\./m.test(text)) return codex(text);
  if (/^https?:\/\//i.test(text)) return { url: text };
  if (/^[\[#]/.test(text)) bad();
  return splitMcpCommand(text);
}

export function parseMcpEnv(text) {
  const result = {};
  for (let line of text.split(/\r?\n/)) {
    line = line.trim();
    if (!line || line.startsWith("#")) continue;
    const match = /^(?:export\s+)?([A-Za-z_]\w*)\s*=\s*(.*)$/.exec(line);
    if (!match) bad();
    let v = match[2];
    if (/^["']/.test(v)) {
      if (v.length < 2 || v.at(-1) !== v[0]) bad();
      v = v.slice(1,-1);
    } else v = v.replace(/\s+#.*$/, "").trim();
    put(result, match[1], v);
  }
  return result;
}

export function normalizeMcpSource(raw, variables = {}, envFile) {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) bad();
  const source = { ...raw };
  const missing = key => { throw Error(t("mcpQuick.missingVariable", { key }, "请在导入变量中填写 {key}。")); };
  const replace = (v, secret = false) => typeof v !== "string" ? v :
    v.replace(/\$\{(?:(?:env|input):)?([\w.-]+)(?::-([^}]*))?\}/g, (_, name, fallback) => {
      if (secret && Object.hasOwn(variables, name)) return variables[name];
      if (!secret && name === "workspaceFolder" && Object.hasOwn(variables, name)) return variables[name];
      if (fallback !== undefined && !secret) return fallback;
      if (!secret) throw Error(t("mcpQuick.privateOnly", { key: name }, "请将变量 {key} 放在环境变量或请求头中，避免保存到普通参数。"));
      return fallback ?? missing(name);
    });
  function bindings(v) {
    if (!v || typeof v !== "object" || Array.isArray(v)) bad();
    return Object.fromEntries(Object.entries(v).map(([k, val]) => [k, replace(val, true)]));
  }
  for (const k of ["command", "url", "cwd"]) if (source[k] !== undefined) source[k] = replace(source[k]);
  if (Array.isArray(source.args)) source.args = source.args.map(v => replace(v));
  if (source.envFile !== undefined && !envFile) throw Error(t("mcpQuick.envNeeded", {}, "请手动选择配置对应的 .env 文件。"));
  if (source.env !== undefined || source.env_vars !== undefined || source.envFile !== undefined) {
    const env = bindings(source.env ?? {});
    if (source.env_vars !== undefined && !Array.isArray(source.env_vars)) bad();
    for (const key of source.env_vars ?? []) put(env, key, Object.hasOwn(variables, key) ? variables[key] : missing(key));
    source.env = { ...(source.envFile !== undefined ? envFile : {}), ...env };
  }
  if (source.headers || source.http_headers || source.env_http_headers || source.bearer_token_env_var) {
    const headers = bindings(source.headers ?? {});
    for (const [k,v] of Object.entries(bindings(source.http_headers ?? {}))) put(headers, k, v);
    for (const [k,v] of Object.entries(source.env_http_headers ?? {}))
      put(headers, k, Object.hasOwn(variables,v) ? variables[v] : missing(v));
    const key = source.bearer_token_env_var;
    if (key) put(headers, "Authorization", "Bearer " + (Object.hasOwn(variables,key) ? variables[key] : missing(key)));
    source.headers = headers;
  }
  if (source.timeout !== undefined) {
    if (source.timeoutMs !== undefined) bad();
    source.timeoutMs = source.timeout;
  }
  for (const [k, target] of [["startup_timeout_sec","startupMs"],["tool_timeout_sec","requestMs"]])
    if (source[k] !== undefined) {
      if (typeof source[k] !== "number" || source[target] !== undefined) bad();
      source[target] = source[k] * 1000;
    }
  for (const k of ["enabled", "disabled"]) if (source[k] !== undefined && typeof source[k] !== "boolean") bad();
  for (const k of ["env_vars","envFile","http_headers","env_http_headers","bearer_token_env_var","timeout","startup_timeout_sec","tool_timeout_sec","enabled","disabled"]) delete source[k];
  if (typeof source.type === "string") {
    const type = source.type.toLowerCase().replaceAll("_", "-");
    source.type = type === "streamablehttp" ? "streamable-http" : type;
  }
  return source;
}

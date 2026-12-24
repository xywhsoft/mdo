// Recognise references without probing the filesystem while a reply streams.
// Explicit Markdown destinations are parsed separately as URLs. Here % is literal.
const commonName = /^(?:Makefile|Dockerfile|CMakeLists\.txt|LICENSE|README|\.gitignore|\.env(?:\.\w+)?|[^/]+\.(?:md|txt|rst|pdf|docx?|xlsx?|csv|log|jsonl?|toml|ya?ml|xml|ini|cfg|conf|html?|css|scss|jsx?|tsx?|vue|mjs|cjs|c|cpp|h|hpp|cs|go|rs|py|java|kt|rb|php|sql|lua|sh|cmd|bat|ps1|exe|apk|zip|png|gif|jpe?g|webp|svg|mp[34]|wav))$/i;
const location = /(?::(\d+)(?::\d+)?|#L(\d+)(?:-L?\d+)?)$/i;

function candidate(value, delimited) {
  if (!value || value.length > 1024 || /[\x00-\x1f\x7f<>"|?*]/.test(value)) return null;
  const suffix = location.exec(value);
  const line = suffix ? Number(suffix[1] || suffix[2]) : 1;
  const path = (suffix ? value.slice(0, suffix.index) : value).replaceAll("\\", "/");
  if (!Number.isSafeInteger(line) || line < 1 || !path || path.includes("//") ||
      path.endsWith("/") || path.replace(/^[a-z]:\//i, "").includes(":") ||
      /(?:^|\/)\.{1,2}$/.test(path) || /^[-~$]/.test(path)) return null;
  const slash = path.indexOf("/");
  if (slash < 0) {
    if (!commonName.test(path) || (!delimited && /\s/.test(path))) return null;
  } else {
    const prefix = path.slice(0, slash);
    if (/\s/.test(prefix) || (prefix !== "." && prefix !== ".." && /[.@]/.test(prefix) &&
        !prefix.startsWith(".") && prefix !== "@uploads")) return null;
    if (!delimited && !/\.[\p{L}\p{N}_-]{1,16}$/u.test(path) && !commonName.test(path.slice(path.lastIndexOf("/") + 1))) return null;
    if (delimited && !/^(?:\/|[a-z]:\/|\.\.?\/)/i.test(path) && !path.slice(slash).includes(".") && !commonName.test(path.slice(path.lastIndexOf("/") + 1))) return null;
  }
  return { kind: "file", path, line };
}

export function* filePaths(text, inline = false) {
  if (inline) {
    if (/^(?:git|cd|cat|ls|type|rm|cp|mv|node|python3?|npm|bash|sh|powershell|pwsh|cmd|curl|echo)\s/i.test(text)) return;
    const address = candidate(text, true);
    if (address) yield { address, start: 0, end: text.length };
    return;
  }
  // Consume whole tokens (including non-file tokens such as URLs) in one pass.
  const tokens = /"[^"\r\n]{1,1024}"|'[^'\r\n]{1,1024}'|“[^”\r\n]{1,1024}”|[^\s"'“”<>()\[\]{}，。；：！？、（）【】,;]+/gu;
  for (const match of text.matchAll(tokens)) {
    if (match[0].length > 1026) continue;
    const quoted = /^["'“]/.test(match[0]);
    const value = quoted ? match[0].slice(1, -1) : match[0].replace(/[.!?]+$/, "");
    const address = candidate(value, quoted);
    if (!address) continue;
    const start = match.index + (quoted ? 1 : 0);
    yield { address, start, end: start + value.length };
  }
}

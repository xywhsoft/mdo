// Only a user gesture can start a lookup. Nothing here reads a tool's output,
// command line or generated file content to guess which file it targeted.
const slash = path => path.replaceAll("\\", "/").replace(/^(\.\/)+/, "");
const secondary = /(?:^|\/)(?:\.work|\.git|node_modules|dist|build|out|target|__pycache__|\.venv|venv|backups?)(?:\/|$)/i;
const unsafe = /^(?:[@~$]|\/)|[:\x00-\x1f\x7f<>|"?*]|(?:^|\/)\.{1,2}(?:\/|$)|\/\/|\/$/;

export function replySuffix(path) {
  const name = slash(path);
  return name && name.length <= 1024 && !unsafe.test(name) ? name : null;
}

// Keep parsed targets across timeline projections. A tool input can be
// replaced as more history arrives. An event ID alone is not a cache key.
export function createFileEvidence(toolFileTarget) {
  const parsed = new Map();
  const projections = new WeakMap();
  let session;
  return (owner, items, changes) => {
    const key = JSON.stringify([owner.projectId, owner.sessionId]);
    if (key !== session) { parsed.clear(); session = key; }
    // The timeline publishes a new projection on history changes. Reuse its
    // evidence for repeated gestures, including when a changes card settles.
    const member = owner.member || "";
    const last = projections.get(items);
    if (last && last.session === key && last.turn === owner.turn && last.member === member &&
        last.changes === changes && last.undo === changes?.undo_state) return last.evidence;
    const current = new Set(), recent = new Set(), modified = new Set();
    if (!owner.turn) return { current, recent, modified };
    for (let i = items.length - 1; i >= 0; i--) {
      const item = items[i];
      if (item.kind !== "tool" || item.state !== "done" || !item.runEpoch || item.runEpoch > owner.turn ||
          item.inputTruncated || !item.inputText || !["read", "write", "edit"].includes(item.role) ||
          (item.executionSource?.member || "") !== member) continue;
      if (item.runEpoch < owner.turn && recent.size >= 128) break;
      let entry = parsed.get(item.inputEventId);
      if (entry?.input !== item.inputText || entry?.role !== item.role) {
        const path = toolFileTarget(item.role, item.inputText, true)?.path;
        entry = { input: item.inputText, role: item.role, path };
        if (item.inputText.length <= 16384) {
          if (parsed.size >= 512) parsed.delete(parsed.keys().next().value);
          parsed.set(item.inputEventId, entry);
        }
      }
      if (entry.path) (item.runEpoch === owner.turn ? current : recent).add(entry.path);
    }
    if (!owner.member && changes?.undo_state !== "done") {
      for (const file of changes?.files || []) {
        if (file.directory || file.external || !file.path || (file.status?.includes("D") && !file.worktree_recreated)) continue;
        modified.add(changes.repository ? slash(changes.repository).replace(/\/$/, "") + "/" + file.path : file.path);
      }
    }
    const evidence = { current, recent, modified };
    projections.set(items, { session: key, turn: owner.turn, member, changes, undo: changes?.undo_state, evidence });
    return evidence;
  };
}

export function replyHints(suffix, reply, { current, modified, recent } = {}) {
  const paths = new Map(), tail = "/" + suffix.toLowerCase();
  for (const [source, group] of Object.entries({ reply, current, modified, recent })) {
    for (const raw of group || []) {
      const path = slash(raw);
      if (path.length > 1024 || !path.toLowerCase().endsWith(tail) || paths.has(path) ||
          /^(?:[@~$]|\/\/)|(?:^|\/)\.\.(?:\/|$)|[\x00-\x1f\x7f]/.test(path)) continue;
      paths.set(path, source);
      if (paths.size > 64) return { paths: [...paths.keys()].slice(0, 64), sources: [...paths.values()].slice(0, 64), incomplete: true };
    }
  }
  return { paths: [...paths.keys()], sources: [...paths.values()] };
}

const priority = ["reply", "current", "modified", "recent", "workspace"];
export function rankReferences(result, hints) {
  const unique = new Map();
  for (const { path, index } of result.items) {
    if (!path || unsafe.test(path)) continue;
    const source = hints.sources[index] || "workspace";
    const auxiliary = secondary.test(path);
    const rank = priority.indexOf(source) + (auxiliary ? priority.length : 0);
    if (!unique.has(path) || unique.get(path).rank > rank)
      unique.set(path, { path, source, rank, auxiliary });
  }
  const choices = [...unique.values()].sort((a, b) => a.rank - b.rank || a.path.localeCompare(b.path));
  const incomplete = Boolean(hints.incomplete || result.incomplete);
  const best = choices[0];
  // Scanning only part of a tree is not proof that a name is unique.
  // Do not silently substitute a backup/build artifact or pick a tied file.
  const automatic = best && !incomplete && !best.auxiliary && best.rank !== choices[1]?.rank;
  return { choices, incomplete, automatic };
}

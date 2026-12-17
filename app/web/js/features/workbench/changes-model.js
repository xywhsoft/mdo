import { t as uiText, uiMessage } from "../../i18n.js";
/** Keep source rows intact; pairing changes presentation, never line identity. */
export function pairDiffRows(rows) {
  const result = [];
  for (let at = 0; at < rows.length;) {
    const row = rows[at];
    if (row.kind === "removed" || row.kind === "added") {
      const removed = [], added = [];
      while (at < rows.length && rows[at].kind === "removed") removed.push(rows[at++]);
      while (at < rows.length && rows[at].kind === "added") added.push(rows[at++]);
      for (let i = 0; i < Math.max(removed.length, added.length); i++) result.push({ left: removed[i], right: added[i] });
    } else { result.push(row.kind === "context" ? { left: row, right: row } : { wide: row }); at++; }
  }
  return result;
}

export function changesTree(files, collapsed = new Set(), query = "") {
  const root = { children: new Map() }, result = [], match = query.trim().toLocaleLowerCase();
  for (const file of files) {
    if (match && !`${file.path} ${file.old_path || ""}`.toLocaleLowerCase().includes(match)) continue;
    const parts = file.path.split("/"); let parent = root, path = "";
    for (let at = 0; at < parts.length; at++) {
      path += (path ? "/" : "") + parts[at];
      if (!parent.children.has(parts[at])) parent.children.set(parts[at], { name: parts[at], path, children: new Map() });
      parent = parent.children.get(parts[at]); if (at === parts.length - 1) parent.file = file;
    }
  }
  const visit = (node, depth) => {
    const sorted = [...node.children.values()].sort((a, b) => Number(Boolean(a.file)) - Number(Boolean(b.file)) || a.name.localeCompare(b.name));
    for (const child of sorted) {
      result.push({ ...child, depth, directory: !child.file });
      if (!child.file && (match || !collapsed.has(child.path))) visit(child, depth + 1);
    }
  };
  visit(root, 0); return result;
}

export function changeStats(file) {
  if (file.notice === "private") return uiText("turnChanges.private", {}, "敏感文件");
  if (file.notice === "limit" || file.notice === "storage") return uiText("turnChanges.summaryOnly", {}, "仅摘要");
  if (file.binary) return uiText("ui.changesModel.binary", {}, "二进制");
  return file.stats_available ? `+${file.additions} −${file.deletions}` : uiText("ui.changesModel.notCounted", {}, "未统计");
}

export function changeLabel(file) {
  switch (file.status) {
    case "A": return uiMessage("turnChanges.added", {}, "新增");
    case "D": return uiMessage("turnChanges.deleted", {}, "删除");
    case "R": return uiMessage("turnChanges.renamed", {}, "重命名");
    default: return uiMessage("turnChanges.modified", {}, "修改");
  }
}

export function changePath(file) {
  if (file.external) return uiText("turnChanges.external", { name: file.path.split("/").at(-1) }, "工作区外 · {name}");
  return file.old_path ? `${file.old_path} → ${file.path}` : file.path;
}

export function changeOrigin(file) {
  if (file?.source === "tool") return uiMessage("turnChanges.tool", {}, "墨斗直接编辑了此文件");
  return uiMessage("turnChanges.scope", {}, "本轮运行前后的工作区净变化，可能包含同期外部修改。");
}

export const canOpenChange = file => Boolean(file && !file.directory && !file.external &&
  (!file.status.includes("D") || file.worktree_recreated));

export function emptyDiffMessage(file) {
  if (file?.notice === "private") return uiMessage("turnChanges.privateDetail", {}, "为保护敏感信息，未保存文件内容。");
  if (file?.notice === "limit") return uiMessage("turnChanges.limitDetail", {}, "文件或差异超过处理上限，仅保留变更摘要。");
  if (file?.notice === "storage") return uiMessage("turnChanges.storageDetail", {}, "未能保存文件版本，仅保留变更摘要。");
  if (file?.binary) return uiMessage("ui.continuousChanges.binaryFilesHaveNoTextDiff", {}, "二进制文件无法显示文本差异");
  if (file?.source && file.status === "R") return uiMessage("turnChanges.renameDetail", {}, "文件已重命名，内容未变。");
  if (file?.source && !file.before_size && !file.after_size) return uiMessage("turnChanges.empty", {}, "空文件，没有文本差异。");
  return uiMessage("ui.changesView.noDisplayableTextDifferencesInThisScopePossiblyOnly", {}, "此范围没有可显示的文本差异（可能只有文件模式或索引状态变化）。");
}

export function changeDetails(file) {
  if (!file.source) return changePath(file);
  const size = n => `${n.toLocaleString()} B`;
  return `${changeLabel(file)} · ${changePath(file)}\n${changeOrigin(file)}\n${size(file.before_size)} → ${size(file.after_size)}`;
}

export const changeSource = (state, path) => state.representation === "native-turn-v2"
  ? `turn:${state.turn}/${path}` : `git:${state.repository}/${path}`;

import { t as uiErrorText, t as uiText, t } from "../../i18n.js";

// The conversation header and sidebar share availability, including live runs.
export function sessionActionItems(session, { run, sidebar = false, writable = true } = {}) {
  const item = (name, key, icon, tone, section) =>
    ({ name, label: t(key), icon, tone, section });
  if (session.status === "trash") return writable ? [
    item("restore", "action.restore", "undo"),
    item("send_device", "transfer.title", "monitor"),
    ...(sidebar ? [item("multi", "side.multi", "multi", null, "selection")] : []),
    item("purge", "action.purgeSession", "trash", "danger", "danger"),
  ] : [];
  if (session.status === "archived") return writable ? [
    item("unarchive", "action.unarchive", "undo"),
    ...(sidebar ? [item("multi", "side.multi", "multi", null, "selection")] : []),
    item("trash", "action.trash", "trash", "danger", "danger"),
  ] : [];
  const actions = [];
  const canStop = run && !run.cancel_requested && !run.finishing &&
    !["finishing", "stopping"].includes(run.execution_state);
  if (run && sidebar) {
    actions.push(item("progress", "side.progress", "activity"));
    if (writable && canStop) actions.push(item("stop", "side.stop", "stop"));
  }
  if (writable) {
    actions.push(item("pin", session.pinned ? "action.unpin" : "action.pin", session.pinned ? "unpin" : "pin", null, actions.length ? "edit" : ""),
      item("rename", "action.rename", "rename"),
      item(run ? "historyFork" : "fork", run ? "side.historyFork" : "action.fork", "branch", null, "share"));
    if (!run) actions.push(item("send_device", "transfer.title", "monitor"));
  }
  actions.push(item("export", "action.export", "file-text"));
  // A portable checkpoint requires an idle model ledger.
  if (!run) actions.push(item("export_json", "action.exportJson", "code"));
  if (sidebar && writable) actions.push(item("multi", "side.multi", "multi", null, "selection"));
  if (!sidebar) actions.push(item("tasks", "action.tasks", "terminal", null, "tasks"));
  if (writable && !run) actions.push(item("clear", "action.clear", "erase", "danger", "advanced"));
  if (writable && (!run || canStop))
    actions.push(item(run ? "stopTrash" : "trash", run ? "side.stopTrash" : "action.trash", "trash", "danger", "danger"));
  return actions;
}

export function sessionActionDialogCopy(action, session) {
  const title = session.title || t("sessionAction.untitled", {}, "未命名任务");
  const copy = {
    rename: [
      t("sessionAction.renameTitle", {}, "重命名会话"),
      t("sessionAction.renameDescription", {}, "新标题会同步写入会话元数据。"),
      t("sessionAction.save", {}, "保存"),
    ],
    trash: [
      t("sessionAction.trashTitle", {}, "移到回收站"),
      t("sessionAction.trashDescription", { title }, `“${title}”可从回收站恢复。`),
      t("sessionAction.trashConfirm", {}, "移到回收站"),
    ],
    purge: [
      t("sessionAction.purgeTitle", {}, "彻底删除会话"),
      t("sessionAction.purgeDescription", { title }, `将永久删除“${title}”的会话记录、草稿和附件。此操作无法恢复。`),
      t("sessionAction.purgeConfirm", {}, "彻底删除"),
    ],
    fork: [
      t("sessionAction.forkTitle", {}, "创建会话分支"),
      t("sessionAction.forkDescription", {}, "从指定消息序列创建独立会话。原会话不会改变。"),
      t("sessionAction.forkConfirm", {}, "创建分支"),
    ],
    stopTrash: [t("side.stopTrash"), t("side.stopConfirm", { title }), t("side.stopTrash")],
    truncate: [
      t("sessionAction.truncateTitle", {}, "截断会话历史"),
      t("side.truncateHint"),
      t("sessionAction.truncateConfirm", {}, "截断历史"),
    ],
    clear: [
      t("sessionAction.clearTitle", {}, "清空会话历史"),
      t("sessionAction.clearDescription", {}, "模型账本将被永久清空，并重新注入当前系统提示词。"),
      t("sessionAction.clearConfirm", {}, "清空历史"),
    ],
  }[action];
  if (!copy) throw new TypeError(uiErrorText("error.detail.unknownSessionAction", {}, "unknown session action"));
  return copy;
}

export function sessionForkTitle(session) {
  const title = session.title || t("sessionAction.untitled", {}, "未命名任务");
  return t("sessionAction.defaultForkTitle", { title }, `${title}（分支）`);
}

export function sessionActionToast(action, session) {
  const copy = {
    rename: ["sessionAction.renamed", uiText("sessionAction.renamed", {}, "会话已重命名")],
    pin: session.pinned ? ["sessionAction.pinned", uiText("sessionAction.pinned", {}, "会话已置顶")] :
      ["sessionAction.unpinned", uiText("sessionAction.unpinned", {}, "已取消置顶")],
    unarchive: ["sessionAction.unarchived", uiText("sessionAction.unarchived", {}, "会话已移回进行中")],
    trash: ["sessionAction.trashed", uiText("sessionAction.trashed", {}, "会话已移到回收站")],
    purge: ["sessionAction.purged", uiText("sessionAction.purged", {}, "会话已彻底删除")],
    restore: ["sessionAction.restored", uiText("timeline.recoveryResolved", {}, "会话已恢复")],
    fork: ["sessionAction.forked", uiText("sessionAction.forked", {}, "已创建会话分支")],
    truncate: ["sessionAction.truncated", uiText("timeline.historyTruncated", {}, "会话历史已截断")],
    clear: ["sessionAction.cleared", uiText("timeline.historyCleared", {}, "会话历史已清空")],
  }[action];
  if (!copy) throw new TypeError(uiErrorText("error.detail.unknownSessionAction", {}, "unknown session action"));
  return t(copy[0], {}, copy[1]);
}

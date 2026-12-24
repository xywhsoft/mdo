import { bindFileMenu, changeReference, sessionFiles } from "../workbench/file-references.js";
import { element } from "../../utils/dom.js";
import { mountIcons } from "../../components/icons.js";
import { setUiAttribute, uiMessage } from "../../i18n.js";
import { createApplicationClient } from "../../api/application.js";
import { readOperation } from "../workbench/read-operation.js";
import { changeDetails, changeLabel, changeOrigin, changePath, changeStats } from "../workbench/changes-model.js";
import { isTransientReadError } from "../../api/read-recovery.js";

// Stable start-event identity, never a native run ID (which can be reused).
export function appendTurnChanges(items) {
  const last = new Map();
  items.forEach((item, index) => {
    if (!(item.agentDepth > 0) && item.runEpoch > 0 && ["done", "failed", "cancelled"].includes(item.turnState))
      last.set(`${item.runKey}:${item.runEpoch}`, index);
  });
  const positions = new Set(last.values());
  return items.flatMap((item, index) => positions.has(index) ? [item, {
    key: `changes-${item.runEpoch}`, kind: "changes", turn: item.runEpoch,
    state: "done", time: item.time, turnState: item.turnState,
  }] : [item]);
}

export function createTurnChanges({ read = (context, turn, signal) => readOperation(
  createApplicationClient(() => ({ project: context.projectId, session: context.sessionId })),
  "changes.list", { scope: "turn", turn }, signal),
  undo = (context, turn, revision) => createApplicationClient(
    () => ({ project: context.projectId, session: context.sessionId })
  ).call("changes.undo", { scope: "turn", turn, revision, confirm: true }),
  open, change = fn => fn() } = {}) {
  const entries = new Map();
  let reading = 0;
  const waiting = [];
  // Loading older history can reveal many replies at once. Keep those reads
  // from exhausting the shared inspection quota used by the right sidebar.
  async function inspect(entry) {
    if (reading < 2) reading++; else await new Promise(resolve => waiting.push(resolve));
    try {
      if (entry.controller.signal.aborted) throw new DOMException("Inspection cancelled", "AbortError");
      return await read(entry.context, entry.item.turn, entry.controller.signal);
    } finally {
      const next = waiting.shift(); if (next) next(); else reading--;
    }
  }
  const keyFor = (item, context) => JSON.stringify([context.projectId, context.sessionId, item.turn]);
  const button = (message, action, className = "turn-changes-button") => {
    const node = element("button", { className, text: message, attrs: { type: "button" } });
    node.onclick = action;
    return node;
  };
  function headerButton(name, label, shortLabel, action) {
    const node = button(undefined, action, `turn-changes-button turn-changes-${name}`);
    setUiAttribute(node, "aria-label", label);
    setUiAttribute(node, "title", label);
    node.append(element("span", { className: "turn-changes-full", text: label }),
      element("span", { className: "turn-changes-short", text: shortLabel }));
    return node;
  }
  const icon = name => element("span", { className: "icon", attrs: { "data-icon": name, "aria-hidden": "true" } });
  function renderUndo(entry, data, actions) {
    const { root, context, item, controller } = entry;
    const targets = data.files.filter(file => file.undoable);
    if (!targets.length || targets.length !== data.undo_count) return;
    const refresh = () => { if (!controller.signal.aborted) change(() => render(entry, data)); };
    const note = text => root.append(element("div", { className: "turn-changes-note", text, attrs: { role: "status" } }));
    if (data.undo_state === "done") {
      note(uiMessage("turnChanges.restored", { count: targets.length }, "已撤销 {count} 个文件的修改。上方仍显示原始记录。"));
      if (entry.cleanup) note(uiMessage("turnChanges.cleanup", {}, "部分备份仍在工作区，请检查 .mdo-undo-* 文件。"));
      return;
    }
    if (data.undo_state === "blocked") {
      note(uiMessage("turnChanges.blocked", {}, "撤销未能安全结束，请保留 .mdo-undo-* 备份并检查文件。"));
      return;
    }
    if (data.undo_state !== "ready") return;
    if (entry.pending) {
      note(uiMessage("turnChanges.restoring", {}, "正在核对并恢复文件…"));
      return;
    }
    if (entry.problem) note(entry.problem);
    if (!entry.confirming) {
      const undoButton = headerButton("revert", uiMessage("turnChanges.undo", {}, "撤销本轮修改"),
        uiMessage("turnChanges.undoShort", {}, "撤销"), () => {
          entry.confirming = true; entry.problem = null; refresh();
        });
      undoButton.append(icon("undo"));
      actions.append(undoButton);
      return;
    }
    const box = element("div", { className: "turn-changes-undo" });
    box.append(element("div", { text: uiMessage("turnChanges.verify", {}, "仅撤销下列文件。任一文件有后续改动，整批撤销将停止。") }));
    const paths = element("ul");
    for (const file of targets) paths.append(element("li", { text: file.status === "A"
      ? uiMessage("turnChanges.remove", { path: file.path }, "删除新文件 {path}")
      : uiMessage("turnChanges.restore", { path: file.path }, "还原 {path}") }));
    box.append(paths);
    const skipped = data.files.length - targets.length;
    if (skipped) box.append(element("div", { text: uiMessage("turnChanges.skipped", { count: skipped }, "另有 {count} 个文件无法安全撤销，将保持不变。") }));
    box.append(button(uiMessage("turnChanges.cancel", {}, "取消"), () => { entry.confirming = false; refresh(); }));
    box.append(button(uiMessage("turnChanges.confirm", {}, "确认撤销"), async () => {
      if (entry.pending || !entry.confirming || controller.signal.aborted) return;
      entry.pending = true; entry.confirming = false; refresh();
      try {
        const result = await undo(context, item.turn, data.revision);
        data.undo_state = result.undo_state;
        entry.cleanup = result.cleanup_pending;
      } catch (error) {
        if (error.code === "turn_undo_blocked") data.undo_state = "blocked";
        else entry.problem = error.code === "turn_undo_conflict"
          ? uiMessage("turnChanges.conflict", {}, "文件已变化或被占用，本次未撤销。请先核对工作区。")
          : error.code === "sdk_project_busy" ? uiMessage("turnChanges.busy", {}, "项目正在运行，请稍后重试。")
          : uiMessage("turnChanges.undoFailed", {}, "未能确认撤销结果，请检查工作区并刷新记录。");
      } finally {
        entry.pending = false; refresh();
      }
    }));
    root.append(box);
  }
  function render(entry, data) {
    const { root, context, item } = entry; root.hidden = !data.files?.length;
    if (root.hidden) return;
    const heading = element("div", { className: "turn-changes-heading" });
    let opening = 0, retry;
    const go = async path => {
      const request = ++opening;
      retry?.remove();
      try {
        await open?.({ ...context, turn: item.turn, path, repository: data.repository });
      } catch (error) {
        if (error.name === "AbortError" || entry.controller.signal.aborted || request !== opening || heading.parentNode !== root) return;
        retry = button(uiMessage("turnChanges.openFailed", {}, "打开失败，点击重试"),
          () => go(path), "turn-changes-button turn-changes-retry");
        setUiAttribute(retry, "title", error.message);
        root.append(retry);
      }
    };
    const count = data.files.length;
    const total = headerButton("total", uiMessage("turnChanges.files", { count }, "已修改 {count} 个文件"),
      uiMessage("turnChanges.filesShort", { count }, "{count} 个文件"), () => go());
    const stats = element("span", { className: "turn-changes-stats" }, [
      element("span", { className: "turn-changes-added", text: `+${data.additions}` }),
      element("span", { className: "turn-changes-removed", text: `−${data.deletions}` }),
    ]);
    const actions = element("div", { className: "turn-changes-actions" });
    heading.append(total);
    if (data.unmeasured_files !== count) heading.append(stats);
    heading.append(actions);
    const list = element("div", { className: "turn-changes-files" });
    const sdk = sessionFiles(context);
    for (const file of data.files.slice(0, entry.expanded ? undefined : 3)) {
      const row = button(undefined, () => go(file.path), "turn-changes-file");
      bindFileMenu(row, changeReference(data, file, sdk, entry.controller.signal));
      if (file.source) row.append(element("span", { className: `turn-changes-status status-${file.status}`, text: changeLabel(file) }));
      const path = changePath(file), name = file.path.split(/[\\/]/).at(-1);
      const prefix = path.endsWith(name) ? path.length - name.length : 0;
      row.append(element("span", { className: "turn-changes-path" }, [
        prefix ? element("span", { className: "turn-changes-dir", text: path.slice(0, prefix) }) : null,
        element("span", { className: "turn-changes-name", text: path.slice(prefix) }),
      ]));
      setUiAttribute(row, "title", changeDetails(file));
      if (file.binary || file.notice) row.append(element("span", { className: "turn-changes-file-stats", text: changeStats(file) }));
      else if (file.stats_available) row.append(element("span", { className: "turn-changes-file-stats" }, [
        element("span", { className: "turn-changes-added", text: `+${file.additions}` }),
        element("span", { className: "turn-changes-removed", text: `−${file.deletions}` }),
      ]));
      list.append(row);
    }
    root.replaceChildren(heading, list);
    if (count > 3) {
      const label = entry.expanded ? uiMessage("turnChanges.less", {}, "收起文件") :
        uiMessage("turnChanges.more", { count: count - 3 }, "再显示 {count} 个文件");
      const toggle = button(label, () => change(() => {
        entry.expanded = !entry.expanded;
        render(entry, data);
      }), "turn-changes-button turn-changes-more");
      toggle.setAttribute("aria-expanded", String(entry.expanded));
      toggle.append(icon("chevron-down"));
      root.append(toggle);
    }
    renderUndo(entry, data, actions);
    actions.append(headerButton("view", uiMessage("turnChanges.view", {}, "查看变更"),
      uiMessage("turnChanges.viewShort", {}, "查看"), () => go()));
    mountIcons(root);
    setUiAttribute(root, "aria-label", uiMessage("turnChanges.label", {}, "本轮文件变更"));
    setUiAttribute(root, "title", data.representation === "native-turn-v2"
      ? uiMessage("turnChanges.label", {}, "本轮文件变更") : changeOrigin());
  }
  async function load(entry) {
    const { root, controller, item } = entry;
    try {
      for (let attempt = 0; ; attempt++) {
        try {
          const data = await inspect(entry);
          if (!controller.signal.aborted) change(() => { entry.data = data; render(entry, data); });
          return;
        } catch (error) {
          if (controller.signal.aborted) return;
          const missing = error.code === "git_turn_missing";
          // A terminal stream event precedes native settlement/capture. A
          // steering handoff must not flash a failure or permanently lose
          // the card just because its completed receipt is still publishing.
          if ((missing && attempt < 40 && Date.now() - Number(item.time) / 1000 < 30000) ||
              (!missing && attempt < 3 && isTransientReadError(error))) {
            await new Promise(resolve => { const timer = setTimeout(done, missing ? 750 : Math.min(1500, 250 * 2 ** attempt));
              function done() { clearTimeout(timer); controller.signal.removeEventListener("abort", done); resolve(); }
              controller.signal.addEventListener("abort", done, { once: true }); });
            if (controller.signal.aborted) return;
            continue;
          }
          if (missing) return; // Older replies have no invented comparison or backfill.
          if (["git_not_repository", "git_unavailable"].includes(error.code)) return;
          throw error;
        }
      }
    } catch {
      if (controller.signal.aborted) return;
      // Automatic diff summaries are optional. A failed inspection says
      // nothing about the reply's success; show a card only for actual changes.
      change(() => { entry.data = null; root.hidden = true; root.replaceChildren(); });
    }
  }
  return {
    snapshot(context) { return entries.get(keyFor(context, context))?.data; },
    node(item, context) {
      const key = keyFor(item, context); let entry = entries.get(key);
      if (!entry) {
        entry = { key, item, context, root: element("section", { className: "timeline-item turn-changes", attrs: { hidden: "" } }), controller: new AbortController(), expanded: false };
        entries.set(key, entry); void load(entry);
      } else if (entry.data) render(entry, entry.data);
      return entry.root;
    },
    retain(items, context) { const keys = new Set(items.filter(item => item.kind === "changes").map(item => keyFor(item, context)));
      for (const [key, entry] of entries) if (!keys.has(key)) { entry.controller.abort(); entries.delete(key); }
    },
    destroy() { for (const entry of entries.values()) entry.controller.abort(); entries.clear(); },
  };
}

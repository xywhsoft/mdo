import { t } from "../../i18n.js";
import { currentPageWriteToken } from "../../api/client.js";
import { targetState, subscribeTarget } from "../../api/target.js";
import { openLayer } from "../../components/layers.js";
import { element, errorMessage, toast } from "../../utils/dom.js";
import { sessionsStore, loadSessions, trashSession, restoreSession, purgeSession, patchSession } from "../../state/sessions.js";

const key = item => `${item.project_id}/${item.id}`;
export const sidebarOwner = () => JSON.stringify([targetState().selected, targetState().runtimeChanged, currentPageWriteToken()]);
const expected = { trash: "active", restore: "trash", purge: "trash", unarchive: "archived" };

// The snapshot shown in the confirmation is the entire write set. Keep its
// original revisions so concurrent changes fail the server's If-Match check.
export async function processBatch(action, snapshot, { current, allowed, write, progress }) {
  const success = [], failures = [], seen = new Set();
  if (!Object.hasOwn(expected, action)) throw new TypeError(t("side.stale"));
  for (const session of snapshot) {
    if (!allowed()) break;
    const id = key(session), row = current(id);
    try {
      if (seen.has(id) || session.status !== expected[action] || row?.status !== expected[action] ||
          row.revision !== session.revision) throw new Error(t("side.stale"));
      seen.add(id);
      success.push(await write(action, session));
    } catch (error) { failures.push({ session, error }); }
    progress?.(success.length + failures.length);
  }
  return { success, failures, remaining: snapshot.length - success.length };
}

export function createSidebarManagement({ writable, afterChange }) {
  const notifyUndo = rows => {
    const owner = sidebarOwner();
    const region = document.querySelector("#toast-region");
    if (!region) return;
    const undo = element("button", { className: "text-button", text: t("side.undo"), attrs: { type: "button" } });
    const pending = new Map(rows.map(row => [key(row), row]));
    const message = () => pending.size === 1 ? t("sessionAction.trashed") : t("side.batchDone", { count: pending.size });
    const label = element("span", { text: message() });
    const notice = element("div", { className: "toast sidebar-undo", attrs: { role: "status" } },
      [label, undo]);
    region.append(notice);
    const remove = () => { clearTimeout(timeout); release(); offTarget(); notice.remove(); };
    const timeout = setTimeout(remove, 10000);
    const offTarget = subscribeTarget(() => { if (owner !== sidebarOwner()) remove(); });
    const original = sessionsStore.get().data;
    const release = sessionsStore.subscribe(state => {
      if (state.status !== "ready" || !state.data?.items || state.data === original) return;
      const items = new Map(state.data.items.map(row => [key(row), row]));
      for (const [id, row] of pending) {
        const current = items.get(id);
        if (!current || current.revision > row.revision ||
            (current.revision === row.revision && current.status !== "trash")) pending.delete(id);
      }
      if (!pending.size) remove();
      else label.textContent = message();
    });
    undo.onclick = () => {
      remove();
      if (owner !== sidebarOwner() || !writable()) { toast(t("side.stale"), "error"); return; }
      void run("restore", [...pending.values()], owner, null, true).catch(error => toast(errorMessage(error), "error"));
    };
  };
  async function run(action, snapshot, owner, layer, undo = false) {
    const allowed = () => owner === sidebarOwner() && writable() && !layer?.signal.aborted;
    const map = new Map((undo ? snapshot : sessionsStore.get().data?.items || []).map(row => [key(row), row]));
    const result = await processBatch(action, snapshot, {
      allowed, current: id => map.get(id),
      async write(kind, row) {
        const opts = { refresh: false };
        const updated = await (kind === "purge" ? purgeSession(row, opts) : kind === "trash" ? trashSession(row, opts)
          : kind === "restore" ? restoreSession(row, opts) : patchSession(row, { archived: false }, opts));
        if (owner === sidebarOwner()) afterChange(kind, row, updated);
        return updated;
      },
      progress: done => { if (layer) layer.progress.textContent = `${done} / ${snapshot.length}`; },
    });
    if (owner !== sidebarOwner()) return;
    void loadSessions({ retry: true });
    if (result.remaining) {
      const text = t("side.batchPartial", { done: result.success.length, failed: result.remaining });
      const reason = result.failures[0];
      toast(text + " · " + (reason ? `${reason.session.title || reason.session.id} · ${errorMessage(reason.error)}` : t("side.stale")), "error");
    } else if (action !== "trash") toast(t("side.batchDone", { count: result.success.length }));
    if (action === "trash" && result.success.length) notifyUndo(result.success);
    if (result.success.some(row => row.restart_required)) toast(t("sessionAction.purgedRestart"));
  }
  function batch(action, rows, done) {
    if (!rows.length || !writable()) return;
    const owner = sidebarOwner(), snapshot = rows.map(row => ({ ...row }));
    let busy = false;
    const title = t(action === "purge" ? "side.purge" : action === "trash" ? "side.batchTrash" : "side.restore");
    const layer = openLayer({ title, width: "27rem", height: "auto", beforeClose: () => !busy });
    const hint = t(action === "purge" ? "side.purgeConfirm" : action === "trash" ? "side.batchConfirm" : "side.restoreConfirm",
      { count: snapshot.length });
    const progress = element("p", { attrs: { role: "status" } });
    layer.body.append(element("p", { text: hint }), progress);
    const cancel = element("button", { className: "secondary-button", text: t("sidebar.cancel"), attrs: { type: "button" } });
    const submit = element("button", { className: ["trash", "purge"].includes(action) ? "danger-button" : "primary-button",
      text: title, attrs: { type: "button", "data-confirm-batch": action } });
    layer.footer.append(cancel, submit); cancel.focus();
    cancel.onclick = () => layer.close("cancel");
    const release = subscribeTarget(() => { if (owner !== sidebarOwner()) layer.dispose(); });
    layer.closed.then(release);
    submit.onclick = async () => {
      if (busy || layer.signal.aborted) return;
      if (owner !== sidebarOwner() || !writable()) { progress.textContent = t("side.stale"); return; }
      busy = true; submit.disabled = cancel.disabled = layer.closeButton.disabled = true;
      try { await run(action, snapshot, owner, { signal: layer.signal, progress }); }
      catch (error) { toast(errorMessage(error), "error"); }
      finally {
        busy = false;
        if (!layer.signal.aborted) { await layer.close("complete"); done(); }
      }
    };
  }
  return { batch, notifyUndo };
}

export function chooseHandoff(projectId, select) {
  const owner = sidebarOwner();
  const layer = openLayer({ title: t("side.chooseSource"), width: "30rem", height: "auto" });
  const release = subscribeTarget(() => { if (owner !== sidebarOwner()) layer.dispose(); });
  layer.closed.then(release);
  for (const row of sessionsStore.get().data?.items || []) {
    if (row.project_id !== projectId || row.status !== "active") continue;
    const button = element("button", { className: "session-search-result", text: row.title || t("nav.untitled"), attrs: { type: "button" } });
    button.onclick = async () => {
      await layer.close("select");
      if (owner === sidebarOwner()) void select(row).catch(error => toast(errorMessage(error), "error"));
    };
    layer.body.append(button);
  }
}

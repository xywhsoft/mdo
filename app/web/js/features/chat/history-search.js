import { t } from "../../i18n.js";
import { element } from "../../utils/dom.js";
import { resourceId } from "../../api/client.js";
import { scanHistory, historySources, historyContext } from "./history-scan.js";

export function createHistorySearch({ read, navigation, sessionsStore, projectsStore, conversationSearch,
  sessionSearch, targetState, subscribeTarget, closeDrawers }) {
  const get = id => document.getElementById(id);
  const dialog = get("history-dialog"), input = get("history-query"), scope = get("history-scope");
  const list = get("history-results"), status = get("history-status"), cancel = get("history-cancel");
  const target = () => JSON.stringify([targetState().selected, targetState().runtimeChanged]);
  let device, selection, request, detail;
  function dismissContext() {
    if (!detail) return;
    detail.controller.abort();
    detail.content.remove();
    detail.excerpt.hidden = false;
    detail.button.textContent = t("history.locate");
    detail.button.setAttribute("aria-expanded", "false");
    detail = null;
  }
  async function showContext(hit, row, excerpt, button) {
    const same = detail?.button === button;
    dismissContext();
    if (same || !row.isConnected || device !== target()) return;
    const content = element("section", { className: "history-context", text: t("history.loading"),
      attrs: { role: "region", tabindex: "0", "aria-label": t("history.locate") } });
    const controller = new AbortController();
    detail = { content, controller, button, excerpt };
    button.textContent = t("history.collapse");
    button.setAttribute("aria-expanded", "true");
    excerpt.hidden = true;
    excerpt.after(content);
    let entries;
    try { entries = await historyContext(hit, read, controller.signal); }
    catch { entries = null; }
    if (controller.signal.aborted || !content.isConnected || device !== target()) return;
    if (!entries) { content.textContent = t("history.changed"); return; }
    content.replaceChildren();
    for (const entry of entries) {
      const name = entry.tool || t("history." + entry.type);
      const label = name + " · #" + entry.id + (entry.partial ? " · " + t("history.clipped") : "");
      content.append(element("small", { text: label }), element("div", {}, [entry.prefix,
        entry.match ? element("mark", { text: entry.match }) : null, entry.suffix]));
    }
    const marker = content.querySelector("mark");
    marker?.scrollIntoView({ block: "center" });
  }
  function reset(clear = true) {
    request?.abort(); request = null; cancel.hidden = true;
    if (clear) { dismissContext(); list.replaceChildren(); }
    status.textContent = t(clear ? "history.hint" : "history.stopped");
  }
  function open(mode, query) {
    if (dialog.open) return;
    device = target();
    selection = { ...navigation.get() };
    selection.projectId ||= navigation.preferredProject();
    scope.options[0].disabled = !selection.sessionId;
    scope.options[1].disabled = !selection.projectId;
    scope.value = mode;
    input.value = query;
    reset(); dialog.showModal(); input.focus(); input.select();
    if (query.trim()) get("history-form").requestSubmit();
  }
  get("history-current").onclick = () => {
    const query = get("conversation-find-input").value;
    conversationSearch.close(); open("current", query);
  };
  get("history-all").onclick = () => {
    const query = get("session-search").value;
    sessionSearch.close(false); open("all", query);
  };
  function close() { reset(); dialog.close(); input.value = ""; }
  get("history-close").onclick = close;
  dialog.addEventListener("close", () => { if (!dialog.open) { reset(); input.value = ""; } });
  subscribeTarget(() => { if (dialog.open && device !== target()) close(); });
  input.oninput = scope.onchange = () => reset();
  cancel.onclick = () => reset(false);
  get("history-form").onsubmit = async event => {
    event.preventDefault(); reset();
    if (!input.value.trim() || target() !== device) return;
    request = new AbortController();
    const signal = request.signal;
    const valid = () => !signal.aborted && dialog.open && device === target();
    cancel.hidden = false;
    const catalog = sessionsStore.get();
    const sessions = historySources(catalog.data?.items || [], selection, scope.value);
    const projects = new Map((projectsStore.get().data?.items || []).map(p => [p.id, p.name]));
    function report(p) {
      if (!valid()) return;
      const partial = p.partial || (scope.value !== "current" && (!catalog.data || catalog.error));
      status.textContent = t(p.capped ? "history.capped" : "history.progress", p) +
        (partial ? " · " + t("history.partial") : "");
    }
    report({ done: 0, total: sessions.length, hits: 0 });
    try {
      const result = await scanHistory({ sessions, signal, query: input.value,
        read(owner, params, abort) {
          resourceId(owner.projectId); resourceId(owner.sessionId);
          return read(owner, params, abort);
        }, onProgress: report, onMatch(hit) {
          const { session, id, type, tool, prefix, match, suffix } = hit;
          if (!valid()) return;
          const row = element("details");
          const title = [projects.get(session.project_id) || session.project_id,
            session.title || t("nav.untitled"), tool || t(`history.${type}`), "#" + id].join(" · ");
          const preview = element("summary", {}, [element("small", { text: title }),
            element("span", {}, [prefix.slice(-34), element("mark", { text: match }), suffix.slice(0, 48)])]);
          const show = element("button", { className: "text-button", text: t("history.open"),
            attrs: { type: "button" } });
          show.onclick = () => {
            if (device !== target() || !row.isConnected) return;
            close(); closeDrawers(); navigation.select(session.project_id, session.id);
          };
          const excerpt = element("div", {}, [prefix, element("mark", { text: match }), suffix]);
          const locate = element("button", { className: "text-button", text: t("history.locate"),
            attrs: { type: "button", "aria-expanded": "false" } });
          locate.onclick = () => void showContext(hit, row, excerpt, locate);
          row.ontoggle = () => { if (!row.open && detail?.button === locate) dismissContext(); };
          row.append(preview, excerpt, locate, show);
          list.append(row);
        } });
      report(result);
    } catch {
      if (valid()) status.textContent = t("history.partial");
    } finally { if (valid()) cancel.hidden = true; }
  };
}

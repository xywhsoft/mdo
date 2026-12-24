import { setUiText as writeUiText, uiMessage, currentLocale, subscribeLocale, t } from "../../i18n.js";

import { element, clear, formatRelativeTime, errorMessage, isImeKey, toast } from "../../utils/dom.js";

import { subscribeTarget } from "../../api/target.js";
import { sessionActionItems } from "./session-actions.js";
import { mountIcons } from "../../components/icons.js";
import { recentSessions, sidebarGroups, sidebarWindow, matchingSessions, sessionActivity } from "./sidebar-tree.js";
import { createSidebarLayoutStore, organizedSidebar, timelineSidebar } from "./sidebar-layout.js";
import { createSidebarOrganizer } from "./sidebar-organizer.js";
import { isTransientReadError } from "../../api/read-recovery.js";
import { positionAnchoredMenu } from "../../utils/anchored-menu.js";

import { divider, menuIcon, menuPage, installSidebarGestures } from "./sidebar-menu.js";
import { sessionTitleUtf8Bytes, SESSION_TITLE_UTF8_LIMIT } from "./session-title.js";
import { activityFilters, activityText, activityKind, sessionRunActivities, sessionRunOutcomes } from "./run-activity.js";
export { sessionRunActivities, sessionRunOutcomes };

export function createSessionList({ container, count, filter, searchButton, store, projectsStore, runsStore,
  navigation, onSelect, onAction, onNewInProject, onAddProject,
  onRefreshProjects, onProjectAction, onRetrySessions, onBatch, writable = () => true }) {
  let query = "";
  let quick = "", checkpoint = null, menuPoint = null, multi = false, anchor = "", rename = null, lastClick;
  const picked = new Set();
  let status = filter.value;
  let openMenu = "";
  let focusRequest = null;
  let state = store.get();
  let renderedStoreKey = null;
  let unread = new Set();
  let latestRuns = runsStore?.get().data?.items ?? [];
  let activities = sessionRunActivities(latestRuns);
  let openMenuNode = null;
  let openMenuButton = null;
  const collapsed = new Set();
  const limits = new Map();
  let projectSort = "name";
  let previousSelection = "";
  const sidebar = container.closest(".sidebar");
  let organizer = null;
  const layoutStore = createSidebarLayoutStore({ changed() {
    collapsed.clear(); for (const key of layoutStore.get().collapsed) collapsed.add(key);
    projectSort = layoutStore.get().project_sort; render();
  }, failed(error) { toast(errorMessage(error), "error"); } });
  const sessionKey = (session) => `${session.project_id}/${session.id}`;
  const currentSession = (key) => (state.data?.items ?? [])
    .find((session) => sessionKey(session) === key);
  const buckets = () => activityFilters(state.data?.items ?? [], activities, unread);
  const scopeItems = () => matchingSessions({ sessions: quick ? buckets()[quick] : state.data?.items,
    projects: projectsStore.get().data?.items, status, query, locale: currentLocale(), defaultProjectName: t("nav.defaultProject") });
  const liveRun = key => latestRuns.find(run => !run.terminal && `${run.project_id}/${run.session_id}` === key);
  function leaveSelection() { picked.clear(); multi = false; anchor = ""; }
  function changeScope(next, kind = "") {
    leaveSelection(); rename = null; openMenu = "";
    if (!checkpoint && (kind || next !== "active"))
      checkpoint = { top: container.scrollTop, collapsed: new Set(collapsed), query };
    const restore = next === "active" && !kind && checkpoint;
    status = next; filter.value = next; quick = kind; query = restore?.query || "";
    if (restore) {
      collapsed.clear(); for (const key of restore.collapsed) collapsed.add(key);
      checkpoint = null;
    }
    render();
    container.scrollTop = restore?.top || 0;
  }
  function togglePick(key, range) {
    const keys = sessionButtons().map(button => button.dataset.sessionKey);
    const from = keys.indexOf(anchor), to = keys.indexOf(key);
    if (range && from >= 0 && to >= 0) {
      for (const id of keys.slice(Math.min(from, to), Math.max(from, to) + 1)) picked.add(id);
    } else {
      if (picked.has(key)) picked.delete(key); else picked.add(key);
      anchor = key;
    }
    multi = true; focusRequest = { key, index: -2 }; render();
  }
  function startRename(key) {
    const session = currentSession(key);
    if (!writable() || multi || session?.status !== "active") return;
    rename = { key, session, title: session.title || "", saving: false };
    openMenu = ""; render();
  }
  function renameInput(owner) {
    const input = element("input", { className: "sidebar-rename", attrs: {
      type: "text", maxlength: "256", "aria-label": t("action.rename"), autocomplete: "off" } });
    input.value = owner.title; input.disabled = owner.saving;
    input.oninput = () => { owner.title = input.value; };
    async function finish() {
      if (owner !== rename || owner.saving || !input.isConnected) return;
      const title = owner.title.trim(), bytes = sessionTitleUtf8Bytes(title);
      if (!title || bytes > SESSION_TITLE_UTF8_LIMIT) {
        if (bytes) toast(t("sessionAction.titleTooLong", { bytes, max: SESSION_TITLE_UTF8_LIMIT }), "error");
        if (document.activeElement === input) return;
      } else if (title !== owner.session.title) {
        owner.saving = true; input.disabled = true;
        try { await onAction("renameInline", owner.session, title); }
        catch (error) {
          if (owner !== rename) return;
          toast(errorMessage(error), "error"); owner.saving = false; render(); return;
        }
      }
      if (owner === rename) { rename = null; render(); }
    }
    input.onblur = () => queueMicrotask(finish);
    input.onkeydown = event => {
      event.stopPropagation();
      if (isImeKey(event)) return;
      if (event.key === "Escape") { event.preventDefault(); rename = null; focusRequest = { key: owner.key, index: -2 }; render(); }
      if (event.key === "Enter") { event.preventDefault(); void finish(); }
    };
    queueMicrotask(() => { if (owner === rename && input.isConnected && !owner.saving) { input.focus(); input.select(); } });
    return input;
  }
  let readError = null;
  const readMessage = element("p");
  const readRetry = element("button", { className: "text-button session-read-retry",
    attrs: { type: "button" } });
  const readNotice = element("div", { className: "resource-error session-read-notice",
    attrs: { role: "status" } }, [readMessage, readRetry]);
  readRetry.addEventListener("click", () => {
    if (store.isPending?.()) return;
    void onRetrySessions?.();
    syncReadNotice();
  });

  function syncReadNotice() {
    if (state.status === "error") readError = state.error;
    else if (state.status === "ready" || state.status === "idle") readError = null;
    if (!readError) {
      const hadFocus = readNotice.contains(document.activeElement);
      readNotice.remove();
      if (hadFocus) (container.querySelector('.session-item[aria-current="page"]') ??
        searchButton ?? filter).focus({ preventScroll: true });
      return;
    }
    writeUiText(readMessage, isTransientReadError(readError)
      ? uiMessage("sessionList.readFailed", {}, "暂时无法读取会话列表，请检查连接后重试。")
      : errorMessage(readError));
    const pending = Boolean(store.isPending?.());
    writeUiText(readRetry, pending ? uiMessage("sessionLoad.retrying") : uiMessage("sessionLoad.retry"));
    readRetry.setAttribute("aria-disabled", String(pending));
    readRetry.hidden = !onRetrySessions;
    if (!readNotice.isConnected) container.prepend(readNotice);
  }

  function coldRead(snapshot) {
    return !snapshot.updatedAt && !snapshot.data?.items?.length &&
      ["loading", "refreshing"].includes(snapshot.status);
  }

  function storeContentKey(snapshot) {
    const items = snapshot.data?.items ?? [];
    if (snapshot.status === "error" && !snapshot.updatedAt && !items.length) return '"unavailable"';
    if (coldRead(snapshot)) return '"loading"';
    // A revision or timestamp can change without changing any visible row.
    // Keep the row mounted so polling cannot clear selection or menu focus.
    const timeline = layoutStore.get().view === "timeline";
    return JSON.stringify([timeline ? new Date().toDateString() : "", recentSessions(items).map(session => {
      const { project_id, id, title, status, pinned, model_id, agent_id } = session;
      return [project_id, id, title, status, pinned, model_id, agent_id,
        timeline ? new Date(sessionActivity(session) / 1000).toDateString() : ""];
    })]);
  }

  function syncTimes() {
    const sessions = new Map((state.data?.items ?? [])
      .map((session) => [sessionKey(session), session]));
    for (const button of container.querySelectorAll(".session-item")) {
      const session = sessions.get(button.dataset.sessionKey);
      const time = button.querySelector(".session-item-time");
      if (!session || !time) continue;
      time.dataset.relativeTime = String(sessionActivity(session));
      const label = formatRelativeTime(sessionActivity(session));
      if (time.textContent !== label) writeUiText(time, label);
    }
  }

  function syncIndicators() {
    // Polling changes only the status spans. Keep row/menu nodes, selection,
    // and scroll intact while another task finishes.
    const counter = container.querySelector(".sidebar-live-count");
    if (counter) {
      const total = buckets().running.length;
      counter.hidden = multi || !total; counter.textContent = String(total);
      counter.title = `${t("side.running")} · ${total}`;
      counter.setAttribute("aria-label", counter.title);
    }
    const outcomes = sessionRunOutcomes(latestRuns, state.data?.items ?? []);
    const live = new Map(latestRuns.filter(row => row.terminal === false)
      .map(row => [`${row.project_id}/${row.session_id}`, row]));
    const selected = navigation.get();
    const selectedKey = selected.view === "workspace" && selected.sessionId
      ? `${selected.projectId}/${selected.sessionId}` : "";
    for (const button of container.querySelectorAll(".session-item")) {
      const key = button.dataset.sessionKey;
      const row = button.parentElement;
      // A stored outcome describes the last run, not whether it is unread.
      // Keep live progress visible; completed results clear on navigation.
      const hasUnread = unread.has(key) && key !== selectedKey;
      const activity = activities.get(key) || (hasUnread ? outcomes.get(key) : "") || "";
      if (activity) row.setAttribute("data-run-state", activityKind(activity));
      else row.removeAttribute("data-run-state");
      if (hasUnread) row.setAttribute("data-unread", "true");
      else row.removeAttribute("data-unread");
      const indicator = button.querySelector(".session-item-activity");
      const activityLabel = activityText(activity);
      const run = live.get(key);
      const progress = Number.isSafeInteger(run?.model_calls) && Number.isSafeInteger(run.tool_calls)
        ? t("side.runStats", { calls: run.model_calls, tools: run.tool_calls }) : "";
      const hint = [button.dataset.summary, activityLabel, progress].filter(Boolean).join("\n");
      if (button.title !== hint) button.title = hint;
      const dot = button.querySelector(".session-run-indicator");
      dot.className = `session-run-indicator${activity ? ` is-${activityKind(activity)}` : ""}`;
      if (activityLabel) dot.setAttribute("title", activityLabel);
      else dot.removeAttribute("title");
      if (indicator.textContent !== activityLabel) writeUiText(indicator, activityLabel);
      const result = button.querySelector(".session-item-unread");
      const resultLabel = hasUnread ? t("nav.unread", {}, "有新结果") : "";
      if (result.textContent !== resultLabel) writeUiText(result, resultLabel);
    }
  }

  function positionMenu() {
    if (!openMenuNode || !openMenuButton?.isConnected) return;
    const point = menuPoint?.key === openMenu && menuPoint;
    if (point) positionAnchoredMenu(openMenuNode, { getBoundingClientRect: () =>
      ({ left: point.x, right: point.x, top: point.y, bottom: point.y }) }, { align: "start", gap: 1 });
    else positionAnchoredMenu(openMenuNode, openMenuButton);
  }

  function menuAction(action, session) {
    const button = element("button", { text: action.label, attrs: { type: "button", role: "menuitem", "data-tone": action.tone ?? "neutral" } });
    const run = liveRun(sessionKey(session));
    button.dataset.sessionAction = action.name;
    button.prepend(menuIcon(action.icon));
    button.addEventListener("click", async (event) => {
      event.stopPropagation();
      focusRequest = { key: sessionKey(session), index: -1 };
      openMenu = "";
      render();
      const current = currentSession(sessionKey(session));
      if (!current || current.status !== session.status) return;
      if (action.name === "multi") { togglePick(sessionKey(current)); return; }
      if (action.name === "rename") { startRename(sessionKey(current)); return; }
      if (action.name === "progress") { onSelect(current, event); return; }
      try { await onAction(action.name, current, run); }
      catch (error) { if (error?.name !== "AbortError") toast(errorMessage(error), "error"); }
    });
    return button;
  }

  function sessionMenu(session) {
    const key = sessionKey(session);
    const actions = sessionActionItems(session, { sidebar: true, writable: writable(), run: liveRun(key) });
    const result = [];
    const exports = actions.filter(item => ["export", "export_json"].includes(item.name));
    for (const item of actions) {
      if (item.name === "export_json") continue;
      if (item.section && result.length) result.push(divider());
      if (item.name === "export" && exports.length > 1) result.push(menuPage(t("side.export"), "download",
        () => exports.map(action => menuAction(action, session))));
      else if (item.name === "clear") result.push(menuPage(t("side.advanced"), "settings", () => [menuAction(item, session)]));
      else result.push(menuAction(item, session));
    }
    return result;
  }

  function sidebarFocus(key) {
    return [...container.querySelectorAll("[data-sidebar-focus]")]
      .find((node) => node.dataset.sidebarFocus === key);
  }

  function updateTree(key, change) {
    focusRequest = { sidebar: key };
    openMenu = "";
    change();
    render();
  }

  function render() {
    if (organizer?.dragging()) return;
    const requestedFocus = focusRequest;
    focusRequest = null;
    const focused = document.activeElement;
    const retainedReadFocus = readNotice.contains(focused);
    const scrollTop = container.scrollTop;
    const retainedSidebarFocus = container.contains(focused)
      ? focused.dataset.sidebarFocus : "";
    const focusedMenu = focused?.closest?.(".session-menu");
    const retainedFocus = focusedMenu?.dataset.sessionKey === openMenu
      ? { key: openMenu, index: Number(focused.dataset.menuIndex) }
      : focused?.classList?.contains("session-more")
        ? { key: focused.dataset.sessionKey, index: -1 }
        : focused?.classList?.contains("session-item")
          ? { key: focused.dataset.sessionKey, index: -2 } : null;
    const menuScroll = openMenuNode?.scrollTop || 0;
    openMenuNode?.remove();
    openMenuNode = null;
    openMenuButton = null;
    let restoredFocus = false;
    const selected = navigation.get();
    const selectedKey = `${selected.projectId}/${selected.sessionId}`;
    const scoped = Boolean(quick || status === "trash" || status === "archived");
    const baseGroups = sidebarGroups({ sessions: quick ? buckets()[quick] : state.data?.items,
      projects: projectsStore.get().data?.items, status, query,
      locale: currentLocale(), projectSort, defaultProjectName: t("nav.defaultProject") });
    const groups = organizedSidebar(baseGroups, layoutStore.get());
    const workspaceView = layoutStore.get().view === "workspace";
    const searching = Boolean(query.trim());
    writeUiText(count, String(groups.total));
    container.setAttribute("aria-busy", String(coldRead(state) || layoutStore.busy()));
    clear(container);
    syncReadNotice();

    if (state.status === "error" && !state.updatedAt && !state.data?.items?.length) {
      openMenu = "";
      if (retainedReadFocus) readRetry.focus({ preventScroll: true });
      return;
    }
    if (coldRead(state)) {
      openMenu = "";
      container.append(element("div", { className: "empty-state",
        text: uiMessage("nav.loading", {}, "正在载入会话…") }));
      if (retainedReadFocus && readNotice.isConnected) readRetry.focus({ preventScroll: true });
      return;
    }

    const toolbar = element("div", { className: "sidebar-organize-toolbar", attrs: { role: "group", "aria-label": uiMessage("sidebar.views") } });
    for (const view of ["workspace", "timeline"]) {
      const button = element("button", { text: uiMessage(`sidebar.view.${view}`), attrs: { type: "button", title: uiMessage(`sidebar.view.${view}`),
        "data-sidebar-focus": `view:${view}`, "aria-pressed": String(layoutStore.get().view === view) } });
      button.disabled = !layoutStore.writable();
      button.addEventListener("click", () => { focusRequest = { sidebar: `view:${view}` }; void organizer.save(value => ({ ...value, view })); });
      toolbar.append(button);
    }
    container.append(toolbar);

    const icon = (name, className = "") => element("span", {
      className: `icon ${className}`, attrs: { "data-icon": name, "aria-hidden": "true" },
    });
    const toggleLabel = (name, expanded) => expanded
      ? t("nav.collapseGroup", { name }, `折叠 ${name}`)
      : t("nav.expandGroup", { name }, `展开 ${name}`);

    function toggleButton(key, name, body, className, iconName = "") {
      const expanded = searching || !collapsed.has(key);
      const button = element("button", { className, attrs: {
        type: "button", "data-sidebar-focus": key,
        "aria-label": toggleLabel(name, expanded), "aria-expanded": String(expanded),
        "aria-controls": body.id, title: name,
      } }, [iconName ? icon(iconName, "session-folder-icon") : null,
        element("span", { className: "session-group-name", text: name }),
        icon("chevron-down", "session-group-chevron")]);
      body.hidden = !expanded;
      button.disabled = searching;
      button.addEventListener("click", () => updateTree(key, () => {
        const next = new Set(collapsed);
        if (next.has(key)) next.delete(key); else next.add(key);
        if (layoutStore.writable()) void organizer.save(value => ({ ...value, collapsed: [...next] }));
        else { collapsed.clear(); for (const item of next) collapsed.add(item); }
      }));
      button.addEventListener("keydown", (event) => {
        if (isImeKey(event) || !["ArrowLeft", "ArrowRight"].includes(event.key)) return;
        event.preventDefault();
        if (event.key === "ArrowLeft" && expanded || event.key === "ArrowRight" && !expanded)
          button.click();
        else if (event.key === "ArrowRight")
          body.querySelector(".session-item, .session-group-main")?.focus();
      });
      return button;
    }

    function actionButton(label, iconName, focusKey, action, className) {
      const button = element("button", { className, attrs: {
        type: "button", "data-sidebar-focus": focusKey,
        "aria-label": label, title: label,
      } }, [icon(iconName)]);
      button.addEventListener("click", action);
      return button;
    }

    function attachMenu(key, button, entries) {
      const target = requestedFocus?.key === key ? requestedFocus :
        retainedFocus?.key === key ? retainedFocus : null;
      if (openMenu === key) {
        const menu = element("div", { className: "session-menu session-list-menu", attrs: {
          id: "sidebar-session-menu", role: "menu", "data-session-key": key,
          "aria-label": button.getAttribute("aria-label"),
        } }, entries());
        [...menu.children].forEach((item, index) => { item.dataset.menuIndex = String(index); });
        button.setAttribute("aria-controls", menu.id);
        menu.addEventListener("reposition", positionMenu);
        document.body.append(menu);
        openMenuNode = menu;
        openMenuButton = button;
      }
      if (target && target.index !== -2) {
        if (target.index < 0) button.focus({ preventScroll: true });
        else openMenuNode?.children[target.index]?.focus({ preventScroll: true });
        restoredFocus = true;
      }
    }

    function menuButton(key, label, focusKey, entries, className = "session-group-manage") {
      const button = actionButton(label, "more", focusKey, (event) => {
        event.stopPropagation();
        menuPoint = null;
        openMenu = openMenu === key ? "" : key;
        focusRequest = { key, index: openMenu && event.detail === 0 ? 0 : -1 };
        render();
      }, className);
      button.setAttribute("aria-haspopup", "menu");
      button.setAttribute("aria-expanded", String(openMenu === key));
      button.dataset.sessionKey = key;
      return { button, mount: () => attachMenu(key, button, entries) };
    }

    function option(label, focusKey, action, { tone = "neutral", checked, disabled = false, glyph = "more" } = {}) {
      const button = element("button", { attrs: { type: "button",
        role: checked === undefined ? "menuitem" : "menuitemradio",
        "aria-checked": checked === undefined ? null : String(checked), "data-tone": tone,
      } }, [menuIcon(glyph), element("span", { text: label }), checked === true
        ? element("span", { className: "session-menu-check", text: "✓", attrs: { "aria-hidden": "true" } }) : null]);
      button.disabled = disabled;
      button.addEventListener("click", async () => {
        focusRequest = { sidebar: focusKey };
        openMenu = "";
        render();
        try { await action(sidebarFocus(focusKey)); }
        catch (error) { toast(errorMessage(error), "error"); }
      });
      return button;
    }

    function section(key, label, controls = []) {
      const body = element("div", { className: "sidebar-section-body", attrs: { id: `sidebar-${key}` } });
      const toggle = scoped && key === "projects" ? element("button", { className: "sidebar-section-toggle",
        attrs: { type: "button", title: t("side.return"), "data-sidebar-focus": "section:projects" } },
        [icon("arrow-left"), element("span", { text: label })]) :
        toggleButton(`section:${key}`, label, body, "sidebar-section-toggle");
      if (scoped && key === "projects") toggle.onclick = () => changeScope("active");
      const heading = element("div", { className: "session-group-heading sidebar-section-heading" +
        (key === "projects" ? " project-list-heading" : "") },
        [toggle, ...controls.map((control) => control.button ?? control)]);
      const wrapper = element("section", { className: `sidebar-section sidebar-${key}`,
        attrs: { "aria-label": label } }, [heading, body]);
      if (key === "projects" && !scoped) {
        const live = element("button", { className: "sidebar-live-count", attrs: { type: "button" } });
        live.onclick = () => changeScope("active", "running");
        heading.insertBefore(live, toggle.nextSibling);
      }
      container.append(wrapper);
      for (const control of controls) control.mount?.();
      return body;
    }

    function dragHandle(key, label) {
      const button = element("button", { className: "sidebar-drag-handle", text: "⠿", attrs: {
        type: "button", "data-sidebar-drag": key, "data-sidebar-focus": `drag:${key}`,
        title: uiMessage("sidebar.dragHint"), "aria-label": uiMessage("sidebar.dragItem", { name: label }) } });
      button.disabled = !layoutStore.writable() || searching || !workspaceView;
      return button;
    }
    function appendSession(target, session, pinned = false) {
      const key = sessionKey(session);
      const project = projectsStore.get().data?.items?.find((item) => item.id === session.project_id);
      const label = session.title || t("nav.untitled", {}, "未命名任务");
      const button = element("button", { className: "session-item", attrs: {
        type: "button", "data-session-key": key,
        "aria-current": key === selectedKey ? "page" : null,
        title: `${label}\n${project?.name || session.project_id} · ${session.model_id || session.agent_id}`,
      } }, [element("span", { className: "session-item-label" }, [
        pinned ? icon("pin", "session-pin") : null,
        element("span", { className: "session-item-title", text: label }),
      ]), element("span", { className: "session-item-trailing" }, [
        element("span", { className: "session-run-indicator", attrs: { "aria-hidden": "true" } }),
        element("time", { className: "session-item-time", text: formatRelativeTime(sessionActivity(session)),
          attrs: { "data-relative-time": sessionActivity(session) } }),
      ]), element("span", { className: "sr-only session-item-status" }, [
        element("span", { className: "session-item-activity" }),
        element("span", { className: "session-item-unread" }),
      ])]);
      button.dataset.summary = button.title;
      if (multi) {
        button.setAttribute("aria-pressed", String(picked.has(key)));
        button.querySelector(".session-item-label").prepend(element("span", { className: "sidebar-check", text: picked.has(key) ? "✓" : "" }));
      }
      button.addEventListener("click", (event) => {
        if (multi || event.ctrlKey || event.metaKey || event.shiftKey) {
          event.preventDefault(); togglePick(key, event.shiftKey); return;
        }
        if (event.detail && (event.detail > 1 || (lastClick?.key === key && Date.now() - lastClick.time < 360))) {
          lastClick = null; startRename(key); return;
        }
        lastClick = event.detail ? { key, time: Date.now() } : null;
        anchor = key;
        const current = currentSession(key);
        if (current) onSelect(current, event);
      });
      const menu = menuButton(key, t("nav.actionsFor", { title: label }, `${label} 的操作`),
        `session-menu:${key}`, () => sessionMenu(session), "session-more");
      const row = element("li", { className: "session-item-row", attrs: {
        "data-status": session.status,
        "data-sidebar-key": `s:${key}`,
      } }, [button, menu.button]);
      if (rename?.key === key) { button.hidden = true; row.prepend(renameInput(rename)); }
      if (multi || (session.status !== "active" && !writable())) menu.button.hidden = true;
      target.append(row);
      menu.mount();
      const targetFocus = requestedFocus?.key === key ? requestedFocus : retainedFocus?.key === key ? retainedFocus : null;
      if (targetFocus?.index === -2) { button.focus({ preventScroll: true }); restoredFocus = true; }
    }

    function appendSessions(body, sessions, key, initialLimit = 5, pinned = false) {
      const windowed = sidebarWindow(sessions, limits.get(key) ?? initialLimit, selectedKey, searching);
      const list = element("ul", { className: "session-group-children" });
      body.append(list);
      if (!sessions.length) list.append(element("li", { className: "session-group-empty",
        text: uiMessage("nav.emptyGroup", {}, "暂无任务") }));
      for (const session of windowed.items) appendSession(list, session, pinned);
      if (windowed.remaining > 0) {
        const more = element("button", { className: "session-show-more", text: uiMessage("nav.showMore", {}, "显示更多"), attrs: {
          type: "button", "data-sidebar-focus": `more:${key}`,
          "aria-label": uiMessage("nav.showMoreTasks", { count: windowed.remaining }, `显示其余 ${windowed.remaining} 个任务`),
        } });
        more.addEventListener("click", () => updateTree(`more:${key}`, () => {
          limits.set(key, (limits.get(key) ?? initialLimit) + initialLimit);
        }));
        body.append(more);
      }
    }

    if (!scoped && groups.pinned.length) appendSessions(section("pinned", t("nav.pinned", {}, "已置顶")),
      groups.pinned, "pinned", groups.pinned.length, true);

    const manualProjects = layoutStore.get().placements.length > 0;
    function batch(action, items) {
      if (!items.length || !writable()) return;
      onBatch?.(action, items, () => { leaveSelection(); render(); });
    }
    function renderSelection() {
      const items = scopeItems();
      const selected = items.filter(item => picked.has(sessionKey(item)));
      const all = items.length > 0 && items.length === selected.length;
      const title = element("span", { className: "sidebar-pick-total", text: t("side.selected", { count: selected.length }) });
      // Keep section toggles available even if the project tree was collapsed.
      const heading = toolbar;
      heading.className = "session-group-heading sidebar-selection";
      heading.setAttribute("aria-label", t("side.multi"));
      for (const control of container.querySelectorAll(".session-group-new, .session-group-manage, .sidebar-live-count, .sidebar-drag-handle"))
        control.hidden = true;
      const button = (label, glyph, run) => actionButton(t(label), glyph, label, run, "session-group-manage");
      heading.replaceChildren(button(all ? "side.selectNone" : "side.selectAll", "review", () => {
        picked.clear(); if (!all) for (const session of items) picked.add(sessionKey(session)); render();
      }), title);
      const add = (action, label, glyph) => {
        const control = button(label, glyph, () => batch(action, selected));
        control.dataset.batchAction = action;
        control.disabled = !selected.length || !writable();
        if (selected.some(item => liveRun(sessionKey(item)))) {
          control.disabled = true; control.title = t("side.activeBlock");
        }
        if (action === "purge" || action === "trash") control.dataset.tone = "danger";
        heading.append(control);
      };
      if (status === "trash") { add("restore", "side.restore", "undo"); add("purge", "side.purge", "trash"); }
      else if (status === "archived") add("unarchive", "side.restore", "undo");
      else add("trash", "side.batchTrash", "trash");
      heading.append(button("sidebar.cancel", "close", () => { leaveSelection(); render(); }));
    }
    const listOptions = () => {
      const list = (label, glyph, action, opts) => option(t(label), "list-options", action, { glyph, ...opts });
      const items = [];
      const trash = (state.data?.items ?? []).filter(item => item.status === "trash");
      const archived = (state.data?.items ?? []).some(item => item.status === "archived");
      if (status === "active") {
        items.push(menuPage(t("side.filter"), "filter", () => {
          const sets = buckets();
          return [list("side.all", "menu", () => changeScope("active"), { checked: quick === "" }),
            ...["running", "waiting", "unread"].map((kind, i) => option(`${t(`side.${kind}`)} · ${sets[kind].length}`,
              "list-options", () => changeScope("active", kind), { checked: quick === kind, glyph: ["activity", "hand", "info"][i] }))];
        }));
      } else items.push(list("side.return", "arrow-left", () => changeScope("active")),
        list("side.search", "search", () => searchButton?.click()));
      if (writable()) items.push(list("side.multi", "review", () => { multi = true; render(); }, { disabled: !groups.total }));
      if (workspaceView && !scoped) {
        const expand = expanded => {
          const next = new Set(collapsed);
          if (expanded) next.delete("section:projects");
          for (const group of baseGroups.projects) {
            const key = `project:${group.id}`;
            if (expanded) next.delete(key); else next.add(key);
          }
          if (layoutStore.writable()) return organizer.save(value => ({ ...value, collapsed: [...next] }));
          collapsed.clear(); for (const key of next) collapsed.add(key); render();
        };
        items.push(divider(), menuPage(t("side.sort"), "folder", () => ["name", "recent"].map((sort, i) =>
          list(i ? "nav.sortProjectsRecent" : "nav.sortProjectsName", i ? "clock" : "folder", () =>
            organizer.save(value => ({ ...value, project_sort: sort, placements: [] })),
            { checked: !manualProjects && projectSort === sort, disabled: !layoutStore.writable() }))),
          list("nav.expandAll", "folder-open", () => expand(true)),
          list("nav.collapseAll", "folder", () => expand(false)));
      }
      items.push(divider());
      if (status === "active") {
        items.push(list("action.tasks", "terminal", () => onAction("tasks")));
        if (writable()) items.push(list("action.importJson", "file", () => onAction("import_json")));
      }
      if (status !== "trash") items.push(list("side.bin", "trash", () => changeScope("trash")));
      if (status === "trash") {
        if (archived) items.push(list("side.old", "clock", () => changeScope("archived")));
        if (writable()) items.push(list("side.emptyBin", "trash", () => batch("purge", trash),
          { tone: "danger", disabled: !trash.length || state.status === "error" }));
      }
      return items;
    };
    const options = menuButton("list:options", t("nav.listOptions", {}, "列表选项"), "list-options", listOptions);
    const projectLabel = status === "active" ? t("nav.projects", {}, "项目") :
      `${t("nav.projects", {}, "项目")} · ${t(`shell.status.${status}`)}`;
    function appendProject(target, group) {
      const key = `project:${group.id}`;
      const body = element("div", { className: "session-project-body", attrs: { id: `sidebar-project-${group.id}` } });
      const toggle = toggleButton(key, group.name, body, "session-group-main",
        searching || !collapsed.has(key) ? "folder-open" : "folder");
      const newLabel = t("nav.newInProject", { name: group.name }, `在 ${group.name} 项目新建任务`);
      const create = actionButton(newLabel, "compose", `new:${key}`, () => onNewInProject(group.id), "session-group-new");
      const projectOptions = menuButton(`menu:${key}`, t("nav.manageProject", { name: group.name }, `管理 ${group.name} 项目`),
        `menu:${key}`, () => {
          const projectItem = (label, glyph, action, disabled = false) => option(t(label), `menu:${key}`,
            origin => onProjectAction(action, group.id, origin), { glyph, disabled });
          const items = [option(t("project.newTask"), `menu:${key}`, () => onNewInProject(group.id), { glyph: "compose" })];
          if (onProjectAction) {
            items.push(projectItem("project.openDirectory", "folder-open", "open_directory"), divider(),
              projectItem("project.memory", "brain", "memory"));
            if (writable()) items.push(projectItem("handoff.title", "review", "handoff",
              !(state.data?.items ?? []).some(item => item.project_id === group.id && item.status === "active")),
              projectItem("transfer.sendProject", "monitor", "send_device"));
            if (group.project?.managed && writable()) items.push(divider(), projectItem("nav.projectSettings", "settings", "edit"));
          }
          return items;
        });
      const heading = element("div", { className: "session-group-heading session-project-heading" },
        [dragHandle(`p:${group.id}`, group.name), toggle, create, projectOptions.button]);
      target.append(element("div", { className: "session-project", attrs: { "data-project-id": group.id,
        "data-sidebar-key": `p:${group.id}` } }, [heading, body]));
      projectOptions.mount();
      appendSessions(body, group.sessions, key);
    }
    const controls = [options];
    if (workspaceView && !scoped && status === "active") {
      controls.push(actionButton(t("nav.addProject", {}, "添加项目"), "plus", "add-project",
        event => onAddProject?.(event.currentTarget), "session-group-new"));
    }
    const scopeLabel = quick ? t(`side.${quick}`) : status === "trash" ? t("side.bin") : t("side.old");
    const projectBody = section("projects", scoped ? `${scopeLabel} · ${groups.total}` :
      workspaceView ? projectLabel : t("sidebar.view.timeline"), controls);
    if (scoped) {
      const matches = scopeItems();
      if (matches.length) appendSessions(projectBody, matches, `filter:${quick || status}`, quick ? matches.length : 40);
      else projectBody.append(element("p", { className: "session-projects-empty",
        text: uiMessage(status === "trash" ? "nav.trashEmpty" : "side.empty") }));
    } else if (workspaceView) for (const group of groups.projects) appendProject(projectBody, group);
    else {
      const sessions = matchingSessions({ sessions: state.data?.items, projects: projectsStore.get().data?.items,
        status, query, locale: currentLocale(), defaultProjectName: t("nav.defaultProject") })
        .filter(session => !(session.status === "active" && session.pinned));
      for (const group of timelineSidebar(sessions)) {
        const label = element("p", { className: "sidebar-time-heading", text: uiMessage(`sidebar.date.${group.id}`) });
        projectBody.append(label); appendSessions(projectBody, group.sessions, `date:${group.id}`, 20);
      }
    }
    if (workspaceView && !scoped && !groups.projects.length) {
      const key = searching ? "nav.noMatch" : status === "trash" ? "nav.trashEmpty" :
        status === "archived" ? "nav.noArchivedSessions" : "nav.noProjects";
      projectBody.append(element("p", { className: "session-projects-empty", text: uiMessage(key) }));
    }

    if (!scoped && workspaceView) {
      const createDefault = actionButton(t("nav.newInDefaultProject", {}, "在默认项目新建任务"), "compose", "new:tasks",
        () => onNewInProject("default"), "session-group-new");
      const tasksBody = section("tasks", t("nav.tasks", {}, "任务"), status === "active" ? [createDefault] : []);
      if (!groups.tasks.length) {
        const key = searching ? "nav.noMatch" : status === "trash" ? "nav.trashEmpty" :
          status === "archived" ? "nav.noArchivedSessions" : "nav.emptyGroup";
        tasksBody.append(element("p", { className: "session-group-empty", text: uiMessage(key) }));
      } else appendSessions(tasksBody, groups.tasks, "tasks", 20);
    }

    if (multi) renderSelection();
    if (openMenu && !openMenuNode) openMenu = "";
    mountIcons(container);
    container.scrollTop = scrollTop;
    const controlKey = requestedFocus?.sidebar || retainedSidebarFocus;
    const control = controlKey && sidebarFocus(controlKey);
    if (!restoredFocus && control) { control.focus({ preventScroll: true }); restoredFocus = true; }
    if (!restoredFocus && (requestedFocus || retainedFocus)) {
      // Once the final page is expanded, its More button disappears. Keep
      // keyboard focus at the newly revealed end of that group.
      const expandedKey = controlKey?.startsWith("more:") ? controlKey.slice(5) : "";
      const expandedGroup = expandedKey ? (sidebarFocus(expandedKey) ?? sidebarFocus(`section:${expandedKey}`)) : null;
      const expandedBody = expandedGroup ? document.getElementById(expandedGroup.getAttribute("aria-controls")) : null;
      const expandedTasks = [...(expandedBody?.querySelectorAll(".session-item") ?? [])];
      (expandedTasks.at(-1) ?? container.querySelector('.session-item[aria-current="page"]') ??
        container.querySelector(".session-item, .sidebar-section-toggle") ?? filter).focus();
    }
    syncIndicators();
    if (retainedReadFocus && !restoredFocus)
      (readNotice.isConnected ? readRetry :
        container.querySelector('.session-item[aria-current="page"]') ?? searchButton ?? filter)
        .focus({ preventScroll: true });
    // Menus can be created while their project is still detached. Measure
    // only after the complete tree, saved scroll and requested focus are settled.
    positionMenu();
    if (openMenuNode) openMenuNode.scrollTop = menuScroll;
  }

  organizer = createSidebarOrganizer({ container, store: layoutStore, render });
  let owner;
  const unsubscribeTarget = subscribeTarget(target => {
    const next = JSON.stringify([target.selected, target.runtimeChanged]);
    if (owner && next !== owner) {
      leaveSelection(); rename = checkpoint = lastClick = menuPoint = focusRequest = null;
      quick = query = openMenu = previousSelection = "";
      filter.value = status = "active"; limits.clear(); collapsed.clear();
      latestRuns = []; activities.clear(); unread.clear();
      container.scrollTop = 0; render();
    }
    owner = next;
  });
  const unsubscribeStore = store.subscribe((next) => {
    state = next;
    const key = storeContentKey(next);
    if (key !== renderedStoreKey) {
      renderedStoreKey = key;
      render();
    } else {
      container.setAttribute("aria-busy", String(coldRead(next) || layoutStore.busy()));
      syncTimes();
      syncIndicators();
    }
    syncReadNotice();
  });
  const unsubscribeProjects = projectsStore.subscribe(render);
  const unsubscribeNavigation = navigation.subscribe(() => {
    organizer.cancel(); organizer.close();
    const selected = navigation.get();
    const key = `${selected.projectId}/${selected.sessionId}`;
    if (!checkpoint && key !== previousSelection && selected.projectId) {
      const section = selected.projectId === "default" ? "tasks" : "projects";
      collapsed.delete(`section:${section}`);
      collapsed.delete(`project:${selected.projectId}`);
      if (selected.sessionId) collapsed.delete("section:pinned");
      previousSelection = key;
    }
    openMenu = "";
    render();
  });
  const unsubscribeLocale = subscribeLocale(render);
  const unsubscribeRuns = runsStore?.subscribe((snapshot) => {
    // An unreadable refresh is not evidence that a task has stopped.
    if (!["ready", "idle"].includes(snapshot.status)) return;
    latestRuns = snapshot.data?.items ?? [];
    const next = sessionRunActivities(latestRuns);
    const changed = activities.size !== next.size || [...next].some(([id, value]) => activities.get(id) !== value);
    activities = next;
    if (changed && (quick || openMenu || multi)) render(); else syncIndicators();
  });
  function onFilterChange() {
    changeScope(filter.value);
  }
  filter.addEventListener("change", onFilterChange);
  function sessionButtons() {
    return [...container.querySelectorAll(".session-item")]
      .filter((button) => button.getClientRects().length);
  }
  function onSessionKeyDown(event) {
    if (event.defaultPrevented || isImeKey(event) || event.altKey ||
        event.ctrlKey || event.metaKey ||
        !event.target?.classList?.contains("session-item")) return;
    const key = event.target.dataset.sessionKey;
    if (event.key === "F2") { event.preventDefault(); startRename(key); return; }
    if (event.key === "Delete" && writable() && status === "active") {
      event.preventDefault();
      if (multi) { container.querySelector("[data-batch-action=trash]")?.click(); return; }
      const item = currentSession(key), run = liveRun(key);
      if (item) void Promise.resolve(onAction(run ? "stopTrash" : "trash", item, run)).catch(error => toast(errorMessage(error), "error"));
      return;
    }
    const buttons = sessionButtons();
    const index = buttons.indexOf(event.target);
    if (index < 0) return;
    if (event.key === "ArrowLeft") {
      const parent = event.target.closest(".session-project");
      if (parent) {
        event.preventDefault();
        parent.querySelector(".session-group-main")?.focus();
      }
      return;
    }
    if (event.key === "ArrowDown") {
      event.preventDefault();
      buttons[(index + 1) % buttons.length].focus();
    } else if (event.key === "ArrowUp") {
      event.preventDefault();
      if (index === 0) (searchButton ?? filter).focus();
      else buttons[index - 1].focus();
    }
  }
  const removeGestures = installSidebarGestures(container, (target, x, y) => {
    if (multi || rename) return true;
    const key = target.closest(".session-item-row")?.dataset.sidebarKey.slice(2) ||
      target.closest(".session-project-heading")?.querySelector(".session-group-manage")?.dataset.sessionKey || "list:options";
    if (!sidebarFocus("list-options")) return false;
    const item = target.closest(".session-item-row") && currentSession(key);
    if (item && item.status !== "active" && !writable()) return true;
    menuPoint = { key, x, y }; openMenu = key; focusRequest = { key, index: 0 }; render();
    return true;
  });
  container.addEventListener("keydown", onSessionKeyDown);
  container.addEventListener("scroll", onListScroll);
  sidebar?.addEventListener("scroll", onSidebarScroll);
  window.addEventListener("resize", positionMenu);
  window.visualViewport?.addEventListener("resize", positionMenu);
  window.visualViewport?.addEventListener("scroll", positionMenu);
  document.addEventListener("pointerdown", onOutsidePointerDown);
  document.addEventListener("focusin", onFocusIn);
  document.addEventListener("keydown", onDismissKeyDown);

  function currentMenu() {
    return openMenuNode?.dataset.sessionKey === openMenu ? openMenuNode : null;
  }

  function closeMenu(restoreFocus = false) {
    const menu = currentMenu();
    const more = openMenuButton;
    openMenu = "";
    menu?.remove();
    openMenuNode = null;
    openMenuButton = null;
    if (more) {
      more.setAttribute("aria-expanded", "false");
      if (restoreFocus) more.focus();
    }
  }

  function onOutsidePointerDown(event) {
    const menu = currentMenu();
    if (menu && !menu.contains(event.target) && !openMenuButton?.contains(event.target))
      closeMenu();
  }

  function onFocusIn(event) {
    const menu = currentMenu();
    if (menu && !menu.contains(event.target) && !openMenuButton?.contains(event.target))
      closeMenu();
  }

  function onListScroll() {
    if (!openMenuButton) return;
    const anchor = openMenuButton.getBoundingClientRect();
    const bounds = container.getBoundingClientRect();
    if (anchor.bottom <= bounds.top || anchor.top >= bounds.bottom ||
        anchor.bottom <= 0 || anchor.top >= window.innerHeight) closeMenu();
    else positionMenu();
  }

  function onSidebarScroll() {
    // The drawer itself can scroll on short screens. A menu anchored to a
    // moving row should close rather than float over unrelated controls.
    if (currentMenu()) closeMenu();
  }

  function onDismissKeyDown(event) {
    const menu = currentMenu();
    if (!menu) {
      if (event.key === "Escape" && !event.defaultPrevented && !isImeKey(event) &&
          (event.target === document.body || container.contains(event.target)) &&
          !document.querySelector("dialog[open]") && (multi || quick || status !== "active")) {
        event.preventDefault();
        if (multi) { leaveSelection(); render(); } else changeScope("active");
      }
      return;
    }
    if (event.key === "ArrowLeft" && menu.querySelector("[data-back]")) {
      event.preventDefault(); menu.querySelector("[data-back]").click(); return;
    }
    if (event.key === "ArrowRight" && document.activeElement?.getAttribute("aria-haspopup") === "menu") {
      event.preventDefault(); document.activeElement.click(); return;
    }
    if (event.key === "Escape") {
      if (isImeKey(event)) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      closeMenu(true);
      return;
    }
    if (!menu.contains(event.target) && !openMenuButton?.contains(event.target))
      return;
    const items = [...menu.querySelectorAll('button[role]:enabled')];
    const index = items.indexOf(document.activeElement);
    let next = index;
    if (event.key === "ArrowDown") next = index < 0 ? 0 : (index + 1) % items.length;
    else if (event.key === "ArrowUp") next = index < 0 ? items.length - 1
      : (index - 1 + items.length) % items.length;
    else if (event.key === "Home") next = 0;
    else if (event.key === "End") next = items.length - 1;
    else return;
    event.preventDefault();
    items[next]?.focus();
  }

  function showProject(projectId, focus) {
    if (quick || status !== "active" || multi) changeScope("active");
    status = "active"; filter.value = status; query = ""; openMenu = "";
    const isParent = key => key === "section:projects" || (projectId && key === `project:${projectId}`);
    collapsed.delete("section:projects");
    if (projectId) collapsed.delete(`project:${projectId}`);
    render();
    function scrollToProject() {
      const control = sidebarFocus(projectId ? `menu:project:${projectId}` : "section:projects") ?? sidebarFocus("section:projects");
      if (focus) control?.focus();
      control?.scrollIntoView({ block: "nearest" });
    }
    const layout = layoutStore.get();
    if (layoutStore.writable() && (layout.view !== "workspace" || layout.collapsed.some(isParent))) {
      void organizer.save(value => ({ ...value, view: "workspace", collapsed: value.collapsed.filter(key => !isParent(key)) }))
        .then(saved => { if (saved && !openMenu && status === "active" && !query) scrollToProject(); });
    } else scrollToProject();
  }

  return Object.freeze({
    setQuery(value) { query = value; container.scrollTop = 0; render(); },
    setUnread(keys) {
      const next = new Set(keys);
      const changed = next.size !== unread.size || [...next].some(key => !unread.has(key));
      unread = next;
      if (changed && (quick === "unread" || openMenu === "list:options")) render(); else syncIndicators();
    },
    resetLayout() { organizer.reset(); },
    focusProjects(projectId) { showProject(projectId, true); },
    revealProject(projectId) { showProject(projectId, false); },
    showActive() { changeScope("active"); },
    destroy() {
      removeGestures(); layoutStore.destroy(); organizer.destroy();
      unsubscribeTarget();
      unsubscribeStore();
      unsubscribeProjects();
      unsubscribeNavigation();
      unsubscribeLocale();
      unsubscribeRuns?.();
      filter.removeEventListener("change", onFilterChange);
      openMenuNode?.remove();
      container.removeEventListener("keydown", onSessionKeyDown);
      container.removeEventListener("scroll", onListScroll);
      sidebar?.removeEventListener("scroll", onSidebarScroll);
      window.removeEventListener("resize", positionMenu);
      window.visualViewport?.removeEventListener("resize", positionMenu);
      window.visualViewport?.removeEventListener("scroll", positionMenu);
      document.removeEventListener("pointerdown", onOutsidePointerDown);
      document.removeEventListener("focusin", onFocusIn);
      document.removeEventListener("keydown", onDismissKeyDown);
    },
  });
}

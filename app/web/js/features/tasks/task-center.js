import { t, subscribeLocale } from "../../i18n.js";
import { element, formatRelativeTime } from "../../utils/dom.js";
import { runActivity, activityKind, activityText, sessionRunOutcomes } from "../sessions/run-activity.js";

const key = item => item.project_id + "/" + (item.session_id || item.id);
export function taskGroups({ runs, sessions, tasks }) {
  const groups = { live: [], wait: [], background: [], recent: [] };
  const known = new Map(sessions.map(item => [key(item), item]));
  const active = new Set();
  for (const run of runs) {
    const activity = runActivity(run);
    if (!activity || !run.project_id || !run.session_id) continue;
    active.add(key(run));
    const group = activityKind(activity) === "waiting" ? groups.wait : groups.live;
    group.push({ session: known.get(key(run)) ?? { project_id: run.project_id, id: run.session_id },
      run, activity, time: run.started_at || run.created_at });
  }
  const outcomes = sessionRunOutcomes(runs, sessions);
  const ended = new Map();
  for (const run of runs) if (run.terminal)
    ended.set(key(run), Math.max(ended.get(key(run)) || 0, run.ended_at || 0));
  for (const [id, activity] of outcomes) {
    const session = known.get(id);
    if (!active.has(id) && session?.status === "active")
      groups.recent.push({ session, activity, time: Math.max(session.last_run_at || 0, ended.get(id) || 0) });
  }
  groups.recent.sort((a,b) => b.time - a.time);
  groups.recent = groups.recent.slice(0, 12);
  groups.background = tasks.filter(task => task.terminal === false)
    .map(task => ({ task, time: task.started_at || task.created_at }));
  return groups;
}

export function createTaskCenter({ runsStore, sessionsStore, projectsStore, tasksStore, runStops,
  targetState, subscribeTarget, navigation, closeDrawers, openTasks, refresh, writable }) {
  const get = id => document.getElementById(id);
  const dialog = get("task-center"), list = get("center-items"), status = get("center-status");
  const badge = get("task-center-active"), button = get("open-task-center");
  let timer = 0, view = "", target = "";
  const targetKey = () => JSON.stringify([targetState().selected, targetState().runtimeChanged]);
  const items = store => store.get().data?.items ?? [];
  function draw() {
    const runs = items(runsStore), tasks = items(tasksStore);
    const count = runs.filter(run => !run.terminal).length;
    badge.hidden = !count; badge.textContent = String(count);
    if (!dialog.open) return;
    if (targetKey() !== target) { dialog.close(); return; }
    const projects = new Map(items(projectsStore).map(p => [p.id, p.name]));
    const groups = taskGroups({ runs, sessions: items(sessionsStore), tasks });
    const stale = !!runsStore.get().error || !!tasksStore.get().error || !targetState().connected;
    const loading = !runsStore.get().updatedAt;
    const msg = stale ? t("center.stale") : loading ? t("center.loading") :
      Object.values(groups).some(group => group.length) ? "" : t("center.empty");
    status.hidden = !msg; status.textContent = msg;
    get("center-device").textContent = targetState().selected?.name || t("devices.local");
    const output = document.createDocumentFragment();
    for (const [group, label] of Object.entries({ live: "run.running", wait: "center.wait",
      background: "center.background", recent: "center.recent" })) {
      if (!groups[group].length) continue;
      output.append(element("h3", { text: t(label) + " · " + groups[group].length }));
      for (const { run, task, session, activity, time } of groups[group]) {
        const title = task?.label || session?.title || run?.agent_id || t("nav.untitled");
        const detail = task ? [t("task.kind." + task.kind), t("task.state." + task.state)] :
          [projects.get(session.project_id) || session.project_id,
            run?.goal_continuation && t("goal.title"), activityText(activity)];
        const open = element("button", { className: "session-search-result",
          attrs: { type: "button", title: [title, ...detail.filter(Boolean)].join(" · ") } }, [
          element("span", { className: "session-search-result-copy" }, [
            element("strong", { text: title }), element("small", { text: detail.filter(Boolean).join(" · ") })]),
          element("time", { className: "session-search-result-time", text: formatRelativeTime(time) })]);
        open.dataset.centerKey = task ? "task-" + task.id : key(session);
        open.onclick = () => {
          if (target !== targetKey()) return;
          dialog.close(); closeDrawers();
          if (task) openTasks(); else navigation.select(session.project_id, session.id);
        };
        const row = element("div", { className: "center-row", attrs: { "data-kind": activityKind(activity) } }, [open]);
        if (run && writable() && !stale && !["stopping", "finishing"].includes(activity)) {
          const pending = runStops.has(run.id);
          const stop = element("button", { className: "center-stop", text: t(pending ? "task.stopping" : "task.stop"),
            attrs: { type: "button", "aria-label": t("task.stop") + " " + title } });
          stop.dataset.centerKey = "stop-" + run.id;
          stop.disabled = pending;
          stop.onclick = () => {
            if (target !== targetKey() || !writable()) return;
            const current = items(runsStore).find(r => r.id === run.id && key(r) === key(run));
            if (current && !current.terminal && !current.cancel_requested) runStops.request(current);
            draw();
          };
          row.append(stop);
        }
        output.append(row);
      }
    }
    const stamp = JSON.stringify([output.textContent, [...output.querySelectorAll("button")].map(b => b.dataset.centerKey)]);
    if (view === stamp) return;
    const focus = document.activeElement?.dataset.centerKey;
    list.replaceChildren(output); view = stamp;
    if (focus) ([...list.querySelectorAll("button")].find(b => b.dataset.centerKey === focus) ||
      get("center-close")).focus({ preventScroll: true });
  }
  for (const store of [runsStore, tasksStore, sessionsStore, projectsStore]) store.subscribe(draw);
  subscribeTarget(draw);
  subscribeLocale(draw);
  button.onclick = () => {
    if (dialog.open) return;
    target = targetKey(); view = ""; dialog.showModal(); draw(); void refresh();
    timer = setInterval(draw, 2000);
  };
  get("center-close").onclick = () => dialog.close();
  dialog.addEventListener("close", () => { clearInterval(timer); list.replaceChildren(); view = ""; });
}

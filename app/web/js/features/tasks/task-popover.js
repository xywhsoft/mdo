import { subscribeLocale, t } from "../../i18n.js";
import { menuIcon } from "../../components/icons.js";
import { element } from "../../utils/dom.js";
import { reconcileCards } from "../../utils/reconcile.js";
import { taskBelongsToSession } from "./task-owner.js";

const failed = item => ["failed", "timed_out", "lost"].includes(item.state);
const needsAnswer = item => !item.terminal && !item.stop_requested && item.pending_questions > 0;
const identity = item => JSON.stringify([item.id, item.created_at, item.owner_run_id, item.owner_agent_id]);

export function elapsedLabel(start, end = 0) {
  if (!(start > 0)) return "";
  const seconds = Math.max(0, Math.floor(((end || Date.now() * 1000) - start) / 1000000));
  return Math.floor(seconds / 60) + ":" + String(seconds % 60).padStart(2, "0");
}

// The event stream and the task table can see the same delegation at different times.
export function sessionJobs(route, tasks, agents = []) {
  if (route.view !== "workspace" || !route.sessionId) return [];
  const list = tasks.filter(row => taskBelongsToSession(row, route.projectId, route.sessionId));
  const linked = new Set();
  const rows = list.map(task => {
    if (task.kind !== "agent") return task;
    const agent = agents.find(a => a.taskId && String(a.taskId) === String(task.id) &&
      (!task.owner_run_id || !a.parentRun || String(task.owner_run_id) === String(a.parentRun)) &&
      (!task.created_at || !a.start || task.created_at <= a.start));
    if (!agent) return task;
    linked.add(agent.key);
    return { ...task, child: agent.key, label: agent.title };
  });
  for (const agent of agents) {
    if (linked.has(agent.key)) continue;
    rows.push({ id: agent.key, child: agent.key, label: agent.title, kind: "agent",
      created_at: agent.start, ended_at: agent.end, state: agent.state, terminal: agent.state !== "running" });
  }
  return rows;
}

function button(className, children = []) {
  return element("button", { className, attrs: { type: "button" } }, children);
}

export function createTaskPopover({ navigation, tasksStore, anchors, onOpen, onAgent }) {
  const title = element("strong");
  const list = element("div", { className: "jobs-list" });
  const all = button("jobs-all");
  const panel = element("section", { className: "jobs-panel", attrs: { id: "session-jobs", hidden: "" } },
    [title, list, all]);
  document.body.append(panel);
  const triggers = anchors.map(anchor => {
    const trigger = button("jobs-toggle", [menuIcon("activity"), element("span"), element("b")]);
    trigger.setAttribute("aria-controls", panel.id);
    trigger.setAttribute("aria-expanded", "false");
    trigger.hidden = true;
    anchor.before(trigger);
    trigger.addEventListener("click", () => {
      if (active) { close(); return; }
      active = trigger;
      panel.hidden = false;
      trigger.setAttribute("aria-expanded", "true");
      render();
      position();
      (list.querySelector("button") || all).focus({ preventScroll: true });
    });
    return trigger;
  });
  const rows = new Map(), seen = new Set();
  let scope, active, previous, finished = 0, clock = 0, agents = [];
  function position() {
    if (!active) return;
    const rect = active.getBoundingClientRect();
    if (!rect.width) { close(false); return; }
    panel.style.top = (rect.bottom + 6) + "px";
    panel.style.right = Math.max(8, Math.min(innerWidth - panel.offsetWidth - 8, innerWidth - rect.right)) + "px";
  }
  function close(focus = true, read = true) {
    if (!active) return;
    const opener = active;
    if (read) for (const [id, row] of rows) if (failed(row.task)) seen.add(id);
    opener.setAttribute("aria-expanded", "false");
    active = null;
    panel.hidden = true;
    clearInterval(clock); clock = 0;
    rows.clear();
    list.replaceChildren();
    render();
    if (focus && !opener.hidden) opener.focus({ preventScroll: true });
  }
  function newRow() {
    const name = element("span"), meta = element("small");
    const row = { name, meta, node: button("jobs-row", [element("span", {}, [name, meta]), menuIcon("chevron-right")]) };
    row.node.addEventListener("click", () => {
      const task = row.task;
      close();
      if (task.child && onAgent) onAgent(task.child);
      else onOpen(task.id);
    });
    return row;
  }
  function render() {
    const route = navigation.get();
    const key = JSON.stringify([route.view, route.projectId, route.sessionId]);
    if (key !== scope) {
      scope = key; previous = null; agents = []; seen.clear();
      clearTimeout(finished); finished = 0;
      close(false, false);
    }
    const snapshot = tasksStore.get();
    const jobs = sessionJobs(route, snapshot.data?.items ?? [], agents);
    const live = jobs.filter(j => !j.terminal);
    const failures = jobs.filter(j => failed(j) && !seen.has(identity(j)));
    const pending = live.filter(needsAnswer).length;
    if (previous?.size && !live.length && jobs.some(job => job.state === "succeeded" &&
        previous.has(identity(job))) && !failures.length && snapshot.status !== "error") {
      clearTimeout(finished);
      finished = setTimeout(() => { finished = 0; render(); }, 3500);
    }
    previous = new Set(live.map(identity));
    const label = pending ? t("jobs.attention", { count: pending }) :
      failures.length ? t("jobs.failed", { count: failures.length }) :
        live.length ? t("jobs.running", { count: live.length }) : t("jobs.complete");
    for (const trigger of triggers) {
      trigger.hidden = !live.length && !failures.length && !finished && !active;
      trigger.dataset.tone = pending ? "pending" : failures.length ? "failed" : live.length ? "running" : "done";
      trigger.setAttribute("aria-label", pending || failures.length ?
        label + " · " + t("jobs.running", { count: live.length }) : label);
      trigger.title = trigger.getAttribute("aria-label");
      trigger.children[1].textContent = !live.length && !failures.length ? label : t("timeline.running");
      trigger.lastChild.textContent = live.length ? String(live.length) : failures.length ? "!" : "✓";
    }
    if (!active) return;
    title.textContent = t("jobs.current") + " · " + label;
    all.textContent = t("jobs.all");
    const ordered = [], kept = new Set();
    const focused = list.contains(document.activeElement);
    for (const item of [...live.filter(needsAnswer), ...failures, ...live.filter(j => !needsAnswer(j))]) {
      const id = identity(item);
      if (kept.has(id)) continue;
      kept.add(id);
      let row = rows.get(id);
      if (!row) {
        row = newRow();
        row.node.prepend(menuIcon(item.kind === "agent" ? "branch" : item.kind === "process" ? "terminal" : "activity"));
        rows.set(id, row);
      }
      row.task = item;
      const name = item.label || t("task.fallback", { id: item.id });
      if (row.name.textContent !== name) row.name.textContent = name;
      row.node.title = name;
      row.node.dataset.tone = needsAnswer(item) ? "pending" : failed(item) ? "failed" : "";
      const status = needsAnswer(item) ? t("task.awaitingAnswer") :
        item.stop_requested && !item.terminal ? t("task.stopping") : t("task.state." + item.state);
      row.meta.textContent = [t("task.kind." + item.kind), status,
        elapsedLabel(item.started_at || item.created_at, item.ended_at)].filter(Boolean).join(" · ");
      ordered.push(row.node);
    }
    for (const id of rows.keys()) if (!kept.has(id)) rows.delete(id);
    reconcileCards(list, ordered);
    if (focused && !list.contains(document.activeElement)) all.focus({ preventScroll: true });
    if (!clock) clock = setInterval(render, 1000);
  }
  all.addEventListener("click", () => { close(); onOpen(); });
  function outside(e) {
    if (active && !panel.contains(e.target) && !active.contains(e.target)) close(false);
  }
  function escape(e) {
    if (active && e.key === "Escape" && !e.isComposing) {
      e.preventDefault(); e.stopPropagation(); close();
    }
  }
  document.addEventListener("pointerdown", outside, true);
  document.addEventListener("focusin", outside, true);
  document.addEventListener("keydown", escape, true);
  window.addEventListener("resize", position);
  const off = [navigation.subscribe(render), tasksStore.subscribe(render), subscribeLocale(render)];
  render();
  return {
    setAgents(value) { agents = value; render(); },
    destroy() {
      for (const fn of off) fn();
      clearTimeout(finished); clearInterval(clock);
      document.removeEventListener("pointerdown", outside, true);
      document.removeEventListener("focusin", outside, true);
      document.removeEventListener("keydown", escape, true);
      window.removeEventListener("resize", position);
      for (const node of [...triggers, panel]) node.remove();
    },
  };
}

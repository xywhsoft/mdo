import { t } from "../../i18n.js";
import { menuIcon } from "../../components/icons.js";
import { element } from "../../utils/dom.js";
import { reconcileCards } from "../../utils/reconcile.js";
import { createResourceStore } from "../../state/store.js";
import { elapsedLabel } from "../tasks/task-popover.js";

const role = agent => agent.role === "subagent.general" ? t("branch.general") :
  agent.role || t("timeline.subagent");
const text = (node, value) => { if (node.textContent !== value) node.textContent = value; };
const button = (className, children) => element("button",
  { className, attrs: { type: "button" } }, children);

function measure(clock, agent) {
  if (agent.state === "running" && agent.start) clock.dataset.agentTime = agent.start;
  else delete clock.dataset.agentTime;
  text(clock, elapsedLabel(agent.start, agent.end));
}

export function refreshDurations(container) {
  const clocks = container.querySelectorAll("[data-agent-time]");
  for (const clock of clocks) text(clock, elapsedLabel(Number(clock.dataset.agentTime)));
  return clocks.length > 0;
}

function agentButton(key, open) {
  const title = element("strong"), caption = element("small"), summary = element("small");
  const state = element("span"), clock = element("small");
  const node = button("agent-node", [
    menuIcon("branch"),
    element("span", { className: "agent-copy" }, [
      element("span", { className: "agent-name" }, [title, caption]), summary,
    ]),
    element("span", { className: "agent-status" }, [state, clock]), menuIcon("chevron-right"),
  ]);
  node.dataset.agentKey = key;
  node.addEventListener("click", () => open(key, node));
  return { node, update(agent) {
    node.dataset.state = agent.state;
    text(title, agent.title);
    text(caption, role(agent));
    text(summary, agent.summary);
    summary.hidden = !agent.summary || agent.title === agent.summary;
    text(state, t(`task.state.${agent.state}`));
    node.title = [agent.title, role(agent), agent.summary].filter(Boolean).join(" · ");
    measure(clock, agent);
  } };
}

export function agentGroupNode(entry, open) {
  const rows = new Map();
  const list = element("div");
  const more = button("agent-more");
  const node = element("li", { className: "timeline-item agent-nodes", attrs: { "data-kind": "agent-group" } },
    [list, more]);
  let expanded = false;
  function update(next) {
    entry = next;
    const visible = expanded ? entry.agents : entry.agents.slice(0, 3);
    const retained = new Set();
    const ordered = visible.map(agent => {
      retained.add(agent.key);
      if (!rows.has(agent.key)) rows.set(agent.key, agentButton(agent.key, open));
      const row = rows.get(agent.key);
      row.update(agent);
      return row.node;
    });
    for (const key of rows.keys()) if (!retained.has(key)) rows.delete(key);
    reconcileCards(list, ordered);
    more.hidden = entry.agents.length <= 3;
    more.setAttribute("aria-expanded", String(expanded));
    text(more, expanded ? t("branch.collapse") : t("branch.expand", { count: entry.agents.length - 3 }));
  }
  more.addEventListener("click", () => { expanded = !expanded; update(entry); });
  update(entry);
  return { node, update };
}

// Keep the original pane mounted: its stream, scroll anchor, editor, selection
// and pending approvals continue to belong to the real session, not a copy.
export function createAgentThreads({ workspace, navigation, createView, onJobs, taskIdFor, onTask,
  beforeOpen, canStopRoot, stopRoot, loadOlder, subscribeTarget }) {
  const main = workspace.querySelector(".conversation");
  const backLabel = element("span");
  const back = button("agent-back", [menuIcon("arrow-left"), backLabel]);
  const title = element("strong");
  const peers = element("select", { className: "agent-peers" });
  const heading = element("header", { className: "agent-heading" }, [back, title, peers]);
  const info = element("span"), status = element("span"), elapsed = element("span");
  const stats = element("div", { className: "agent-stats" }, [info, status, elapsed]);
  const list = element("ol", { className: "timeline", attrs: { "aria-live": "polite" } });
  const older = button("conversation-gap");
  const bottom = button("to-bottom", [element("span", { text: "↓" })]);
  const scroller = element("section", { className: "conversation agent-scroll" }, [older, list, bottom]);
  const readOnly = element("span");
  const action = button("agent-action");
  const footer = element("footer", { className: "agent-footer" }, [readOnly, action]);
  const pane = element("section", { className: "agent-thread", attrs: { hidden: "" } },
    [heading, stats, scroller, footer]);
  workspace.append(pane);
  const store = createResourceStore();
  let tree, data, view, current = "", timer, opener, origin, peerSignature = "";
  function matches() {
    const route = navigation.get();
    return data?.sessionId && route.view === "workspace" && route.projectId === data.projectId &&
      route.sessionId === data.sessionId;
  }
  function close(focus = true) {
    if (!current) return;
    current = "";
    clearInterval(timer);
    view?.destroy();
    view = null;
    store.reset();
    list.replaceChildren();
    pane.hidden = true;
    main.inert = false;
    workspace.removeAttribute("data-agent-thread");
    if (focus) {
      const original = opener?.isConnected ? opener : [...main.querySelectorAll("[data-agent-key]")]
        .find(node => node.dataset.agentKey === origin);
      (original || main.querySelector("#timeline"))?.focus({ preventScroll: true });
    }
    opener = null;
  }
  function refreshAction() {
    const agent = tree?.branches.get(current);
    if (!agent || !matches()) return;
    action.hidden = agent.taskId ? !taskIdFor(current) :
      !(agent.state === "running" && canStopRoot(agent));
    text(action, t(agent.taskId ? "branch.task" : "branch.stopRoot"));
  }
  function paint() {
    const agent = tree?.branches.get(current);
    if (!agent || !matches()) { close(false); return; }
    const parent = tree.branches.get(agent.parent);
    const siblings = (parent || tree).children;
    text(backLabel, t(parent ? "branch.parent" : "branch.main"));
    back.title = parent?.title || backLabel.textContent;
    text(title, agent.title);
    title.title = agent.title;
    const signature = JSON.stringify(siblings.map(row => [row.key, row.title]));
    if (peerSignature !== signature) {
      peers.replaceChildren(...siblings.map(row => element("option", { text: row.title, attrs: { value: row.key } })));
      peerSignature = signature;
    }
    peers.hidden = siblings.length < 2;
    peers.value = current;
    peers.setAttribute("aria-label", t("branch.sibling"));
    const usage = agent.calls ? t("branch.usage", { input: agent.input, output: agent.output }) : "";
    text(info, [role(agent), agent.model, usage].filter(Boolean).join(" · "));
    text(status, t(`task.state.${agent.state}`));
    status.dataset.state = agent.state;
    measure(elapsed, agent);
    text(readOnly, t("shell.permission.readOnly"));
    refreshAction();
    bottom.setAttribute("aria-label", t("conversation.toBottom"));
    older.hidden = !agent.partial;
    older.disabled = !data.hasOlder || data.loadingHistory;
    text(older, t(data.hasOlder ? "timeline.loadOlder" : "branch.partial"));
    store.setData({ projectId: data.projectId, sessionId: data.sessionId,
      events: agent.events, thread: agent, cached: true });
  }
  function open(key, source) {
    if (!tree?.branches.has(key) || !matches()) return;
    if (!current) {
      beforeOpen?.();
      opener = source;
      origin = key;
      workspace.setAttribute("data-agent-thread", "");
      main.inert = true;
      pane.hidden = false;
      view = createView({ container: list, toBottom: bottom, welcome: element("div"), store, onAgent: open });
      timer = setInterval(() => refreshDurations(stats), 1000);
    }
    current = key;
    paint();
    back.focus({ preventScroll: true });
  }
  function up() {
    const parent = tree?.branches.get(current)?.parent;
    if (parent) open(parent); else close();
  }
  function escape(event) {
    if (!current || event.isComposing || event.defaultPrevented || event.key !== "Escape" ||
        document.querySelector("dialog[open], .jobs-panel:not([hidden]), [role=menu]:not([hidden])") ||
        event.target.closest?.("textarea, input, [contenteditable=true]")) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    up();
  }
  document.addEventListener("keydown", escape, true);
  back.addEventListener("click", up);
  peers.addEventListener("change", () => open(peers.value));
  older.addEventListener("click", () => void loadOlder());
  action.addEventListener("click", () => {
    const agent = tree?.branches.get(current);
    if (!agent || !matches()) return;
    if (agent.taskId) {
      const id = taskIdFor(current);
      if (id) onTask(id);
    } else if (agent.state === "running" && canStopRoot(agent)) stopRoot();
  });
  function reset() {
    close(false);
    tree = data = undefined;
    onJobs([]);
  }
  const off = navigation.subscribe(() => { if (data && !matches()) reset(); });
  let target;
  const offTarget = subscribeTarget?.(state => {
    const next = JSON.stringify([state.selected?.owner, state.selected?.id]);
    if (target !== next || state.runtimeChanged) reset();
    target = next;
    refreshAction();
  });
  return { open, close, up, refreshAction, isOpen: () => Boolean(current),
    update(next, snapshot) {
      if (current && (data?.projectId !== snapshot?.projectId || data?.sessionId !== snapshot?.sessionId ||
          data?.epoch !== snapshot?.epoch)) close(false);
      const old = tree?.branches.get(current);
      tree = next;
      data = snapshot;
      onJobs(matches() ? [...tree.branches.values()] : []);
      if (!current) return;
      if (!tree.branches.has(current) && old?.partial) {
        const first = old.events[0].event_id;
        const found = [...tree.branches.values()].find(a => a.events.some(e => e.event_id === first));
        if (found) current = found.key;
      }
      paint();
    },
    destroy() {
      reset();
      off(); offTarget?.();
      document.removeEventListener("keydown", escape, true);
      pane.remove();
    },
  };
}

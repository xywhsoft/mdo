import { api, resourceId } from "../../api/client.js";
import { createRequestRecovery } from "../../api/request-recovery.js";
import { setUiText, subscribeLocale, t } from "../../i18n.js";
import { errorMessage } from "../../utils/dom.js";
import { modelWaitKey } from "./model-retry.js";

const activityKeys = {
  waiting_turn: "goal.state.waiting_turn", waiting_queue: "goal.state.waiting_queue",
  waiting_recovery: "goal.state.waiting", waiting_disk_full: "recovery.waiting.diskFull",
  starting: "submission.preparing", stopping: "task.stopping", finishing: "task.finishing",
  running: "goal.state.running",
};

export function goalStateKey(goal) {
  if (goal.status !== "active") return `goal.state.${goal.status}`;
  const state = goal.execution_state;
  if (Object.hasOwn(activityKeys, state)) return activityKeys[state];
  return modelWaitKey(state) || (goal.running ? "goal.state.running" :
    goal.resume_pending ? "recovery.continuing" : "goal.state.active");
}

export function createGoals({ ensureSession, canWrite, onChanged, onStateChange, onFeedback = () => {} }) {
  const find = id => document.getElementById(id);
  const bar = find("goal-bar"), dialog = find("goal-dialog"), form = find("goal-form");
  const summary = find("goal-summary"), status = find("goal-status"), toggle = find("goal-toggle");
  const details = find("goal-details"), evidence = find("goal-evidence"), next = find("goal-next");
  const clear = find("goal-clear"), save = find("goal-save"), feedback = find("goal-error");
  let path = "", target = "", reader = null, snapshot = null, version = 0, saving = false;
  let editSnapshot = null;

  function stateText(goal) {
    const label = t(goalStateKey(goal));
    if (goal.status !== "active" || !goal.idle_rounds) return label;
    return label + " · " + t("goal.idle", { count: goal.idle_rounds });
  }

  function detail(node, text) {
    node.hidden = !text;
    setUiText(node, text);
  }

  function render() {
    const goal = snapshot?.data;
    const exists = goal && goal.status !== "none";
    bar.hidden = !exists;
    if (exists) {
      setUiText(summary, goal.objective);
      setUiText(status, stateText(goal));
      status.title = stateText(goal);
      toggle.hidden = goal.status === "complete";
      toggle.disabled = saving || !canWrite();
      setUiText(toggle, t(goal.status === "active" ? "goal.pause" : "goal.resume"));
    }
    setUiText(save, t(!exists || goal.status === "complete" ? "goal.start" : "goal.save"));
    clear.hidden = !exists;
    clear.disabled = save.disabled = saving || !canWrite();
    if (dialog.open && goal && exists) {
      const reason = goal.reason ? t(`goal.reason.${goal.reason}`) : "";
      const usage = t("goal.usage", { rounds: goal.rounds, tokens: goal.tokens });
      detail(details, [stateText(goal), usage, reason].filter(Boolean).join(" · "));
      detail(evidence, goal.evidence && t("goal.evidence", { text: goal.evidence }));
      detail(next, goal.next_step && t("goal.next", { text: goal.next_step }));
    } else {
      detail(details, "");
      detail(evidence, "");
      detail(next, "");
    }
    onStateChange?.();
  }

  function load() {
    if (!path || saving) return Promise.resolve(snapshot);
    if (reader) return reader.promise;
    const recovery = createRequestRecovery();
    const owner = { recovery, promise: null, refresh: null };
    const current = version;
    const selected = path;
    owner.promise = recovery.request(signal => api.get(selected, { signal })).then(result => {
      if (version !== current || reader !== owner) return null;
      snapshot = result;
      render();
      return snapshot;
    }).finally(() => {
      recovery.dispose();
      if (reader === owner) {
        reader = null;
        owner.refresh?.();
      }
    });
    reader = owner;
    return owner.promise;
  }

  const goalPath = (project, session) => session ?
    `/projects/${resourceId(project, "project")}/sessions/${resourceId(session, "session")}/goal` : "";
  function select(project, session, device = target) {
    const selected = goalPath(project, session);
    if (path === selected && target === device) { render(); return; }
    ++version;
    path = selected;
    target = device;
    reader?.recovery.dispose();
    reader = snapshot = editSnapshot = null;
    saving = false;
    if (dialog.open) dialog.close();
    render();
    void load().catch(() => {});
  }

  async function apply(body, baseline) {
    if (saving || !path || !canWrite()) throw new Error(t("goal.unavailable"));
    const current = version;
    const latest = snapshot ?? await load();
    if (current !== version || !latest || saving || !canWrite()) throw new Error(t("goal.unavailable"));
    if (baseline && baseline.data.generation !== latest.data.generation)
      throw new Error(t("goal.changed"));
    const selected = path;
    reader?.recovery.dispose();
    reader = null;
    saving = true;
    render();
    try {
      let result;
      try { result = await api.put(selected, body, { ifMatch: latest.etag }); }
      catch (error) {
        if (error.status !== 412 || version !== current || !canWrite()) throw error;
        const updated = await api.get(selected);
        if (version !== current || !canWrite() || updated.data.generation !== latest.data.generation)
          throw new Error(t("goal.changed"));
        result = await api.put(selected, body, { ifMatch: updated.etag });
      }
      if (version === current) snapshot = result;
      onChanged?.();
    } finally {
      if (version === current) {
        saving = false;
        render();
      }
    }
  }

  async function open() {
    const current = version;
    const latest = await load();
    if (!latest || version !== current) throw new Error(t("goal.selectSession"));
    editSnapshot = latest;
    const goal = latest.data;
    form.elements.objective.value = goal.status === "complete" ? "" : goal.objective;
    form.elements.criteria.value = goal.status === "complete" ? "" : goal.criteria;
    form.elements.token_budget.value = goal.status === "complete" ? "" : goal.token_budget || "";
    detail(feedback, "");
    if (!dialog.open) dialog.showModal();
    render();
  }

  async function runAction(action) {
    const current = version;
    onFeedback(null);
    try { await action(); }
    catch (error) {
      if (version === current && error.name !== "AbortError") onFeedback(error);
    }
  }
  find("goal-open").addEventListener("click", () => void runAction(open));
  find("goal-close").addEventListener("click", () => dialog.close());
  dialog.addEventListener("close", () => { editSnapshot = null; });
  toggle.addEventListener("click", () => {
    const baseline = snapshot;
    void runAction(() => apply({ action: baseline.data.status === "active" ? "pause" : "resume" }, baseline));
  });
  clear.addEventListener("click", async () => {
    try { await apply({ action: "clear" }, editSnapshot); dialog.close(); }
    catch (error) { detail(feedback, errorMessage(error)); }
  });
  form.addEventListener("submit", async event => {
    event.preventDefault();
    const objective = form.elements.objective.value.trim();
    if (!objective) { form.elements.objective.focus(); return; }
    const action = ["none", "complete"].includes(editSnapshot?.data.status) ? "create" : "edit";
    try {
      await apply({ action, objective, criteria: form.elements.criteria.value.trim(),
        token_budget: Number(form.elements.token_budget.value) }, editSnapshot);
      dialog.close();
    } catch (error) { detail(feedback, errorMessage(error)); }
  });
  subscribeLocale(render);

  return {
    select,
    current: (project, session) => path && path === goalPath(project, session) ?
      { ...snapshot?.data, saving } : null,
    async resume(project, session) {
      if (!path || path !== goalPath(project, session)) throw new Error(t("goal.changed"));
      const owner = version;
      const baseline = snapshot;
      // Stop can commit while an earlier read still reports an active goal.
      reader?.recovery.dispose();
      reader = null;
      const latest = await load();
      if (owner !== version || !latest) throw new Error(t("goal.changed"));
      if (latest.data.status === "active") return;
      if (["none", "complete"].includes(latest.data.status)) throw new Error(t("goal.changed"));
      if (baseline && baseline.data.status !== "active" &&
          baseline.data.generation !== latest.data.generation) throw new Error(t("goal.changed"));
      try { await apply({ action: "resume" }, latest); }
      catch (error) {
        if (error.code !== "goal_state_conflict") throw error;
        const goal = latest.data;
        if (goal.token_budget && goal.tokens >= goal.token_budget) throw new Error(t("goal.reason.budget"));
        if (goal.reason === "account_changed") throw new Error(t("goal.reason.account_changed"));
        throw error;
      }
    },
    active: () => snapshot?.data.status === "active" || Boolean(snapshot?.data.resume_pending),
    deferRefresh(refresh) {
      if (!reader) return false;
      reader.refresh = refresh;
      return true;
    },
    refresh: () => load().catch(() => {}),
    async command(raw, scope) {
      const text = raw.trim();
      if (!text || text === "edit") return open();
      const action = ["pause", "resume", "clear"].includes(text) ? text : "create";
      if (action === "create" && !scope.sessionId) {
        const owner = await ensureSession(text);
        select(owner.projectId, owner.sessionId);
      }
      if (!path) throw new Error(t("goal.selectSession"));
      await apply(action === "create" ? { action, objective: text } : { action }, snapshot);
    },
  };
}

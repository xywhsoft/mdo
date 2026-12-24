import { t } from "../../i18n.js";
import { modelWaitKey } from "../chat/model-retry.js";

// Lifecycle owns admission. Activity describes what is actually happening
// while the same run still occupies the session.
export function runActivity(run) {
  if (!run || run.terminal !== false) return "";
  if (run.cancel_requested || run.execution_state === "stopping") return "stopping";
  if (run.finishing || run.execution_state === "finishing") return "finishing";
  if (run.attention === "approval" || run.attention === "question") return run.attention;
  const state = run.execution_state;
  if (state === "waiting_disk_full" || modelWaitKey(state)) return state;
  return state === "starting" ? "created" : run.state;
}

export function activityKind(activity) {
  if (activity === "approval" || activity === "question") return "attention";
  return activity === "waiting_disk_full" || modelWaitKey(activity) ? "waiting" : activity;
}

export function sessionRunActivities(runs = []) {
  const activities = new Map();
  const rank = state => state === "running" ? 4 : state === "created" ? 1 : state === "stopping" ? 2 : state ? 3 : 0;
  for (const run of runs) {
    if (run?.terminal !== false || !["created", "running"].includes(run.state) ||
        typeof run.project_id !== "string" || !run.project_id ||
        typeof run.session_id !== "string" || !run.session_id) continue;
    const key = `${run.project_id}/${run.session_id}`;
    const activity = runActivity(run);
    // A finished older run must not hide a new one. If a snapshot contains
    // several active runs, show ongoing work before a stopping/preparing run.
    if (rank(activity) > rank(activities.get(key))) activities.set(key, activity);
  }
  return activities;
}

export function activityText(activity) {
  if (activity === "approval") return t("side.approval");
  if (activity === "question") return t("side.question");
  const wait = modelWaitKey(activity);
  if (wait) return t(wait);
  if (activity === "waiting_disk_full") return t("recovery.waiting.diskFull");
  if (activity === "finishing") return t("task.finishing");
  if (activity === "created") return t("run.created", {}, "准备中");
  if (activity === "running") return t("run.running", {}, "运行中");
  if (activity === "stopping") return t("task.stopping", {}, "正在停止…");
  if (activity === "succeeded") return t("run.succeeded", {}, "已完成");
  if (activity === "failed") return t("run.failed", {}, "运行失败");
  if (activity === "cancelled") return t("run.cancelled", {}, "已停止");
  return "";
}

export function sessionRunOutcomes(runs = [], sessions = []) {
  const outcomes = new Map(), times = new Map();
  for (const session of sessions) {
    const key = `${session.project_id}/${session.id}`;
    times.set(key, Number(session.last_run_at) || 0);
    if (["succeeded", "failed", "cancelled"].includes(session.last_run_outcome))
      outcomes.set(key, session.last_run_outcome);
  }
  for (const run of runs) {
    if (run?.terminal !== true || typeof run.project_id !== "string" || !run.project_id ||
        typeof run.session_id !== "string" || !run.session_id ||
        !["succeeded", "failed", "timed_out", "cancelled"].includes(run.state)) continue;
    const key = `${run.project_id}/${run.session_id}`, ended = Number(run.ended_at);
    // Persisted completion, queue blockage or a new start wins over older runs.
    if (!Number.isFinite(ended) || ended <= (times.get(key) ?? 0)) continue;
    times.set(key, ended);
    outcomes.set(key, run.state === "timed_out" ? "failed" : run.state);
  }
  return outcomes;
}

export function activityFilters(sessions, activities, unread) {
  const buckets = { running: [], waiting: [], unread: [] };
  for (const session of sessions) {
    if (session.status !== "active") continue;
    const key = `${session.project_id}/${session.id}`;
    const activity = activities.get(key);
    if (activity) {
      buckets.running.push(session);
      if (activityKind(activity) === "attention") buckets.waiting.push(session);
    }
    if (unread.has(key)) buckets.unread.push(session);
  }
  return buckets;
}

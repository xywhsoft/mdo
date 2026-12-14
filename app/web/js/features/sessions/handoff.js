import { t } from "../../i18n.js";
import { resourceId } from "../../api/client.js";

function clip(value, limit) {
  const text = String(value || "").trim();
  if (text.length <= limit) return text;
  const end = /[\uD800-\uDBFF]/.test(text[limit - 1]) ? limit - 1 : limit;
  return text.slice(0, end) + "…";
}

// Explicit notes only. No private reasoning, tool payloads, raw attachments,
// pending prompts or automatic writes. The editor always starts unsaved.
export function handoffText({ session, goal, todo, page, partial }) {
  const lines = ["# " + clip(session.title || t("nav.untitled"), 240),
    t("handoff.source") + " · " + session.project_id + "/" + session.id];
  if (partial) lines.push("", t("handoff.partial"));
  function section(label, value, max) {
    const text = clip(value, max);
    if (text) lines.push("", "## " + t(label), text);
  }
  if (goal && goal.status !== "none") {
    section("goal.objective", goal.objective, 2400);
    section("goal.criteria", goal.criteria, 1500);
    section("handoff.evidence", goal.evidence, 2400);
    section("handoff.next", goal.next_step, 1300);
    if (goal.reason && ["waiting","blocked","paused","budget_limited"].includes(goal.status))
      section("handoff.blocker", t(`goal.reason.${goal.reason}`, {}, goal.reason), 250);
  }
  if (todo?.items?.length) {
    const tasks = todo.items.filter(row => typeof row.text === "string");
    const pending = tasks.filter(row => !row.done), done = tasks.filter(row => row.done);
    section("handoff.plan", [...pending, ...done].slice(0, 24)
      .map(row => (row.done ? "- [x] " : "- [ ] ") + clip(row.text, 180)).join("\n") +
      (tasks.length > 24 ? "\n…" : ""), 3600);
  }
  const last = page?.items.findLast(row => row.kind === "model_text_delta" &&
    !row.agent_depth && row.text?.trim());
  section("handoff.last", last?.text, 2400);
  return lines.join("\n");
}

export async function prepareHandoff(session, { read, api, signal }) {
  const owner = { projectId: resourceId(session.project_id), sessionId: resourceId(session.id) };
  const path = "/projects/" + owner.projectId + "/sessions/" + owner.sessionId;
  const [goal, todo, page] = await Promise.allSettled([
    api.get(path + "/goal", { signal }), api.get(path + "/todo", { signal }),
    read(owner, "limit=1", signal),
  ]);
  if (signal.aborted) return null;
  if ([goal, todo, page].every(item => item.status === "rejected")) throw page.reason;
  return handoffText({ session, goal: goal.value?.data, todo: todo.value?.data, page: page.value,
    partial: [goal, todo, page].some(item => item.status === "rejected") || page.value?.notices?.length });
}

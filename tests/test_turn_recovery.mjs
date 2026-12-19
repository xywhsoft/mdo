import test from "node:test";
import assert from "node:assert/strict";
import { needsRecoveryCard } from "../app/web/js/api/read-recovery.js";
import { turnRecoveryDetails } from "../app/web/js/features/chat/recovery-dock.js";
import { createRecoveryDecisions } from "../app/web/js/features/approvals/recovery-decisions.js";

const turn = { project_id: "p", session_id: "s", turn_run_id: "run-one", resume_required: true,
  recovery_action: "retry_model", automatic_resume: true, turn_retry_at: 1800000000000000, items: [] };

test("show the retained turn only in its own idle conversation", () => {
  const state = { status: "ready", data: turn };
  assert.equal(needsRecoveryCard(state, "p", "s"), true);
  assert.equal(needsRecoveryCard(state, "p", "s", true), false);
  assert.equal(needsRecoveryCard(state, "p", "other"), false);
  assert.equal(needsRecoveryCard({ ...state, data: { ...turn, user_stopped: true } }, "p", "s"), false);
});

test("do not promise automatic execution of unconfirmed writes", () => {
  assert.equal(turnRecoveryDetails(turn).retry, true);
  const pending = { ...turn, items: [{tool:"write",tool_available:true,automatic_retry_safe:false}] };
  assert.deepEqual(turnRecoveryDetails(pending).unknown, ["write"]);
  assert.equal(turnRecoveryDetails(pending).retry, false);
  assert.equal(turnRecoveryDetails({ ...turn, recovery_action: "unknown_code" }).action, "reconcile");
});

test("an old action cannot submit a new attempt with unchanged history", () => {
  const model = createRecoveryDecisions();
  model.select(turn);
  model.select({ ...turn, turn_run_id: "run-two" });
  assert.equal(model.begin(turn), null);
});

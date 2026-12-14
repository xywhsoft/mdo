#ifndef MDO_SIDECAR_GOAL_H
#define MDO_SIDECAR_GOAL_H

#include "queue.h"
#include "../../../include/mdo/session_file_policy.h"

/* One decoder for live dispatch, portable capture, preview and restore. */
#define MDO_GOAL_TEXT 8192u
#define MDO_GOAL_NOTE 4096u

typedef enum MdoGoalStatus {
    MDO_GOAL_NONE, MDO_GOAL_ACTIVE, MDO_GOAL_PAUSED, MDO_GOAL_WAITING,
    MDO_GOAL_BLOCKED, MDO_GOAL_COMPLETE, MDO_GOAL_BUDGET
} MdoGoalStatus;

typedef struct MdoGoal {
    uint64 Revision, Generation, Rounds, Tokens, Budget, IdleRounds;
    uint64 EventAnchor, AgentRun, Member;
    MdoGoalStatus Status;
    bool NewEvidence, FinishRequested, BlockRequested, RecoveryChecked;
    char Run[MDO_RUN_ID_CAPACITY], InterruptedRun[MDO_RUN_ID_CAPACITY], Reason[48], Epoch[65];
    char Objective[MDO_GOAL_TEXT + 1u], Criteria[MDO_GOAL_NOTE + 1u];
    char Evidence[MDO_GOAL_NOTE + 1u], Next[MDO_GOAL_NOTE + 1u];
} MdoGoal;

static const char* const MdoGoalStatuses[] = {
    "none", "active", "paused", "waiting", "blocked", "complete", "budget_limited"
};

static bool MdoGoalText(const xvalue* Object, const char* Key,
    char* Out, size_t Capacity, bool Required)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Key));
    if (!Value && !Required) { Out[0] = 0; return true; }
    xstrview Text;
    if (!xrtValueGetString(Value, &Text) || Text.Size >= Capacity ||
        (Required && !Text.Size) || memchr(Text.Data, 0, Text.Size) ||
        !xrtUtf8Valid(Text, NULL)) return false;
    memcpy(Out, Text.Data, Text.Size);
    Out[Text.Size] = 0;
    return true;
}

static bool MdoGoalNonblank(const char* Text)
{
    return Text[strspn(Text, " \t\r\n")] != 0;
}

static bool MdoGoalDecode(const xvalue* Value, MdoGoal* Goal)
{
    char Status[24];
    memset(Goal, 0, sizeof(*Goal));
    uint64 Schema;
    bool Ok = MdoQueueUInt(Value, "schema_version", &Schema) && Schema == 1u &&
        MdoGoalText(Value, "status", Status, sizeof(Status), true) &&
        MdoGoalText(Value, "objective", Goal->Objective, sizeof(Goal->Objective), false) &&
        MdoGoalText(Value, "criteria", Goal->Criteria, sizeof(Goal->Criteria), false) &&
        MdoGoalText(Value, "evidence", Goal->Evidence, sizeof(Goal->Evidence), false) &&
        MdoGoalText(Value, "next_step", Goal->Next, sizeof(Goal->Next), false) &&
        MdoGoalText(Value, "reason", Goal->Reason, sizeof(Goal->Reason), false) &&
        MdoGoalText(Value, "run", Goal->Run, sizeof(Goal->Run), false) &&
        MdoGoalText(Value, "interrupted_run", Goal->InterruptedRun, sizeof(Goal->InterruptedRun), false) &&
        MdoGoalText(Value, "epoch", Goal->Epoch, sizeof(Goal->Epoch), false) &&
        MdoQueueUInt(Value, "revision", &Goal->Revision) &&
        MdoQueueUInt(Value, "generation", &Goal->Generation) &&
        MdoQueueUInt(Value, "rounds", &Goal->Rounds) &&
        MdoQueueUInt(Value, "tokens", &Goal->Tokens) &&
        MdoQueueUInt(Value, "token_budget", &Goal->Budget) &&
        MdoQueueUInt(Value, "anchor", &Goal->EventAnchor) &&
        MdoQueueUInt(Value, "agent_run", &Goal->AgentRun) &&
        MdoQueueUInt(Value, "member", &Goal->Member) &&
        MdoQueueUInt(Value, "idle_rounds", &Goal->IdleRounds) &&
        MdoQueueBool(Value, "new_evidence", &Goal->NewEvidence) &&
        MdoQueueBool(Value, "finish_requested", &Goal->FinishRequested) &&
        MdoQueueBool(Value, "block_requested", &Goal->BlockRequested) &&
        MdoQueueBool(Value, "recovery_checked", &Goal->RecoveryChecked);
    if (!Ok) return false;
    for (size_t i = 0u; i < sizeof(MdoGoalStatuses) / sizeof(MdoGoalStatuses[0]); ++i) {
        if (!strcmp(Status, MdoGoalStatuses[i])) {
            Goal->Status = (MdoGoalStatus)i;
            return i == MDO_GOAL_NONE || MdoGoalNonblank(Goal->Objective);
        }
    }
    return false;
}

#endif

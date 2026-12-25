#ifndef MDO_APPLICATION_RECOVERY_H
#define MDO_APPLICATION_RECOVERY_H

#include "../../include/mdo/runs.h"
#include "../../include/mdo/agents.h"

typedef struct MdoRecoveryView {
    MdoSessionInfo Info;
    xwork_recovery_snapshot* Snapshot;
    MdoTurnRecovery Turn;
    uint64 LastSequence;
    bool CheckpointUnavailable;
    bool Required;
    bool Interrupted;
    bool UserStopped;
    bool GoalContinuation;
    bool StableHistory;
    char Epoch[65];
    char Token[MDO_AGENT_RECOVERY_TOKEN_CAPACITY];
    char GoalRun[MDO_RUN_ID_CAPACITY];
} MdoRecoveryView;
bool MdoRecoveryInspect(cstr Project, cstr Session, MdoRecoveryView* View, xwork_error* Error);
bool MdoRecoveryRetryable(const xwork_error* Error);
void MdoRecoveryUnit(MdoRecoveryView* View);
bool MdoRecoveryPlan(const MdoRecoveryView* View, xwork_recovery_decision* Decisions,
    size_t Capacity, xwork_resume_options* Resume);
/* sToolCallId borrows from Value until xwork clones the resume options. */
bool MdoRecoveryReadDecision(const xvalue* Value, xwork_recovery_decision* Decision);
bool MdoRecoveryCall(const MdoRecoveryView* View, size_t Index, xwork_recovery_call_info* Info);

/* Keep explicit, scheduled and instance recoveries distinct from new input.
 * Owner callbacks remain synchronous. Never retry an ambiguous outcome. */
typedef enum MdoContinuationKind {
    MDO_CONTINUE_EXPLICIT,
    MDO_CONTINUE_QUEUE,
    MDO_CONTINUE_GOAL,
    MDO_CONTINUE_MEMBER
} MdoContinuationKind;
bool MdoStartContinuation(const MdoRunStartOptions* Options, MdoContinuationKind Kind,
    cstr Previous, MdoRunInfo* Info, xwork_error* Error, bool* MayHaveExecuted);

#endif

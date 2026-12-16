#ifndef MDO_GOALS_H
#define MDO_GOALS_H

#include "agents.h"
#include "runs.h"

typedef struct MdoGoalRecovery {
    char Previous[MDO_RUN_ID_CAPACITY];
    bool Required, Automatic, Bind;
    uint64 Revision;
} MdoGoalRecovery;

bool MdoGoalPrepareRecovery(const MdoGoalRecovery* Recovery, const char* Project,
    const char* Session, const char* Run, uint64 AgentRun);

/* The tool is installed only on an admitted, top-level interactive run. */
bool MdoGoalInstallTool(MdoAgentSession* Agent, const char* Project,
    const char* Session, const char* Run, const char* UserPrompt,
    bool UserOrigin, bool Continuation, MdoGoalRecovery* Recovery, bool* MarkRound, xwork_error* Error);
bool MdoGoalOwnsTurn(const char* Project, const char* Session, const char* RunId);
bool MdoGoalPauseForStop(const char* Project, const char* Session, const char* RunId);
void MdoSessionGoalMark(MdoSession* Session, uint64 AgentRunId,
    const char* ManagedRunId, bool Continuation);

#endif

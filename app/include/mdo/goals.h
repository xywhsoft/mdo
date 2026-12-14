#ifndef MDO_GOALS_H
#define MDO_GOALS_H

#include "agents.h"
#include "sessions.h"

/* The tool is installed only on an admitted, top-level interactive run. */
bool MdoGoalInstallTool(MdoAgentSession* Agent, const char* Project,
    const char* Session, const char* Run, const char* UserPrompt,
    bool UserOrigin, bool Continuation, bool* Installed, xwork_error* Error);
bool MdoGoalOwnsTurn(const char* Project, const char* Session, const char* RunId);
bool MdoGoalPauseForStop(const char* Project, const char* Session, const char* RunId);
void MdoSessionGoalMark(MdoSession* Session, uint64 AgentRunId,
    const char* ManagedRunId, bool Continuation);

#endif

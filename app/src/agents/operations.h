#ifndef MDO_AGENT_OPERATIONS_H
#define MDO_AGENT_OPERATIONS_H
#include "../../include/mdo/agents.h"

/* Internal product operations. Never hand a managed ledger or executor to a
 * caller. Inspect the borrowed result synchronously before executor teardown. */
typedef bool (*MdoAgentToolResultFn)(void*, const xwork_executor_result*);
bool MdoAgentSessionExecuteTool(MdoAgentSession*, const xllm_tool_call*,
    const xwork_executor_ctx*, MdoAgentToolResultFn, void*, xwork_error*);
/* Caller owns *Text (xrtFree). NULL denotes a tail without an assistant. */
bool MdoAgentSessionCopyFinalText(MdoAgentSession*, char** Text, xwork_error*);
cstr MdoAgentRunSummaryReason(const MdoAgentRun*, const xwork_error*);
/* Bind timer admission to the session's catalog as well as the live route.
 * A transfer also requires a still pending explicit user selection. */
bool MdoAgentSessionRecoveryRoute(MdoAgentSession*, cstr Model, MdoModelProtocol,
    cstr Reasoning, bool Transfer, uint8 Stamp[XRT_SHA256_SIZE]);
#endif

#include <stdio.h>
#include <string.h>

#include "operation.h"
#include "../../include/mdo/agents.h"

bool MdoOperationFail(MdoOperationFailure* Failure, uint16 Status, cstr Code, cstr Message)
{
    Failure->Status = Status;
    snprintf(Failure->Code, sizeof(Failure->Code), "%s", Code);
    snprintf(Failure->Message, sizeof(Failure->Message), "%s", Message);
    return false;
}

bool MdoOperationAgentError(const xwork_error* Error, MdoOperationFailure* Failure)
{
    if (!Error || Error->eCode != XWORK_ERROR_CONTEXT ||
        strncmp(Error->sMessage, MDO_AGENT_UNAVAILABLE_PREFIX,
            sizeof(MDO_AGENT_UNAVAILABLE_PREFIX) - 1u)) return false;
    MdoOperationFail(Failure, 422u, "agent_unavailable", Error->sMessage);
    return true;
}

/* A pending login can recover. An invalid local selection needs user action. */
bool MdoOperationProfileError(const xllm_error* Error, cstr UnavailableCode,
    MdoOperationFailure* Failure)
{
    cstr Kind = MdoModelErrorKind(Error);
    if (!strncmp(Kind, "profile_", 8u)) {
        char Code[64];
        snprintf(Code, sizeof(Code), "model_%s", Kind);
        bool LoginPending = !strcmp(Kind, "profile_login_pending") ||
            !strcmp(Kind, "profile_login_unavailable");
        return MdoOperationFail(Failure, LoginPending ? 503u : 422u, Code,
            MdoModelErrorMessage(Error));
    }
    if (Error && (Error->eCode == XLLM_ERROR_AUTH || Error->eCode == XLLM_ERROR_OUT_OF_MEMORY))
        return MdoOperationFail(Failure, 503u, UnavailableCode,
            "The session model service is temporarily unavailable");
    return MdoOperationFail(Failure, 422u, "session_profile_invalid",
        "The session model profile is invalid");
}

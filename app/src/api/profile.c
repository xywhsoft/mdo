#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "profile.h"
#include "../application/operation.h"

bool MdoApiReplyAgentFailure(MdoApiContext* Context,
    const xwork_error* Error, bool* Reply)
{
    MdoOperationFailure Failure = {0};
    if (!MdoOperationAgentError(Error, &Failure)) return false;
    *Reply = MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    return true;
}

bool MdoApiReplyModelProfileFailure(MdoApiContext* Context,
    const xllm_error* Error, cstr UnavailableCode)
{
    MdoOperationFailure Failure = {0};
    MdoOperationProfileError(Error, UnavailableCode, &Failure);
    return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
}

bool MdoApiProfileRead(const xvalue* Value, MdoApiProfile* Profile)
{
    return MdoComposerProfileParse(Value, false, Profile);
}

bool MdoApiProfileSet(xvalue* Object, cstr Name,
    const MdoApiProfile* Profile)
{
    xvalue* Value;
    if ( Profile == NULL ) return false;
    if ( !Profile->Present ) return true;
    Value = xrtValueObject();
    if ( Value != NULL &&
         MdoApiValueSetString(Value, "model_id", Profile->ModelId) &&
         MdoApiValueSetString(Value, "reasoning_effort",
            Profile->ReasoningEffort) &&
         MdoApiValueSetString(Value, "permission_profile",
            Profile->PermissionProfile) &&
         MdoApiValueSetTake(Object, Name, &Value) ) return true;
    xrtValueRelease(Value);
    return false;
}

bool MdoApiProfileEqual(const MdoApiProfile* A, const MdoApiProfile* B)
{
    return MdoComposerProfileEqual(A, B);
}

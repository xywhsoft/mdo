#ifndef MDO_APPLICATION_OPERATION_H
#define MDO_APPLICATION_OPERATION_H

#include "../../include/mdo/runs.h"

/* Owned failure data survives release of model snapshots, SDK arguments and
 * thread-local xrt errors. Keep completion separate from transport status. */
typedef struct MdoOperationFailure {
    uint16 Status;
    char Code[80];
    char Message[512];
    bool MayHaveExecuted;
} MdoOperationFailure;

bool MdoOperationFail(MdoOperationFailure* Failure, uint16 Status, cstr Code, cstr Message);
bool MdoOperationAgentError(const xwork_error* Error, MdoOperationFailure* Failure);
bool MdoOperationProfileError(const xllm_error* Error, cstr UnavailableCode, MdoOperationFailure* Failure);

#endif

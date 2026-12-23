#ifndef MDO_APPLICATION_SESSION_CREATE_H
#define MDO_APPLICATION_SESSION_CREATE_H

#include "operation.h"

/* Resolves the effective workspace/model and returns reloaded, durable
 * metadata. Requested IDs use the same lock as forks and history edits. */
bool MdoResolveSession(const MdoSessionCreateOptions* Requested, MdoSessionInfo* Info,
    bool* Replayed, MdoOperationFailure* Failure);

#endif

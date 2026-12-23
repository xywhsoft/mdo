#ifndef MDO_SERVICE_SESSIONS_H
#define MDO_SERVICE_SESSIONS_H

#include "ledger.h"
#include "../../include/mdo/service_identity.h"

bool MdoServiceHistoryCheck(const MdoSessionInfo* Info, cstr Expected, xvalue* View, MdoOperationFailure* F);
bool MdoServiceSessionResource(MdoServiceRequest* R, cstr Id, uint16* Status,
    xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceSelectSession(MdoServiceTransaction* T, const xvalue* Input,
    MdoSessionInfo* Info, bool* Created, MdoOperationFailure* Failure);
bool MdoServiceFindSession(MdoServiceTransaction* T, cstr Id,
    MdoSessionInfo* Info, MdoOperationFailure* Failure);
bool MdoServiceSharedInput(MdoServiceTransaction* T, cstr Session, cstr Run,
    cstr* Prompt, MdoOperationFailure* F);
bool MdoServiceRouteId(xstrview Path, cstr Prefix, char Id[33], xstrview* Rest);
#endif

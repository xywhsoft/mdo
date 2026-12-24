#ifndef MDO_SERVICE_RUNS_H
#define MDO_SERVICE_RUNS_H

#include "sessions.h"

bool MdoServiceImages(const MdoServicePrincipal* P, cstr Session, const char Ids[4][33],
    size_t Count, bool VerifyBytes);
bool MdoServiceUpload(MdoServiceRequest* R, uint16* Status, xvalue** Result, MdoOperationFailure* F);
bool MdoServiceArtifact(MdoServiceRequest* R, cstr Id, xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceListRuns(MdoServiceRequest* R, xvalue** Result, MdoOperationFailure* Failure);
bool MdoServicePreparePending(MdoServiceTransaction* T, cstr Id, MdoOperationFailure* Failure);
bool MdoServiceSubmit(MdoServiceRequest* R, uint16* Status, xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceRunResource(MdoServiceRequest* R, cstr Id, xstrview Tail, uint16* Status,
    xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceRunRead(MdoServiceTransaction* T, cstr Id, xvalue** Result,
    uint64* NativeId, MdoOperationFailure* Failure);
#endif

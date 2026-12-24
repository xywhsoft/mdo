#ifndef MDO_SERVICE_LEDGER_H
#define MDO_SERVICE_LEDGER_H

#include "server.h"
#include "../application/admission.h"

/* No authorization or mutex is held between calls. The guard spans only
 * local selection and publication, never a model call or a client wait. */
typedef struct MdoServiceTransaction {
    MdoMutationGuard Guard;
    xmutex* Stripe;
    uint32 Required;
    const MdoServicePrincipal* Principal;
    MdoBindingCache* ReadCache;
    xvalue* Sessions;
    size_t SessionsBytes;
    xvalue* Intent;
    xvalue* Pending;
    uint64 PendingTotal;
    bool PendingIndexed;
    char* Combined;
    bool Repeated, Execute;
    char SessionsPath[144];
    char IntentPath[192];
} MdoServiceTransaction;

bool MdoServiceLedgerInit(void);
void MdoServiceLedgerUnit(void);
bool MdoServiceBegin(MdoServiceTransaction* T, const MdoServicePrincipal* P,
    uint32 Required, bool Write, bool Stop, MdoOperationFailure* Failure);
bool MdoServiceBeginEx(bool Try, MdoServiceTransaction* T, const MdoServicePrincipal* P,
    uint32 Required, bool Write, bool Stop, MdoOperationFailure* Failure);
void MdoServiceEnd(MdoServiceTransaction* T);
bool MdoServiceIntent(MdoServiceTransaction* T, MdoServiceRequest* R,
    cstr Operation, MdoOperationFailure* Failure);
bool MdoServiceSaveIntent(MdoServiceTransaction* T, MdoOperationFailure* Failure);
bool MdoServiceMissing(MdoOperationFailure* Failure);
xvalue* MdoServiceQuery(xstrview Query, cstr Allowed, MdoOperationFailure* Failure);
bool MdoServicePageLimit(const xvalue* Query, size_t* Limit, MdoOperationFailure* Failure);

#endif

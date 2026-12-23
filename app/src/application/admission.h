#ifndef MDO_APPLICATION_ADMISSION_H
#define MDO_APPLICATION_ADMISSION_H

#include <xsbase.h>
#include "operation.h"
#include "../../include/mdo/project_lifecycle.h"

#define MDO_WRITE_TOKEN_CAPACITY 64u

typedef enum MdoWriteStatus {
    MDO_WRITE_OK,
    MDO_WRITE_REQUIRED,
    MDO_WRITE_INVALID,
    MDO_WRITE_STALE,
    MDO_WRITE_BUSY,
    MDO_WRITE_UNAVAILABLE
} MdoWriteStatus;

typedef struct MdoWriteProof {
    MdoWriteStatus Status;
    xstrview Token;
} MdoWriteProof;

bool MdoApiWriteInit(void);
void MdoApiWriteUnit(void);
bool MdoApiWriteToken(char Token[MDO_WRITE_TOKEN_CAPACITY]);

/* NULL proof is for trusted host work and the stop channel only. A user
 * write must carry a proof even when the original field was absent. Purge
 * checks and advances its proof separately, only on fresh removal. */
MdoWriteStatus MdoWriteAcquire(bool Exclusive, const MdoWriteProof* Proof);
void MdoWriteRelease(bool Exclusive);
MdoWriteStatus MdoWriteAdvance(const MdoWriteProof* Proof);
bool MdoWriteFailure(MdoWriteStatus Result, MdoOperationFailure* Failure);
bool MdoWriteCheckUpdate(bool AllowRequired, MdoOperationFailure* Failure);
bool MdoWriteCheckHome(MdoOperationFailure* Failure);
MdoProjectLease* MdoOperationProjectLease(cstr Project, MdoOperationFailure* Failure);

typedef struct MdoMutationGuard {
    MdoProjectLease* Project;
    bool Admitted;
} MdoMutationGuard;

/* For ordinary in-process operations. The transport authorizes the caller
 * first. Stop skips page freshness and the mandatory upgrade prompt only. */
bool MdoMutationEnter(MdoMutationGuard* Guard, const MdoWriteProof* Proof,
    cstr Project, bool Stop, MdoOperationFailure* Failure);
void MdoMutationLeave(MdoMutationGuard* Guard);

#endif

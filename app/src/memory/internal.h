#ifndef MDO_MEMORY_INTERNAL_H
#define MDO_MEMORY_INTERNAL_H

#include "../../include/mdo/memory.h"
#include "../../include/mdo/project_lifecycle.h"

typedef struct MdoMemoryImportCandidate {
    MdoMemoryScope Scope;
    const char* ProjectId;
    const char* Path;
    const MdoMemorySnapshot* Snapshot;
} MdoMemoryImportCandidate;

/* Stores are read from Home, not a mutable content cache. Notify generation
 * observers after committed removal while exclusion still protects tools. */
bool MdoMemoryProjectPurged(const char* ProjectId, const MdoProjectLease* Owner);

/* Private bridge between the store and directory-transfer translation units. */
bool MdoMemoryInternalId(const char* Text, size_t Capacity);
bool MdoMemorySensitive(const char* Text);

/* Private to the local settings handler and root Agent. Never expose a
 * generic secret resolver through memory, the SDK or the transfer format. */
typedef enum MdoCredentialOp {
    MDO_CRED_LIST, MDO_CRED_ENABLE, MDO_CRED_DISABLE,
    MDO_CRED_ADD, MDO_CRED_REPLACE, MDO_CRED_DELETE, MDO_CRED_USE
} MdoCredentialOp;
typedef struct MdoCredentialView {
    bool Enabled;
    char Revision[33];
    char Names[64][65];
    size_t Count;
} MdoCredentialView;
/* NULL on success. A NULL revision only permits list, create-only and use.
 * Caller clears a successful use with MdoSecretRelease. */
cstr MdoMemoryCredentials(cstr Project, MdoCredentialOp Op, cstr Revision,
    cstr Name, cstr Value, MdoCredentialView* View, char** Secret);
MdoMemorySnapshot* MdoMemoryInternalParse(MdoMemoryScope Scope,
    const char* ProjectId, xstrview Json);
char* MdoMemoryInternalJson(const MdoMemorySnapshot* Snapshot, size_t* Size);

/* Export holds this lock only while taking owned snapshots of every store. */
bool MdoMemoryInternalTransferBegin(uint64* Generation, xwork_error* Error);
void MdoMemoryInternalTransferEnd(void);

/* Publishes a fully validated import. Existing live stores make it fail. */
bool MdoMemoryInternalImportEmpty(
    const MdoMemoryImportCandidate* Stores, size_t StoreCount,
    uint64 ExpectedGeneration, const char* Actor, const char* Reason,
    uint64* Generation, xwork_error* Error);

#endif

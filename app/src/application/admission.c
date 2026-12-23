#include <stdio.h>
#include <string.h>

#include "admission.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/update.h"

static xmutex* g_MdoWriteLock;
static char g_MdoWriteNonce[33];
static uint64 g_MdoWriteGeneration;
static size_t g_MdoWriteReaders;
static bool g_MdoWriteExclusive;

bool MdoApiWriteInit(void)
{
    static const char Hex[] = "0123456789abcdef";
    uint8 Bytes[16];
    size_t i;
    if ( g_MdoWriteLock != NULL ) return true;
    if ( !xrtSecureRandom(Bytes, sizeof(Bytes)) ) return false;
    g_MdoWriteLock = xrtMutexCreate();
    if ( g_MdoWriteLock == NULL ) return false;
    for ( i = 0u; i < sizeof(Bytes); ++i ) {
        g_MdoWriteNonce[2u * i] = Hex[Bytes[i] >> 4u];
        g_MdoWriteNonce[2u * i + 1u] = Hex[Bytes[i] & 15u];
    }
    g_MdoWriteNonce[32] = '\0';
    g_MdoWriteGeneration = 0u; g_MdoWriteReaders = 0u; g_MdoWriteExclusive = false;
    return true;
}

void MdoApiWriteUnit(void)
{
    /* The host drains requests before API teardown, as for its other locks. */
    if ( g_MdoWriteLock != NULL ) xrtMutexDestroy(g_MdoWriteLock);
    g_MdoWriteLock = NULL;
    memset(g_MdoWriteNonce, 0, sizeof(g_MdoWriteNonce));
}

static void MdoWriteTokenLocked(char Token[MDO_WRITE_TOKEN_CAPACITY])
{
    snprintf(Token, MDO_WRITE_TOKEN_CAPACITY, "%s-%llu", g_MdoWriteNonce,
        (unsigned long long)g_MdoWriteGeneration);
}

bool MdoApiWriteToken(char Token[MDO_WRITE_TOKEN_CAPACITY])
{
    if ( g_MdoWriteLock == NULL ) return false;
    xrtMutexLock(g_MdoWriteLock); MdoWriteTokenLocked(Token); xrtMutexUnlock(g_MdoWriteLock);
    return true;
}

static MdoWriteStatus MdoWriteVerifyLocked(const MdoWriteProof* Proof)
{
    char Current[MDO_WRITE_TOKEN_CAPACITY];
    if (Proof->Status != MDO_WRITE_OK) return Proof->Status;
    MdoWriteTokenLocked(Current);
    xstrview Expected = xrtStrTrim(Proof->Token);
    return xrtStrEqual(Expected, xrtStrView(Current)) ? MDO_WRITE_OK : MDO_WRITE_STALE;
}

MdoWriteStatus MdoWriteAcquire(bool Exclusive, const MdoWriteProof* Proof)
{
    if (!g_MdoWriteLock) return MDO_WRITE_UNAVAILABLE;
    MdoWriteStatus Status = MDO_WRITE_OK;
    xrtMutexLock(g_MdoWriteLock);
    if (g_MdoWriteExclusive || (Exclusive && g_MdoWriteReaders)) Status = MDO_WRITE_BUSY;
    else if (Proof) Status = MdoWriteVerifyLocked(Proof);
    if (Status == MDO_WRITE_OK) {
        if (Exclusive) g_MdoWriteExclusive = true;
        else if (g_MdoWriteReaders == SIZE_MAX) Status = MDO_WRITE_UNAVAILABLE;
        else ++g_MdoWriteReaders;
    }
    xrtMutexUnlock(g_MdoWriteLock);
    return Status;
}

void MdoWriteRelease(bool Exclusive)
{
    if (!g_MdoWriteLock) return;
    xrtMutexLock(g_MdoWriteLock);
    if (Exclusive) g_MdoWriteExclusive = false;
    else if (g_MdoWriteReaders) --g_MdoWriteReaders;
    xrtMutexUnlock(g_MdoWriteLock);
}

MdoWriteStatus MdoWriteAdvance(const MdoWriteProof* Proof)
{
    if (!g_MdoWriteLock || !Proof) return MDO_WRITE_UNAVAILABLE;
    MdoWriteStatus Status = MDO_WRITE_UNAVAILABLE;
    xrtMutexLock(g_MdoWriteLock);
    if (g_MdoWriteExclusive && !g_MdoWriteReaders) {
        Status = MdoWriteVerifyLocked(Proof);
        if (Status == MDO_WRITE_OK) {
            if (g_MdoWriteGeneration == UINT64_MAX) Status = MDO_WRITE_UNAVAILABLE;
            else ++g_MdoWriteGeneration;
        }
    }
    xrtMutexUnlock(g_MdoWriteLock);
    return Status;
}

bool MdoWriteFailure(MdoWriteStatus Result, MdoOperationFailure* Failure)
{
    uint16 Status = Result == MDO_WRITE_REQUIRED ? 428 : Result == MDO_WRITE_INVALID ? 400 :
        Result == MDO_WRITE_STALE ? 412 : Result == MDO_WRITE_BUSY ? 409 : 503;
    cstr Code = Status == 428 ? "write_token_required" : Status == 400 ? "write_token_invalid" :
        Status == 412 ? "write_token_conflict" : Status == 409 ? "write_admission_busy" : "write_admission_unavailable";
    return MdoOperationFail(Failure, Status, Code,
        Status == 409 ? "Wait for accepted writes before removing a project" :
        Status == 412 ? "This page predates project removal or a host restart; reload before writing" :
        "Use the current write token before changing data");
}

bool MdoWriteCheckUpdate(bool AllowRequired, MdoOperationFailure* Failure)
{
    if (MdoUpdateInstalling())
        return MdoOperationFail(Failure, 409, "update_installing",
            "Native update confirmation or installation is in progress");
    if (!AllowRequired && MdoUpdateBlocked())
        return MdoOperationFail(Failure, 409, "update_required",
            "Install the required update before continuing");
    return true;
}

bool MdoWriteCheckHome(MdoOperationFailure* Failure)
{
    MdoHomeSnapshot Home = {.Size = sizeof(Home)};
    if (MdoHomeGetSnapshot(&Home) && Home.RestartRequired)
        return MdoOperationFail(Failure, 503, "home_restart_required",
            "Restart mdo before changing data");
    return true;
}

MdoProjectLease* MdoOperationProjectLease(cstr Project, MdoOperationFailure* Failure)
{
    xwork_error Error = {0};
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(Project, MDO_PROJECT_LEASE_SHARED, &Error);
    if (Lease) return Lease;
    if (Error.eCode == XWORK_ERROR_INVALID_ARGUMENT)
        MdoOperationFail(Failure, 400, "invalid_project", "The project ID is invalid");
    else if (Error.eCode == XWORK_ERROR_CONTEXT && !strcmp(Error.sMessage, "project lifecycle is busy"))
        MdoOperationFail(Failure, 409, "project_busy", "Project data is being changed; try again later");
    else MdoOperationFail(Failure, 503, "project_unavailable", "Project data is unavailable");
    return NULL;
}

bool MdoMutationEnter(MdoMutationGuard* Guard, const MdoWriteProof* Proof,
    cstr Project, bool Stop, MdoOperationFailure* Failure)
{
    memset(Guard, 0, sizeof(*Guard));
    if (!MdoWriteCheckUpdate(Stop, Failure)) return false;
    MdoWriteStatus Result = MdoWriteAcquire(false, Stop ? NULL : Proof);
    if (Result != MDO_WRITE_OK) return MdoWriteFailure(Result, Failure);
    Guard->Admitted = true;
    if (MdoWriteCheckUpdate(Stop, Failure) && MdoWriteCheckHome(Failure) &&
        (!Project || (Guard->Project = MdoOperationProjectLease(Project, Failure)))) return true;
    MdoMutationLeave(Guard);
    return false;
}

void MdoMutationLeave(MdoMutationGuard* Guard)
{
    if (Guard->Project) MdoProjectLeaseRelease(Guard->Project);
    if (Guard->Admitted) MdoWriteRelease(false);
    memset(Guard, 0, sizeof(*Guard));
}

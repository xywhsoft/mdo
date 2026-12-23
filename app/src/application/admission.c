#include <stdio.h>
#include <string.h>

#include "admission.h"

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

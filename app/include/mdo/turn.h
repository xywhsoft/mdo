#ifndef MDO_TURN_H
#define MDO_TURN_H
#include <xsbase.h>
#define MDO_RUN_ID_CAPACITY 49u

/* One user turn can span many attempts. State/Action describe the turn,
 * while State/Terminal in MdoRunInfo describe a single worker. */
typedef struct MdoTurnRecovery {
    char Id[MDO_RUN_ID_CAPACITY];
    char Attempt[MDO_RUN_ID_CAPACITY];
    char State[24];
    char Action[32];
    char Reason[64];
    uint32 Calls;
    uint32 Retries; /* reserved model retries and corrected generations */
    uint32 Limit;
    uint64 Tokens, EstimatedTokens;
    uint32 TokenLimit;
    uint32 Resumes;
    uint32 Automatic;
    uint64 RetryAt;
    uint64 Sequence;
    char Guard[65];
    char Repeat[65]; /* digest of the batch that paused this turn */
    uint64 EventFloor; /* first journal event of this logical turn */
} MdoTurnRecovery;

/* Restarting the worker must never replenish the automatic budget. */
static inline bool MdoTurnCanRetry(const MdoTurnRecovery* Turn, uint32 Limit)
{
    return (uint64)Turn->Retries + Turn->Automatic < Limit;
}

typedef bool (*MdoTurnSaveFn)(cstr Project, cstr Session, const MdoTurnRecovery* Turn);
bool MdoTurnRead(cstr Project, cstr Session, MdoTurnRecovery* Turn);
bool MdoTurnDecode(const xvalue* Data, MdoTurnRecovery* Turn);
bool MdoTurnPortable(const MdoTurnRecovery* Source, char Buffer[1024]);
bool MdoTurnScheduled(const MdoTurnRecovery* Turn);
bool MdoTurnPause(cstr Project, cstr Session, cstr Attempt);
void MdoTurnAbandoned(cstr Project, cstr Session, uint64 Sequence);
#endif

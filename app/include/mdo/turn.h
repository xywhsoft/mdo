#ifndef MDO_TURN_H
#define MDO_TURN_H
#include <xsbase.h>
#define MDO_RUN_ID_CAPACITY 49u

/* Provider traffic and cache-adjusted goal spend for one worker. Unlike
 * task reservations these counters never include unreported estimates. */
typedef struct MdoAttemptUsage {
    uint64 Raw, Effective, Unknown;
} MdoAttemptUsage;

static inline uint64 MdoUsageAdd(uint64 A, uint64 B)
{
    return A > UINT64_MAX-B ? UINT64_MAX : A+B;
}

static inline void MdoUsageRecord(MdoAttemptUsage* Usage, uint64 Total,
    uint64 Input, uint64 Output, uint64 Cached, bool Known)
{
    uint64 Raw = Total ? Total : MdoUsageAdd(Input,Output);
    uint64 Read = Cached <= Input ? Cached : 0u;
    uint64 Effective = Input ? MdoUsageAdd(Input-Read,Output) : Raw;
    Usage->Raw = MdoUsageAdd(Usage->Raw,Raw);
    Usage->Effective = MdoUsageAdd(Usage->Effective,Effective);
    if (!Known) Usage->Unknown = MdoUsageAdd(Usage->Unknown,1u);
}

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
    uint32 StreamRetries; /* aggregate replacements, for accounting */
    uint32 RetryBase, AutomaticBase, ChildStreams, StreamBase;
    uint32 ArgumentCorrections; /* at most one rejected batch per logical turn */
    uint32 Limit;
    uint64 Tokens, EstimatedTokens;
    MdoAttemptUsage Usage;
    uint32 TokenLimit;
    uint32 Resumes;
    uint32 Automatic;
    uint64 RetryAt;
    uint64 Sequence;
    char Guard[65];
    char Repeat[65]; /* digest of the batch that paused this turn */
    uint64 EventFloor; /* first journal event of this logical turn */
} MdoTurnRecovery;

/* Child regenerations count toward the task, never toward its parent streak.
 * StreamBase only advances after a durable root model reply. */
static inline uint32 MdoTurnStreamStreak(const MdoTurnRecovery* Turn)
{
    return Turn->StreamRetries - Turn->ChildStreams - Turn->StreamBase;
}

/* Only a committed response can replenish the ordinary retry budget. */
static inline uint64 MdoTurnRetryStreak(const MdoTurnRecovery* Turn)
{
    return (uint64)(Turn->Retries - Turn->RetryBase) +
        (Turn->Automatic - Turn->AutomaticBase);
}

static inline bool MdoTurnCanRetry(const MdoTurnRecovery* Turn, uint32 Limit)
{
    return MdoTurnRetryStreak(Turn) < Limit;
}

typedef bool (*MdoTurnSaveFn)(cstr Project, cstr Session, const MdoTurnRecovery* Turn);
bool MdoTurnRead(cstr Project, cstr Session, MdoTurnRecovery* Turn);
bool MdoTurnDecode(const xvalue* Data, MdoTurnRecovery* Turn);
bool MdoTurnPortable(const MdoTurnRecovery* Source, char Buffer[1024]);
bool MdoTurnScheduled(const MdoTurnRecovery* Turn);
bool MdoTurnPause(cstr Project, cstr Session, cstr Attempt);
void MdoTurnAbandoned(cstr Project, cstr Session, uint64 Sequence);
#endif

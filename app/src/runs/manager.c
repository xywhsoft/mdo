#include "../../include/mdo/time.h"
#include <stdlib.h>
#include <string.h>

#include "../../include/mdo/runs.h"
#include "../../include/mdo/attachments.h"
#include "../../include/mdo/update.h"
#include "../../include/mdo/application.h"
#include "../../include/mdo/goals.h"
#include "../../include/mdo/home.h"
#include "../service/job.h"
#include "../agents/operations.h"
#include "../service/access.h"
#include "turn_policy.inc.c"
#define MDO_RUN_POLL_DEFAULT 50u
#define MDO_RUN_POLL_MIN 25u
#define MDO_RUN_POLL_MAX 5000u
#define MDO_RUN_ACTIVE_DEFAULT 8u
#define MDO_RUN_ACTIVE_MAX 64u
#define MDO_RUN_RETAINED_DEFAULT 64u
#define MDO_RUN_RETAINED_MAX 256u
#define MDO_RUN_TIMEOUT_MAX (24u * 60u * 60u * 1000u)

typedef struct MdoRunEntry {
    MdoServiceWork Service;
    MdoRunInfo Info;
    MdoSession* Session;
    MdoAgentRun* Run;
    MdoApplicationRunRoute* Route;
    xcancel* Cancel;
    char* FinalText;
    bool Starting;
    bool Finishing;
    bool RestartOnCancel;
    bool RestartTracked;
} MdoRunEntry;

typedef struct MdoRunCleanup {
    MdoServiceWork Service;
    MdoSession* Session;
    MdoAgentRun* Run;
    MdoApplicationRunRoute* Route;
    xwork_run_result Result;
    xwork_error Error;
    xwork_result Status;
    xcancel* Cancel;
    char Id[MDO_RUN_ID_CAPACITY];
    xwork_run_state State;
    bool Failed;
    bool RestartOnCancel;
    bool CancelRequested;
    MdoTurnRecovery Turn;
    bool AllowTimer, GoalContinuation;
} MdoRunCleanup;

typedef struct MdoRunManagerState {
    xmutex* Lock;
    void (*Observer)(void*);
    void* ObserverData;
    xcond* Changed;
    xthread* Thread;
    xwork_runtime* Runtime;
    MdoRunEntry* Entries;
    size_t Count;
    size_t Capacity;
    size_t ActiveCount;
    size_t StartingCount;
    size_t FinishingCount;
    MdoRunManagerOptions Options;
    uint64 RunsStarted;
    uint64 RunsCompleted;
    uint64 RunsFailed;
    bool OwnerRetained;
    bool Stopping;
    bool Initialized;
} MdoRunManagerState;

typedef struct MdoRunSnapshotItem {
    MdoRunInfo Info;
    char* FinalText;
} MdoRunSnapshotItem;

typedef enum MdoRunRestartState {
    MDO_RUN_RESTART_ACTIVE = 'r',
    MDO_RUN_RESTART_STOPPED = 's',
    MDO_RUN_RESTART_CONTINUE = 'c',
    MDO_RUN_RESTART_SHUTDOWN = 'h'
} MdoRunRestartState;

struct MdoRunSnapshot {
    xatomic32 Refs;
    MdoRunSnapshotItem* Items;
    size_t Count;
};

static MdoRunManagerState g_MdoRuns;

void MdoRunObserve(void (*Changed)(void*), void* Data)
{
    if ( g_MdoRuns.Lock == NULL ) return;
    xrtMutexLock(g_MdoRuns.Lock);
    g_MdoRuns.Observer = Changed; g_MdoRuns.ObserverData = Data;
    xrtMutexUnlock(g_MdoRuns.Lock);
}

static void MdoRunsError(xwork_error* Error, xwork_error_code Code,
    const char* Message)
{
    if ( Error == NULL ) return;
    xworkErrorInit(Error);
    Error->eCode = Code;
    snprintf(Error->sMessage, sizeof(Error->sMessage), "%s",
        Message != NULL && Message[0] != '\0' ? Message :
        "interactive run operation failed");
}

static bool MdoRunsTerminal(xwork_run_state State)
{
    return State == XWORK_RUN_SUCCEEDED || State == XWORK_RUN_FAILED ||
        State == XWORK_RUN_CANCELLED || State == XWORK_RUN_TIMED_OUT;
}

static bool MdoRunsIdValid(const char* Text, size_t Capacity)
{
    size_t i;
    size_t Size;
    if ( Text == NULL || Text[0] == '\0' ) return false;
    Size = strlen(Text);
    if ( Size >= Capacity || (Size == 1u && Text[0] == '.') ||
         (Size == 2u && Text[0] == '.' && Text[1] == '.') ) return false;
    for ( i = 0u; i < Size; ++i ) {
        unsigned char Byte = (unsigned char)Text[i];
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && i != 0u) ) continue;
        return false;
    }
    return true;
}

#include "turn_store.inc.c"

static bool MdoRunsPromptValid(const char* Prompt, bool AllowEmpty)
{
    size_t Size;
    if ( Prompt == NULL || (!AllowEmpty && Prompt[0] == '\0') ) return false;
    Size = strlen(Prompt);
    return xrtUtf8Valid(xrtStrViewN(Prompt, Size), NULL);
}

static bool MdoRunsRestartPath(cstr Project, cstr Session, bool Update,
    char Path[MDO_SESSION_PATH_CAPACITY])
{
    if (!MdoRunsIdValid(Project, MDO_PROJECT_ID_CAPACITY) ||
        !MdoRunsIdValid(Session, MDO_SESSION_ID_CAPACITY)) return false;
    int Size = snprintf(Path, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/%s", Project, Session, Update ? "run-update-restart" : "run-restart");
    return Size > 0 && (size_t)Size < MDO_SESSION_PATH_CAPACITY;
}

static bool MdoRunsRestartReadFile(cstr Project, cstr Session, bool Update,
    char Id[MDO_RUN_ID_CAPACITY], MdoRunRestartState* State)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Record[MDO_RUN_ID_CAPACITY + 1u];
    bool Exists = false;
    xfileinfo Info;
    Id[0] = '\0';
    *State = 0;
    if (!MdoRunsRestartPath(Project, Session, Update, Path) ||
        !MdoHomeExternalStat(Path, &Exists, &Info)) return false;
    if (!Exists) return true;
    if (Info.Type != XFILE_TYPE_FILE || !(Info.Available & XFILE_INFO_SIZE) ||
        Info.Size < 2u || Info.Size >= sizeof(Record)) return false;
    xfile File = MdoHomeOpenRead(Path);
    if (!File) return false;
    size_t Size = (size_t)Info.Size;
    bool Read = xrtReadFull(File, Record, Size, NULL);
    xrtClose(File);
    if (!Read || (Record[0] != MDO_RUN_RESTART_ACTIVE &&
        Record[0] != MDO_RUN_RESTART_STOPPED && Record[0] != MDO_RUN_RESTART_CONTINUE &&
        Record[0] != MDO_RUN_RESTART_SHUTDOWN) ||
        memchr(Record, 0, Size)) return false;
    Record[Size] = '\0';
    if (!MdoRunsIdValid(Record + 1, MDO_RUN_ID_CAPACITY)) return false;
    memcpy(Id, Record + 1, Size);
    *State = (MdoRunRestartState)Record[0];
    return true;
}

bool MdoRunRestartRead(cstr Project, cstr Session, char Id[MDO_RUN_ID_CAPACITY],
    bool* Stopped, bool* Shutdown)
{
    MdoRunRestartState State;
    bool Ok = MdoRunsRestartReadFile(Project, Session, false, Id, &State);
    if (Stopped) *Stopped = State == MDO_RUN_RESTART_STOPPED || State == MDO_RUN_RESTART_CONTINUE;
    if (Shutdown) *Shutdown = State == MDO_RUN_RESTART_SHUTDOWN;
    return Ok;
}

bool MdoRunContinuePending(cstr Project, cstr Session, char Id[MDO_RUN_ID_CAPACITY])
{
    MdoRunRestartState State;
    return MdoRunsRestartReadFile(Project, Session, false, Id, &State) &&
        State == MDO_RUN_RESTART_CONTINUE;
}

bool MdoRunReadIntent(cstr Project, cstr Session, char Id[MDO_RUN_ID_CAPACITY],
    bool* Stopped, bool* Continue, bool* Update)
{
    MdoRunRestartState State;
    if (!MdoRunsRestartReadFile(Project, Session, false, Id, &State)) return false;
    *Continue = State == MDO_RUN_RESTART_CONTINUE;
    *Stopped = State == MDO_RUN_RESTART_STOPPED || *Continue;
    *Update = false;
    if (State == MDO_RUN_RESTART_SHUTDOWN) {
        char Expected[MDO_RUN_ID_CAPACITY];
        if (!MdoRunsRestartReadFile(Project, Session, true, Expected, &State)) return false;
        *Update = !strcmp(Expected, Id);
    }
    return true;
}

bool MdoRunUpdateRestartPending(cstr Project, cstr Session)
{
    char Update[MDO_RUN_ID_CAPACITY], Run[MDO_RUN_ID_CAPACITY];
    bool Shutdown = false;
    MdoRunRestartState State;
    bool Pending = MdoRunsRestartReadFile(Project, Session, true, Update, &State) &&
        Update[0] && MdoRunRestartRead(Project, Session, Run, NULL, &Shutdown) &&
        Shutdown && !strcmp(Update, Run);
    if (!Pending) xrtClearError();
    return Pending;
}

static bool MdoRunsRestartWriteFile(const MdoRunInfo* Run, MdoRunRestartState State,
    bool Update)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Record[MDO_RUN_ID_CAPACITY + 1u];
    int Size = snprintf(Record, sizeof(Record), "%c%s", State, Run->Id);
    return Size > 1 && (size_t)Size < sizeof(Record) &&
        MdoRunsRestartPath(Run->ProjectId, Run->SessionId, Update, Path) &&
        MdoHomeAtomicWrite(Path, Record, (size_t)Size, false);
}

static bool MdoRunsRestartWrite(const MdoRunInfo* Run, MdoRunRestartState State)
{
    return MdoRunsRestartWriteFile(Run, State, false);
}

static void MdoRunsRestartMark(const MdoRunInfo* Run, MdoRunRestartState State)
{
    char Saved[MDO_RUN_ID_CAPACITY];
    if (MdoRunRestartRead(Run->ProjectId, Run->SessionId, Saved, NULL, NULL) &&
        !strcmp(Saved, Run->Id)) (void)MdoRunsRestartWrite(Run, State);
    xrtClearError();
}

static void MdoRunsRestartClear(cstr Project, cstr Session, cstr RunId)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Saved[MDO_RUN_ID_CAPACITY];
    if (MdoRunRestartRead(Project, Session, Saved, NULL, NULL) &&
        !strcmp(Saved, RunId) && MdoRunsRestartPath(Project, Session, false, Path)) {
        (void)MdoHomeRemove(Path, false);
        if (MdoRunsRestartPath(Project, Session, true, Path)) (void)MdoHomeRemove(Path, false);
    }
}

static bool MdoRunsClientResumeIdValid(const char* Id)
{
    size_t i;
    if ( Id == NULL || strlen(Id) != 32u ) return false;
    for ( i = 0u; i < 32u; ++i )
        if ( !((Id[i] >= '0' && Id[i] <= '9') ||
               (Id[i] >= 'a' && Id[i] <= 'f')) ) return false;
    return true;
}

static bool MdoRunsRecoveryTokenValid(MdoAgentSession* Agent,
    const MdoRunStartOptions* Options, MdoGoalRecovery* Recovery, xwork_error* Error)
{
    xwork_recovery_snapshot* Snapshot;
    char CurrentToken[MDO_AGENT_RECOVERY_TOKEN_CAPACITY];
    bool ResumeRequired = false;
    uint64 LastSequence = 0u;
    MdoConversationPageInfo Page = {0};
    MdoSessionEventSnapshot* Events;

    Events = MdoSessionRecoveryPage(Options->ProjectId, Options->SessionId, &Page, Error);
    if (Events == NULL) return false;
    /* Use the same durable turn and epoch as the token. A session can also
     * contain ordinary turns interleaved with its long-running goal. */
    if (!Options->GoalContinuation) {
        Recovery->Automatic = Options->AutomaticRecovery;
        Recovery->Timer = Options->TimerRecovery;
        for (size_t i = MdoSessionEventSnapshotCount(Events); i > 0u; --i) {
            MdoSessionEventInfo Event = {.Size = sizeof(Event)};
            if (!MdoSessionEventSnapshotAt(Events, i - 1u, &Event)) {
                MdoSessionEventSnapshotRelease(Events);
                MdoRunsError(Error, XWORK_ERROR_IO, "cannot identify the interrupted turn");
                return false;
            }
            if (Event.AgentDepth || Event.Source.Member[0] || Event.Kind != XWORK_EVENT_AGENT_START) continue;
            Recovery->Required = Event.GoalContinuation;
            snprintf(Recovery->Previous, sizeof(Recovery->Previous), "%s", Event.GoalHostRunId);
            break;
        }
    }
    MdoSessionEventSnapshotRelease(Events);

    Snapshot = MdoAgentSessionRecoverySnapshot(Agent, Error);
    if ( Snapshot == NULL ) return false;
    if ( !MdoAgentSessionRecoveryRequired(Agent, &ResumeRequired, Error) ||
         !MdoAgentSessionLastSequence(Agent, &LastSequence, Error) ) {
        xworkRecoverySnapshotRelease(Snapshot);
        return false;
    }
    if ( !ResumeRequired || !MdoAgentRecoverySnapshotToken(Snapshot,
            ResumeRequired, LastSequence, Page.Epoch, CurrentToken) ) {
        xworkRecoverySnapshotRelease(Snapshot);
        MdoRunsError(Error, ResumeRequired ? XWORK_ERROR_CONTEXT :
            XWORK_ERROR_POLICY, ResumeRequired ?
            "cannot fingerprint the current recovery state" :
            "durable session has no interrupted run to resume");
        return false;
    }
    bool Matches = Options->RecoveryToken && !strcmp(CurrentToken, Options->RecoveryToken) &&
        xworkRecoverySnapshotValidate(Snapshot, Options->ResumeOptions, Error);
    xworkRecoverySnapshotRelease(Snapshot);
    if (!Matches) {
        MdoRunsError(Error, XWORK_ERROR_POLICY,
            "recovery state changed after it was inspected");
        return false;
    }
    return true;
}

static size_t MdoRunsFindLocked(const char* RunId)
{
    size_t i;
    for ( i = 0u; i < g_MdoRuns.Count; ++i ) {
        if ( strcmp(g_MdoRuns.Entries[i].Info.Id, RunId) == 0 ) return i;
    }
    return SIZE_MAX;
}
/* The same lock protects run admission, explicit pause and timer pickup. */
bool MdoTurnPause(cstr Project, cstr Session, cstr Attempt)
{
    if (!g_MdoRuns.Lock || !Attempt) return false;
    bool Ok = false;
    MdoTurnRecovery Turn;
    xrtMutexLock(g_MdoRuns.Lock);
    for (size_t i = 0u; i < g_MdoRuns.Count; ++i) {
        MdoRunInfo* Run = &g_MdoRuns.Entries[i].Info;
        if (!Run->Terminal && !strcmp(Run->ProjectId, Project) && !strcmp(Run->SessionId, Session))
            goto done;
    }
    if (!MdoTurnRead(Project, Session, &Turn) || !MdoTurnScheduled(&Turn) ||
        strcmp(Attempt, Turn.Attempt)) goto done;
    MdoTurnDisposition(&Turn, "paused", "continue", "automatic_paused");
    Ok = MdoTurnSave(Project, Session, &Turn);
    if (Ok) {
        size_t Index = MdoRunsFindLocked(Attempt);
        if (Index != SIZE_MAX) g_MdoRuns.Entries[Index].Info.Turn = Turn;
        if (g_MdoRuns.Observer) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
    }
done:
    xrtMutexUnlock(g_MdoRuns.Lock);
    return Ok;
}

bool MdoRunGetInfo(const char* Id,MdoRunInfo* Info){
    if(!g_MdoRuns.Lock||!Id||!Info||Info->Size<sizeof(*Info))return false;
    xrtMutexLock(g_MdoRuns.Lock);size_t At=MdoRunsFindLocked(Id);bool Found=At!=SIZE_MAX;
    if(Found){uint32 Size=Info->Size;*Info=g_MdoRuns.Entries[At].Info;Info->Size=Size;}xrtMutexUnlock(g_MdoRuns.Lock);return Found;
}

static bool MdoRunsGrowLocked(void)
{
    size_t Next;
    MdoRunEntry* Entries;
    if ( g_MdoRuns.Count < g_MdoRuns.Capacity ) return true;
    if ( g_MdoRuns.Capacity >= g_MdoRuns.Options.MaxRetained ) return false;
    Next = g_MdoRuns.Capacity != 0u ? g_MdoRuns.Capacity * 2u : 8u;
    if ( Next > g_MdoRuns.Options.MaxRetained )
        Next = g_MdoRuns.Options.MaxRetained;
    Entries = (MdoRunEntry*)xrtRealloc(g_MdoRuns.Entries,
        Next * sizeof(*Entries));
    if ( Entries == NULL ) return false;
    g_MdoRuns.Entries = Entries;
    g_MdoRuns.Capacity = Next;
    return true;
}

static void MdoRunsRemoveLocked(size_t Index)
{
    MdoRunEntry* Entry = &g_MdoRuns.Entries[Index];
    xrtFree(Entry->FinalText);
    if ( Index + 1u < g_MdoRuns.Count ) {
        memmove(&g_MdoRuns.Entries[Index], &g_MdoRuns.Entries[Index + 1u],
            (g_MdoRuns.Count - Index - 1u) * sizeof(*g_MdoRuns.Entries));
    }
    --g_MdoRuns.Count;
    memset(&g_MdoRuns.Entries[g_MdoRuns.Count], 0,
        sizeof(*g_MdoRuns.Entries));
}

static bool MdoRunsMakeRoomLocked(void)
{
    size_t i;
    if ( g_MdoRuns.Count < g_MdoRuns.Options.MaxRetained ) return true;
    for ( i = 0u; i < g_MdoRuns.Count; ++i ) {
        MdoRunEntry* Entry = &g_MdoRuns.Entries[i];
        if ( !Entry->Starting && !Entry->Finishing &&
             Entry->Info.Terminal && Entry->Run == NULL &&
             Entry->Session == NULL && Entry->Cancel == NULL ) {
            MdoRunsRemoveLocked(i);
            return true;
        }
    }
    return false;
}

static bool MdoRunsAssignIdLocked(char Output[MDO_RUN_ID_CAPACITY])
{
    unsigned Attempt;
    for ( Attempt = 0u; Attempt < 8u; ++Attempt ) {
        char* Xid = xrtXidMakeString();
        int Written;
        if ( Xid == NULL ) return false;
        Written = snprintf(Output, MDO_RUN_ID_CAPACITY, "run-%s", Xid);
        xrtFree(Xid);
        if ( Written > 0 && (size_t)Written < MDO_RUN_ID_CAPACITY &&
             MdoRunsFindLocked(Output) == SIZE_MAX ) return true;
    }
    return false;
}

static char* MdoRunsCopyFinal(const char* Text, size_t* Size,
    bool* Truncated)
{
    size_t SourceSize;
    size_t CopySize;
    char* Copy;
    *Size = 0u;
    *Truncated = false;
    if ( Text == NULL ) return NULL;
    SourceSize = strlen(Text);
    CopySize = SourceSize;
    if ( CopySize > MDO_RUN_FINAL_TEXT_LIMIT ) {
        CopySize = MDO_RUN_FINAL_TEXT_LIMIT;
        while ( CopySize != 0u &&
                (((unsigned char)Text[CopySize] & 0xc0u) == 0x80u) )
            --CopySize;
        *Truncated = true;
    }
    Copy = (char*)xrtMalloc(CopySize + 1u);
    if ( Copy == NULL ) return NULL;
    if ( CopySize != 0u ) memcpy(Copy, Text, CopySize);
    Copy[CopySize] = '\0';
    *Size = CopySize;
    return Copy;
}

static void MdoRunsCleanup(MdoRunCleanup* Items, size_t Count,
    bool RequestCancel)
{
    size_t i;
    for ( i = 0u; i < Count; ++i ) {
        if ( RequestCancel && Items[i].Cancel != NULL )
            (void)xrtCancelRequest(Items[i].Cancel);
        if(RequestCancel&&Items[i].Route&&Items[i].Run)
            Items[i].Status=MdoAgentRunWait(Items[i].Run,MDO_DEADLINE_NEVER,&Items[i].Result,&Items[i].Error);
        cstr SummaryReason=MdoAgentRunSummaryReason(Items[i].Run,&Items[i].Error);
        MdoAgentRunDestroy(Items[i].Run);
        if(Items[i].Route){
            if(!MdoApplicationRunRouteFinish(Items[i].Route,Items[i].Status,&Items[i].Result,&Items[i].Error,true)){
                Items[i].Failed=true;Items[i].State=XWORK_RUN_FAILED;
            }
        }
        bool RecoveryRequired = false;
        bool RecoveryKnown = Items[i].State == XWORK_RUN_SUCCEEDED;
        if (!RequestCancel && !RecoveryKnown && !MdoApplicationRunRouteMember(Items[i].Route)) {
            MdoAgentSession* Agent = MdoSessionAgentRef(Items[i].Session);
            if (Agent) {
                xwork_error Error;
                RecoveryKnown = MdoAgentSessionRecoveryRequired(Agent, &RecoveryRequired, &Error);
                if (RecoveryRequired && !MdoAgentSessionLastSequence(Agent, &Items[i].Turn.Sequence, &Error))
                    RecoveryKnown = false;
                MdoAgentSessionRelease(Agent);
            }
        }
        MdoTurnDecide(&Items[i].Turn, Items[i].State, &Items[i].Error,
            Items[i].CancelRequested, RecoveryKnown, RecoveryRequired, SummaryReason);
        MdoSessionInfo SessionInfo = {0}; SessionInfo.Size = sizeof(SessionInfo);
        if ( MdoSessionGetInfo(Items[i].Session, &SessionInfo) ) {
            if (Items[i].AllowTimer && !RequestCancel && !Items[i].CancelRequested &&
                RecoveryKnown && RecoveryRequired && !MdoApplicationRunRouteMember(Items[i].Route) &&
                (Items[i].GoalContinuation || !MdoGoalOwnsTurn(SessionInfo.ProjectId, SessionInfo.Id, Items[i].Id)))
                MdoTurnSchedule(Items[i].Session, &SessionInfo, &Items[i].Turn, &Items[i].Error);
            bool TurnSaved = RequestCancel || !Items[i].Turn.Id[0] ||
                MdoApplicationRunRouteMember(Items[i].Route) ||
                MdoTurnSave(SessionInfo.ProjectId, SessionInfo.Id, &Items[i].Turn);
            if (!TurnSaved) {
                MdoTurnDisposition(&Items[i].Turn, "review", "check_storage", "checkpoint_failed");
                xrtClearError();
            }
            bool KeepStop = Items[i].CancelRequested && (!RecoveryKnown || RecoveryRequired);
            if (TurnSaved && !RequestCancel && !KeepStop && !(Items[i].RestartOnCancel && Items[i].State == XWORK_RUN_CANCELLED))
                MdoRunsRestartClear(SessionInfo.ProjectId, SessionInfo.Id, Items[i].Id);
            MdoSessionOutcome Outcome = RequestCancel ? MDO_SESSION_OUTCOME_CANCELLED :
                Items[i].State == XWORK_RUN_SUCCEEDED ? MDO_SESSION_OUTCOME_SUCCEEDED :
                Items[i].State == XWORK_RUN_CANCELLED ? MDO_SESSION_OUTCOME_CANCELLED : MDO_SESSION_OUTCOME_FAILED;
            (void)MdoSessionRecordActivity(SessionInfo.ProjectId, SessionInfo.Id, false, Outcome);
        }
        /* Eligibility alone does not create a new owner. Only a saved
         * timer may defer publication of the terminal service receipt. */
        if (!RequestCancel && Items[i].Service.Id[0] && !Items[i].Turn.RetryAt &&
            !MdoServiceWorkFinish(&Items[i].Service,Items[i].State,&Items[i].Result)) xrtClearError();
        if (Items[i].Route || Items[i].Service.Id[0]) xworkRunResultUnit(&Items[i].Result);
        MdoSessionRelease(Items[i].Session);
        MdoApplicationRunRouteRelease(Items[i].Route);
        xrtCancelDestroy(Items[i].Cancel);
        if ( !RequestCancel ) {
            size_t Index;
            MdoRunEntry* Entry;
            /* Completion also promises that the session can accept its next
             * turn. Destruction can call other managers, so release outside
             * our lock, then publish by ID (entries may move meanwhile).
             * FinishingCount pins this manager through that whole interval. */
            (void)xrtMutexLock(g_MdoRuns.Lock);
            Index = MdoRunsFindLocked(Items[i].Id);
            Entry = &g_MdoRuns.Entries[Index];
            Entry->Info.State = Items[i].State;
            Entry->Info.Turn = Items[i].Turn;
            Entry->Info.RecoveryKnown = RecoveryKnown;
            Entry->Info.RecoveryRequired = RecoveryRequired;
            if (RecoveryKnown && !RecoveryRequired && Entry->Info.ContinuePending) {
                Entry->Info.ContinuePending = false;
                ++Entry->Info.ContinueRevision;
            }
            Entry->Info.Terminal = true;
            Entry->Info.Finishing = false;
            Entry->Info.StorageWait = MDO_AGENT_STORAGE_READY;
            Entry->Info.ModelWait = NULL;
            Entry->Finishing = false;
            --g_MdoRuns.FinishingCount;
            --g_MdoRuns.ActiveCount;
            if ( g_MdoRuns.RunsCompleted != UINT64_MAX )
                ++g_MdoRuns.RunsCompleted;
            if ( Items[i].Failed && g_MdoRuns.RunsFailed != UINT64_MAX )
                ++g_MdoRuns.RunsFailed;
            if ( g_MdoRuns.Observer != NULL )
                g_MdoRuns.Observer(g_MdoRuns.ObserverData);
            (void)xrtCondBroadcast(g_MdoRuns.Changed);
            (void)xrtMutexUnlock(g_MdoRuns.Lock);
            if (Items[i].Turn.RetryAt) (void)MdoSessionCatalogChanged();
        }
    }
}

void MdoRunManagerOptionsInit(MdoRunManagerOptions* Options)
{
    if ( Options == NULL ) return;
    memset(Options, 0, sizeof(*Options));
    Options->Size = sizeof(*Options);
    Options->Automatic = true;
    Options->PollMilliseconds = MDO_RUN_POLL_DEFAULT;
    Options->MaxActive = MDO_RUN_ACTIVE_DEFAULT;
    Options->MaxRetained = MDO_RUN_RETAINED_DEFAULT;
}

void MdoRunStartOptionsInit(MdoRunStartOptions* Options)
{
    if ( Options == NULL ) return;
    memset(Options, 0, sizeof(*Options));
    Options->Size = sizeof(*Options);
    Options->Origin = MDO_ORIGIN_USER;
}

bool MdoRunManagerPump(size_t* Completed, xwork_error* Error)
{
    MdoRunCleanup Cleanup[MDO_RUN_ACTIVE_MAX];
    size_t CleanupCount = 0u;
    size_t CompletedValue = 0u;
    size_t i;
    bool Ok = true;
    xworkErrorInit(Error);
    memset(Cleanup, 0, sizeof(Cleanup));
    if ( !g_MdoRuns.Initialized || g_MdoRuns.Lock == NULL ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run manager is not initialized");
        return false;
    }
    if ( !xrtMutexLock(g_MdoRuns.Lock) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot lock the interactive run manager");
        return false;
    }
    if ( g_MdoRuns.Stopping ) {
        MdoRunsError(Error, XWORK_ERROR_CANCELLED,
            "interactive run manager is stopping");
        Ok = false;
        goto unlock;
    }
    for ( i = 0u; i < g_MdoRuns.Count; ++i ) {
        MdoRunEntry* Entry = &g_MdoRuns.Entries[i];
        MdoAgentRunInfo AgentInfo;
        xwork_run_result Result;
        xwork_error WaitError;
        xwork_result WaitResult;
        if ( Entry->Starting || Entry->Finishing || Entry->Run == NULL ||
             Entry->Info.Terminal )
            continue;
        memset(&AgentInfo, 0, sizeof(AgentInfo));
        AgentInfo.Size = sizeof(AgentInfo);
        if ( !MdoAgentRunGetInfo(Entry->Run, &AgentInfo) ) {
            MdoRunsError(Error, XWORK_ERROR_CONTEXT,
                "cannot inspect an interactive Agent run");
            Ok = false;
            break;
        }
        if ( !MdoRunsTerminal(AgentInfo.Run.eState) ) {
            bool Changed = Entry->Info.State != AgentInfo.Run.eState ||
                Entry->Info.ModelWait != AgentInfo.ModelWait ||
                Entry->Info.StorageWait != AgentInfo.StorageWait ||
                Entry->Info.ModelCalls != AgentInfo.ModelCalls ||
                Entry->Info.ToolCalls != AgentInfo.ToolCalls ||
                Entry->Info.Compactions != AgentInfo.Compactions;
            Entry->Info.AgentTurns = AgentInfo.AgentTurns;
            Entry->Info.ModelCalls = AgentInfo.ModelCalls;
            Entry->Info.ToolCalls = AgentInfo.ToolCalls;
            Entry->Info.Compactions = AgentInfo.Compactions;
            Entry->Info.State = AgentInfo.Run.eState;
            Entry->Info.ModelWait = AgentInfo.ModelWait;
            Entry->Info.StorageWait = AgentInfo.StorageWait;
            if ( Changed && g_MdoRuns.Observer != NULL )
                g_MdoRuns.Observer(g_MdoRuns.ObserverData);
        }
        Entry->Info.Turn.Calls = AgentInfo.TurnCalls;
        Entry->Info.Turn.Retries = AgentInfo.TurnRetries;
        Entry->Info.Turn.StreamRetries = AgentInfo.TurnStreamRetries;
        Entry->Info.Turn.RetryBase = AgentInfo.TurnRetryBase;
        Entry->Info.Turn.AutomaticBase = AgentInfo.TurnAutomaticBase;
        Entry->Info.Turn.ChildStreams = AgentInfo.TurnChildStreams;
        Entry->Info.Turn.StreamBase = AgentInfo.TurnStreamBase;
        Entry->Info.Turn.ArgumentCorrections = AgentInfo.TurnArgumentCorrections;
        Entry->Info.Turn.Limit = AgentInfo.TurnCallLimit;
        Entry->Info.Turn.Tokens = AgentInfo.TurnTokens;
        Entry->Info.Turn.EstimatedTokens = AgentInfo.TurnEstimatedTokens;
        Entry->Info.Turn.Usage = AgentInfo.AttemptUsage;
        Entry->Info.Turn.TokenLimit = AgentInfo.TurnTokenLimit;
        Entry->Info.Result = AgentInfo.Run.eResult;
        snprintf(Entry->Info.ModelId, sizeof(Entry->Info.ModelId), "%s", AgentInfo.ModelId);
        snprintf(Entry->Info.ReasoningEffort, sizeof(Entry->Info.ReasoningEffort), "%s", AgentInfo.ReasoningEffort);
        Entry->Info.CreatedMicroseconds = AgentInfo.Run.uCreatedUs;
        Entry->Info.StartedMicroseconds = AgentInfo.Run.uStartedUs;
        Entry->Info.EndedMicroseconds = AgentInfo.Run.uEndedUs;
        if ( !MdoRunsTerminal(AgentInfo.Run.eState) ) continue;
        Entry->Info.EndedAt = MdoUtcUs();
        memset(&Result, 0, sizeof(Result));
        xworkErrorInit(&WaitError);
        WaitResult = MdoAgentRunWait(Entry->Run, MDO_DEADLINE_NEVER,
            &Result, &WaitError);
        if (Result.sStoppedBatch[0] || Result.uToolCalls || WaitResult == XWORK_RESULT_OK)
            memcpy(Entry->Info.Turn.Repeat, Result.sStoppedBatch, sizeof(Result.sStoppedBatch));
        Entry->Info.ErrorCode = WaitError.eCode;
        Entry->Info.Result = AgentInfo.Run.eResult;
        Entry->Info.AgentTurns = Result.uAgentTurns;
        Entry->Info.ModelCalls = Result.uModelCalls;
        Entry->Info.ToolCalls = Result.uToolCalls;
        Entry->Info.Compactions = Result.uCompactions;
        if ( Result.sFinalText != NULL ) {
            Entry->FinalText = MdoRunsCopyFinal(Result.sFinalText,
                &Entry->Info.FinalTextBytes,
                &Entry->Info.FinalTextTruncated);
            Entry->Info.FinalTextAvailable = Entry->FinalText != NULL;
            if ( Entry->FinalText == NULL &&
                 Entry->Info.ErrorCode == XWORK_ERROR_NONE )
                Entry->Info.ErrorCode = XWORK_ERROR_OUT_OF_MEMORY;
        }
        Cleanup[CleanupCount].AllowTimer = AgentInfo.RejectedWithoutDelivery;
        Cleanup[CleanupCount].GoalContinuation = Entry->Info.GoalContinuation;
        Cleanup[CleanupCount].Turn = Entry->Info.Turn;
        Cleanup[CleanupCount].Error = WaitError;
        Cleanup[CleanupCount].Service = Entry->Service;
        Cleanup[CleanupCount].Service.Dispatched = AgentInfo.TurnCalls;
        Cleanup[CleanupCount].Service.Resumes = Entry->Info.Turn.Resumes;
        Cleanup[CleanupCount].Service.InputTokens = AgentInfo.InputTokens;
        Cleanup[CleanupCount].Service.OutputTokens = AgentInfo.OutputTokens;
        if(Entry->Route || Entry->Service.Id[0]){Cleanup[CleanupCount].Result=Result;Cleanup[CleanupCount].Status=WaitResult;}
        else xworkRunResultUnit(&Result);
        Cleanup[CleanupCount].Run = Entry->Run;
        Cleanup[CleanupCount].Route = Entry->Route;
        Cleanup[CleanupCount].Session = Entry->Session;
        Cleanup[CleanupCount].Cancel = Entry->Cancel;
        snprintf(Cleanup[CleanupCount].Id, sizeof(Cleanup[CleanupCount].Id),
            "%s", Entry->Info.Id);
        Cleanup[CleanupCount].State = AgentInfo.Run.eState;
        Cleanup[CleanupCount].Failed = WaitResult != XWORK_RESULT_OK;
        Cleanup[CleanupCount].RestartOnCancel = Entry->RestartOnCancel;
        Cleanup[CleanupCount].CancelRequested = Entry->Info.CancelRequested;
        ++CleanupCount;
        Entry->Finishing = true;
        Entry->Info.Finishing = true;
        Entry->Info.ModelWait = NULL;
        ++g_MdoRuns.FinishingCount;
        Entry->Run = NULL;
        Entry->Route = NULL;
        Entry->Session = NULL;
        Entry->Cancel = NULL;
        ++CompletedValue;
    }
unlock:
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    MdoRunsCleanup(Cleanup, CleanupCount, false);
    if ( Completed != NULL ) *Completed = CompletedValue;
    return Ok;
}

/* The updater has closed admission. Wait for in-flight reservations to finish
 * before stopping anything that could still cross the Agent Start boundary. */
bool MdoRunManagerSuspendForUpdate(bool* Starting)
{
    if (!Starting || !g_MdoRuns.Lock || !xrtMutexLock(g_MdoRuns.Lock)) return false;
    *Starting = g_MdoRuns.StartingCount != 0u;
    bool Ok = !g_MdoRuns.Stopping;
    for (size_t i = 0; Ok && !*Starting && i < g_MdoRuns.Count; ++i) {
        MdoRunEntry* Entry = &g_MdoRuns.Entries[i];
        if (Entry->Info.Terminal || Entry->Finishing || Entry->Info.CancelRequested) continue;
        if (Entry->RestartTracked) {
            /* Keep the ordinary shutdown record readable if installation
             * rolls back to a build without automatic updater recovery. */
            Ok = MdoRunsRestartWrite(&Entry->Info, MDO_RUN_RESTART_SHUTDOWN) &&
                MdoRunsRestartWriteFile(&Entry->Info, MDO_RUN_RESTART_SHUTDOWN, true);
            if (!Ok) break;
            Entry->RestartOnCancel = true;
        }
        Entry->Info.CancelRequested = true;
        (void)xrtCancelRequest(Entry->Cancel);
    }
    xrtMutexUnlock(g_MdoRuns.Lock);
    return Ok;
}

static int32 MdoRunsThread(ptr Data)
{
    (void)Data;
    for ( ; ; ) {
        bool Stop;
        uint32 Poll;
        xwork_error Error;
        if ( !xrtMutexLock(g_MdoRuns.Lock) ) break;
        Stop = g_MdoRuns.Stopping;
        Poll = g_MdoRuns.Options.PollMilliseconds;
        if ( !Stop )
            (void)xrtCondWaitFor(g_MdoRuns.Changed, g_MdoRuns.Lock, MdoDurationMs((uint64)Poll * UINT64_C(1000)));
        Stop = g_MdoRuns.Stopping;
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
        if ( Stop ) break;
        (void)MdoRunManagerPump(NULL, &Error);
    }
    return 0;
}

bool MdoRunManagerInit(xwork_runtime* Runtime,
    const MdoRunManagerOptions* Options, xwork_error* Error)
{
    MdoRunManagerOptions Defaults;
    bool OwnerRetained = false;
    xworkErrorInit(Error);
    if ( g_MdoRuns.Initialized ) return true;
    if ( Options == NULL ) {
        MdoRunManagerOptionsInit(&Defaults);
        Options = &Defaults;
    }
    if ( Runtime == NULL || MdoSessionManagerGeneration() == 0u ||
         Options->Size < sizeof(*Options) ||
         Options->PollMilliseconds < MDO_RUN_POLL_MIN ||
         Options->PollMilliseconds > MDO_RUN_POLL_MAX ||
         Options->MaxActive == 0u ||
         Options->MaxActive > MDO_RUN_ACTIVE_MAX ||
         Options->MaxRetained < Options->MaxActive ||
         Options->MaxRetained > MDO_RUN_RETAINED_MAX ||
         ((Options->OnOwnerRetain != NULL) !=
          (Options->OnOwnerRelease != NULL)) ) {
        MdoRunsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid interactive run manager configuration");
        return false;
    }
    if ( Options->OnOwnerRetain != NULL ) {
        OwnerRetained = Options->OnOwnerRetain(Options->OwnerUserData);
        if ( !OwnerRetained ) {
            MdoRunsError(Error, XWORK_ERROR_CONTEXT,
                "interactive run callback owner is closing");
            return false;
        }
    }
    memset(&g_MdoRuns, 0, sizeof(g_MdoRuns));
    g_MdoRuns.Lock = xrtMutexCreate();
    g_MdoRuns.Changed = xrtCondCreate();
    g_MdoRuns.Runtime = xworkRuntimeRef(Runtime);
    g_MdoRuns.Options = *Options;
    g_MdoRuns.OwnerRetained = OwnerRetained;
    if ( g_MdoRuns.Lock == NULL || g_MdoRuns.Changed == NULL ||
         g_MdoRuns.Runtime == NULL ) {
        MdoRunManagerUnit();
        MdoRunsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot allocate interactive run manager state");
        return false;
    }
    g_MdoRuns.Initialized = true;
    if ( Options->Automatic ) {
        g_MdoRuns.Thread = xrtThreadCreate(MdoRunsThread, NULL, 0u);
        if ( g_MdoRuns.Thread == NULL ) {
            MdoRunManagerUnit();
            MdoRunsError(Error, XWORK_ERROR_CONTEXT,
                "cannot start the interactive run poller");
            return false;
        }
    }
    return true;
}

void MdoRunManagerUnit(void)
{
    xthread* Thread = NULL;
    MdoRunEntry* Entries = NULL;
    size_t Count = 0u;
    size_t i;
    MdoRunCleanup Cleanup[MDO_RUN_RETAINED_MAX];
    MdoRunManagerOptions Options;
    bool OwnerRetained;
    memset(Cleanup, 0, sizeof(Cleanup));
    memset(&Options, 0, sizeof(Options));
    if ( g_MdoRuns.Lock != NULL && xrtMutexLock(g_MdoRuns.Lock) ) {
        g_MdoRuns.Stopping = true;
        Thread = g_MdoRuns.Thread;
        g_MdoRuns.Thread = NULL;
        if ( g_MdoRuns.Observer != NULL ) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
        if ( g_MdoRuns.Changed != NULL )
            (void)xrtCondBroadcast(g_MdoRuns.Changed);
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
    } else {
        Thread = g_MdoRuns.Thread;
        g_MdoRuns.Thread = NULL;
    }
    if ( Thread != NULL ) {
        (void)xrtThreadWait(Thread);
        xrtThreadDestroy(Thread);
    }
    if ( g_MdoRuns.Lock != NULL && xrtMutexLock(g_MdoRuns.Lock) ) {
        while ( (g_MdoRuns.StartingCount != 0u ||
                 g_MdoRuns.FinishingCount != 0u) &&
                g_MdoRuns.Changed != NULL )
            (void)xrtCondWait(g_MdoRuns.Changed, g_MdoRuns.Lock);
        Entries = g_MdoRuns.Entries;
        Count = g_MdoRuns.Count;
        for (i = 0u; i < Count; ++i)
            if (!Entries[i].Info.Terminal && !Entries[i].Info.CancelRequested)
                MdoRunsRestartMark(&Entries[i].Info, MDO_RUN_RESTART_SHUTDOWN);
        g_MdoRuns.Entries = NULL;
        g_MdoRuns.Count = 0u;
        g_MdoRuns.Capacity = 0u;
        g_MdoRuns.ActiveCount = 0u;
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
    } else {
        Entries = g_MdoRuns.Entries;
        Count = g_MdoRuns.Count;
    }
    for ( i = 0u; i < Count; ++i ) {
        Cleanup[i].Run = Entries[i].Run;
        Cleanup[i].Route = Entries[i].Route;
        Cleanup[i].Session = Entries[i].Session;
        Cleanup[i].Cancel = Entries[i].Cancel;
        xrtFree(Entries[i].FinalText);
    }
    MdoRunsCleanup(Cleanup, Count, true);
    xrtFree(Entries);
    Options = g_MdoRuns.Options;
    OwnerRetained = g_MdoRuns.OwnerRetained;
    if ( g_MdoRuns.Runtime != NULL )
        xworkRuntimeRelease(g_MdoRuns.Runtime);
    if ( g_MdoRuns.Changed != NULL )
        (void)xrtCondDestroy(g_MdoRuns.Changed);
    if ( g_MdoRuns.Lock != NULL )
        (void)xrtMutexDestroy(g_MdoRuns.Lock);
    memset(&g_MdoRuns, 0, sizeof(g_MdoRuns));
    if ( OwnerRetained && Options.OnOwnerRelease != NULL )
        Options.OnOwnerRelease(Options.OwnerUserData);
}

bool MdoRunStartWithOutcome(const MdoRunStartOptions* Options,
    MdoRunInfo* Info, xwork_error* Error, bool* MayHaveExecuted)
{
    MdoSessionRuntimeOptions RuntimeOptions;
    MdoAgentRunOptions RunOptions;
    MdoAgentRunInfo AgentInfo;
    MdoSession* Session = NULL;
    MdoAgentSession* Agent = NULL;
    MdoAgentRun* Run = NULL;
    MdoApplicationRunRoute* Route = NULL;
    xcancel* Cancel = NULL;
    xcancel* StartCancel = NULL;
    MdoRunEntry* Entry;
    MdoRunInfo Reserved;
    uint64 Deadline;
    size_t Index;
    bool Ready = false;
    bool Published = false;
    bool StartingOwned = false;
    bool Stopping = false;
    uint64 ImageRunId = 0u;
    bool Entered = false;
    if ( MayHaveExecuted != NULL ) *MayHaveExecuted = false;
    xworkErrorInit(Error);
    if ( MdoUpdateBlocked() || MdoUpdateInstalling() ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT, "application update required before starting work");
        return false;
    }
    if ( Options == NULL || Options->Size < sizeof(*Options) ||
         !MdoRunsIdValid(Options->ProjectId, MDO_PROJECT_ID_CAPACITY) ||
         !MdoRunsIdValid(Options->SessionId, MDO_SESSION_ID_CAPACITY) ||
         ((!Options->Resume && (!MdoRunsPromptValid(Options->Prompt,
                Options->UserMessage != NULL) ||
             (Options->AttachmentCount != 0u &&
              (Options->UserMessage == NULL ||
               Options->AttachmentIds == NULL ||
               Options->AttachmentCount > 4u)) ||
             Options->ResumeOptions != NULL ||
             Options->RecoveryToken != NULL)) ||
          (Options->Resume && (Options->Prompt != NULL ||
             Options->UserMessage != NULL ||
             Options->AttachmentCount != 0u ||
             Options->RecoveryToken == NULL ||
             strlen(Options->RecoveryToken) !=
                MDO_AGENT_RECOVERY_TOKEN_CAPACITY - 1u))) ||
         Options->TimeoutMilliseconds > MDO_RUN_TIMEOUT_MAX ||
         ((Options->ProfileModelId == NULL) !=
          (Options->ProfileReasoningEffort == NULL)) ||
         ((Options->ProfileModelId == NULL) !=
          (Options->ProfilePermissionProfile == NULL)) ||
         ((Options->QueueItemId != NULL || Options->GoalContinuation) !=
          (Options->OnPrepared != NULL)) ||
         (Options->Resume && Options->MemberRoute && Options->ProfileModelId != NULL) ||
         (Options->ClientResumeId != NULL && (!Options->Resume ||
             !MdoRunsClientResumeIdValid(Options->ClientResumeId))) ||
         (Info != NULL && Info->Size < sizeof(*Info)) ) {
        MdoRunsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid interactive run start request");
        return false;
    }
    if ( !g_MdoRuns.Initialized || g_MdoRuns.Lock == NULL ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run manager is not initialized");
        return false;
    }
    MdoServiceWork Service = {0};
    if ((MdoServiceReservedRun(Options->QueueItemId) ||
        (Options->Resume && MdoServiceReservedSession(Options->SessionId))) &&
        !MdoServiceWorkCheck(Options, &Service)) {
        if (Service.Storage) MdoRunsError(Error,XWORK_ERROR_IO,"service_dispatch_storage");
        else if (Service.Busy) MdoRunsError(Error,XWORK_ERROR_CONTEXT,"service_dispatch_busy");
        else if (Service.HistoryChanged) MdoRunsError(Error,XWORK_ERROR_POLICY,"history_changed");
        else MdoRunsError(Error, XWORK_ERROR_POLICY, "service_dispatch_denied");
        return false;
    }
    Cancel = xrtCancelCreate();
    if ( Cancel == NULL ) {
        MdoRunsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot allocate interactive run cancellation state");
        return false;
    }
    memset(&Reserved, 0, sizeof(Reserved));
    Reserved.Size = sizeof(Reserved);
    Reserved.State = XWORK_RUN_CREATED;
    Reserved.Result = XWORK_RESULT_ERROR;
    Reserved.CreatedAt = MdoUtcUs();
    Reserved.CreatedMicroseconds = MdoMonotonicUs();
    Reserved.Resume = Options->Resume;
    Reserved.GoalContinuation = Options->GoalContinuation;
    if ( Options->ClientResumeId != NULL )
        snprintf(Reserved.ClientResumeId, sizeof(Reserved.ClientResumeId),
            "%s", Options->ClientResumeId);
    snprintf(Reserved.ProjectId, sizeof(Reserved.ProjectId), "%s",
        Options->ProjectId);
    snprintf(Reserved.SessionId, sizeof(Reserved.SessionId), "%s",
        Options->SessionId);
    if ( !xrtMutexLock(g_MdoRuns.Lock) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot lock the interactive run manager");
        goto done;
    }
    if ( g_MdoRuns.Stopping ) {
        MdoRunsError(Error, XWORK_ERROR_CANCELLED,
            "interactive run manager is stopping");
        goto unlock_reserve;
    }
    if ( MdoUpdateBlocked() || MdoUpdateInstalling() ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "application update required before starting work");
        goto unlock_reserve;
    }
    if (Service.Id[0]) {
        size_t Active = 0u, InFlight = 0u;
        for (size_t j=0; j<g_MdoRuns.Count; ++j) {
            MdoRunEntry* Other = &g_MdoRuns.Entries[j];
            if (Other->Info.Terminal || !Other->Service.Id[0]) continue;
            ++InFlight;
            if (!strcmp(Other->Service.Application,Service.Application)) ++Active;
        }
        if (!MdoServiceHasResultSlot(InFlight)) {
            MdoRunsError(Error, XWORK_ERROR_LIMIT, "service result storage is backlogged");
            goto unlock_reserve;
        }
        if (Active >= Service.ActiveLimit) {
            MdoRunsError(Error, XWORK_ERROR_LIMIT, "service run active limit was reached");
            goto unlock_reserve;
        }
    }
    if ( g_MdoRuns.ActiveCount + g_MdoRuns.StartingCount >=
            g_MdoRuns.Options.MaxActive ) {
        MdoRunsError(Error, XWORK_ERROR_LIMIT,
            "interactive run active limit was reached");
        goto unlock_reserve;
    }
    if ( !MdoRunsMakeRoomLocked() ) {
        MdoRunsError(Error, XWORK_ERROR_LIMIT,
            "interactive run retention limit was reached");
        goto unlock_reserve;
    }
    if ( !MdoRunsGrowLocked() || !MdoRunsAssignIdLocked(Reserved.Id) ) {
        MdoRunsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot reserve interactive run state");
        goto unlock_reserve;
    }
    Entry = &g_MdoRuns.Entries[g_MdoRuns.Count++];
    memset(Entry, 0, sizeof(*Entry));
    Entry->Info = Reserved;
    Entry->Service = Service;
    Entry->Cancel = Cancel;
    Entry->Starting = true;
    StartCancel = xrtCancelRef(Cancel);
    if ( StartCancel == NULL ) {
        Entry->Cancel = NULL;
        MdoRunsRemoveLocked(g_MdoRuns.Count - 1u);
        MdoRunsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot retain interactive run cancellation state");
        goto unlock_reserve;
    }
    Cancel = NULL;
    ++g_MdoRuns.StartingCount;
    StartingOwned = true;
    Reserved = Entry->Info;
    (void)xrtMutexUnlock(g_MdoRuns.Lock);

    if ( Options->OnReserved != NULL &&
         !Options->OnReserved(Options->PreparedUserData, Reserved.Id, Error) ) {
        if (!Error || Error->eCode == XWORK_ERROR_NONE) MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "queued run reservation was rejected before session preparation");
        goto publish;
    }
    Deadline = Options->TimeoutMilliseconds != 0u ?
        MdoDeadlineAfterUs((uint64)Options->TimeoutMilliseconds *
            UINT64_C(1000)) : MDO_DEADLINE_NEVER;
    MdoSessionRuntimeOptionsInit(&RuntimeOptions);
    RuntimeOptions.PrepareNewTurn = !Options->Resume && !Options->GoalContinuation;
    RuntimeOptions.Cancel = StartCancel;
    RuntimeOptions.Deadline = Deadline;
    RuntimeOptions.ServiceExecutionId = Service.Execute ? Service.Id : NULL;
    RuntimeOptions.OnApproval = g_MdoRuns.Options.OnApproval;
    RuntimeOptions.ApprovalUserData = g_MdoRuns.Options.ApprovalUserData;
    RuntimeOptions.OnPermission = g_MdoRuns.Options.OnPermission;
    RuntimeOptions.PermissionUserData = g_MdoRuns.Options.PermissionUserData;
    RuntimeOptions.UseRunPermissionScope =
        g_MdoRuns.Options.UseRunPermissionScope;
    RuntimeOptions.OnHook = g_MdoRuns.Options.OnHook;
    RuntimeOptions.HookUserData = g_MdoRuns.Options.HookUserData;
    RuntimeOptions.OnEvent = g_MdoRuns.Options.OnEvent;
    RuntimeOptions.EventUserData = g_MdoRuns.Options.EventUserData;
    RuntimeOptions.OnAcquireModel = g_MdoRuns.Options.OnAcquireModel;
    RuntimeOptions.ModelUserData = g_MdoRuns.Options.ModelUserData;
    RuntimeOptions.OwnerUserData = g_MdoRuns.Options.OwnerUserData;
    RuntimeOptions.OnOwnerRetain = g_MdoRuns.Options.OnOwnerRetain;
    RuntimeOptions.OnOwnerRelease = g_MdoRuns.Options.OnOwnerRelease;
    if ( !Options->Resume ) {
        RuntimeOptions.ProfileModelId = Options->ProfileModelId;
        RuntimeOptions.ProfileReasoningEffort = Options->ProfileReasoningEffort;
        RuntimeOptions.ProfilePermissionProfile = Options->ProfilePermissionProfile;
    }
    Session = MdoSessionOpen(Options->ProjectId, Options->SessionId,
        &RuntimeOptions, Error);
    if ( Session == NULL ) goto publish;
    if(!MdoApplicationRunRoutePrepare(Options,Reserved.Id,Session,StartCancel,Deadline,&Route,Error))goto publish;
    Agent = MdoSessionAgentRef(Session);
    if ( Agent == NULL ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "managed session has no active Agent runtime");
        goto publish;
    }
    MdoGoalRecovery GoalRecovery = {0};
    if ( Options->Resume && !MdoApplicationRunRouteMember(Route) && !MdoRunsRecoveryTokenValid(Agent,
            Options, &GoalRecovery, Error) ) goto publish;
    if ( Options->Resume && Options->ProfileModelId != NULL ) {
        MdoAgentSessionInfo Profile = {0};
        Profile.Size = sizeof(Profile);
        /* The runtime reservation excludes another model edit between this
         * check and starting the recovered turn. */
        if ( MdoApplicationRunRouteMember(Route) ||
             !MdoAgentSessionGetInfo(Agent, &Profile) ||
             !Profile.ModelId || !Profile.ReasoningEffort || !Profile.PermissionProfile ||
             strcmp(Profile.ModelId, Options->ProfileModelId) != 0 ||
             strcmp(Profile.ReasoningEffort, Options->ProfileReasoningEffort) != 0 ||
             strcmp(Profile.PermissionProfile, Options->ProfilePermissionProfile) != 0 ) {
            MdoRunsError(Error, XWORK_ERROR_POLICY,
                "the session model profile changed before recovery");
            goto publish;
        }
    }
    if (Options->GoalContinuation && !Options->Resume) {
        bool RecoveryRequired = false;
        if (!MdoAgentSessionRecoveryRequired(Agent, &RecoveryRequired, Error)) goto publish;
        if (RecoveryRequired && !MdoGoalCloseReplacedTurn(Agent, Options->ProjectId,
                Options->SessionId, Reserved.Id, Error)) {
            MdoRunsError(Error, XWORK_ERROR_CONTEXT, "goal_recovery_required");
            goto publish;
        }
    }
    bool MarkGoalRound = false;
    if (!Options->MemberRoute &&
        !MdoGoalInstallTool(Agent, Options->ProjectId, Options->SessionId, Reserved.Id,
            Options->Prompt, Options->Origin == MDO_ORIGIN_USER && !Options->Resume,
            Options->GoalContinuation, &GoalRecovery, &MarkGoalRound, Error)) goto publish;
    if (GoalRecovery.Bind) Reserved.GoalContinuation = true;
    MdoAgentRunOptionsInit(&RunOptions);
    RunOptions.Prompt = Options->Prompt;
    RunOptions.UserMessage = Options->UserMessage;
    MdoApplicationMemberTurn* Member=MdoApplicationRunRouteMember(Route);
    if(Member){RunOptions.Prompt=MdoApplicationMemberTurnPrompt(Member);RunOptions.UserMessage=MdoApplicationMemberTurnUserMessage(Member);}
    RunOptions.Resume = Options->Resume;
    RunOptions.Cancel = StartCancel;
    RunOptions.Deadline = Deadline;
    RunOptions.ResumeOptions = Options->ResumeOptions;
    if (!Member) {
        if (!MdoTurnBegin(&Reserved, Agent, Options, Error)) goto publish;
        if ((Service.Id[0] || MdoServiceReservedRun(Reserved.Turn.Id)) &&
            strcmp(Service.Id,Reserved.Turn.Id)) {
            MdoRunsError(Error, XWORK_ERROR_POLICY, "service_turn_changed");
            goto publish;
        }
        RunOptions.Turn = &Reserved.Turn;
        RunOptions.SaveTurn = MdoTurnSave;
        RunOptions.DeferRejected = !Options->TimeoutMilliseconds && !RuntimeOptions.OnAcquireModel &&
            (Reserved.GoalContinuation || Options->Origin == MDO_ORIGIN_USER ||
             Options->Origin == MDO_ORIGIN_SERVICE || Options->TimerRecovery);
        RunOptions.RetryFromTimer = Options->TimerRecovery;
    }
    Run = MdoAgentRunCreate(Agent, &RunOptions, Error);
    if ( Run == NULL ) goto publish;
    memset(&AgentInfo, 0, sizeof(AgentInfo));
    AgentInfo.Size = sizeof(AgentInfo);
    if ( !MdoAgentRunGetInfo(Run, &AgentInfo) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot inspect the created interactive Agent run");
        goto publish;
    }
    Reserved.Turn.Limit = AgentInfo.TurnCallLimit;
    Reserved.Turn.TokenLimit = AgentInfo.TurnTokenLimit;
    ImageRunId = AgentInfo.Run.uRunId;
    if ( !MdoSessionAttachmentPendingSet(Session, ImageRunId,
            Options->AttachmentIds, Options->AttachmentCount,
            !Options->Resume && Options->AttachmentCount != 0u &&
                (Options->Prompt == NULL || Options->Prompt[0] == '\0'),
            Options->QueueItemId) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot register image references before starting the run");
        goto publish;
    }
    if (MarkGoalRound || Reserved.GoalContinuation)
        MdoSessionGoalMark(Session, ImageRunId, Reserved.Id, Reserved.GoalContinuation);
    if ( Options->OnPrepared != NULL &&
         !Options->OnPrepared(Options->PreparedUserData, Reserved.Id,
            ImageRunId) ) {
        MdoSessionAttachmentPendingClear(Session, ImageRunId);
        MdoRunsError(Error, XWORK_ERROR_IO,
            "cannot persist queue run identity before Agent Start");
        goto publish;
    }
    if ( MdoUpdateBlocked() || MdoUpdateInstalling() ) {
        MdoSessionAttachmentPendingClear(Session, ImageRunId);
        MdoRunsError(Error, XWORK_ERROR_CONTEXT, "application update required before starting work");
        goto publish;
    }
    if (GoalRecovery.Bind && !MdoGoalPrepareRecovery(&GoalRecovery, Options->ProjectId,
            Options->SessionId, Reserved.Id, ImageRunId)) {
        MdoSessionAttachmentPendingClear(Session, ImageRunId);
        MdoRunsError(Error, XWORK_ERROR_CONTEXT, "goal_admission_changed");
        goto publish;
    }
    if (!Member && !MdoTurnSave(Reserved.ProjectId, Reserved.SessionId, &Reserved.Turn)) {
        MdoSessionAttachmentPendingClear(Session, ImageRunId);
        MdoRunsError(Error, XWORK_ERROR_IO, "cannot persist the conversation turn checkpoint");
        goto publish;
    }
    if (!Member && (Options->Origin == MDO_ORIGIN_USER || Options->Origin == MDO_ORIGIN_SERVICE || Options->Resume || Options->GoalContinuation)) {
        /* Record ownership before the worker can persist or execute input.
         * The reservation serializes this write with an explicit Stop. */
        xrtMutexLock(g_MdoRuns.Lock);
        Index = MdoRunsFindLocked(Reserved.Id);
        if (Index != SIZE_MAX) {
            g_MdoRuns.Entries[Index].Info.GoalContinuation = Reserved.GoalContinuation;
            g_MdoRuns.Entries[Index].RestartTracked = true;
            if (!MdoRunsRestartWrite(&Reserved, g_MdoRuns.Entries[Index].Info.CancelRequested ?
                    MDO_RUN_RESTART_STOPPED : MDO_RUN_RESTART_ACTIVE)) xrtClearError();
        }
        xrtMutexUnlock(g_MdoRuns.Lock);
    }
    /* From this call onward a worker may have crossed the execution
     * boundary, including when Start itself reports failure. */
    MdoApplicationRunRouteCaptureChanges(Route,ImageRunId,Agent,RuntimeOptions.OnAcquireModel!=NULL);
    if ( MayHaveExecuted != NULL ) *MayHaveExecuted = true;
    Entered = true;
    if ( !MdoAgentRunStart(Run, Error) ) {
        MdoSessionAttachmentPendingClear(Session, ImageRunId);
        goto publish;
    }
    memset(&AgentInfo, 0, sizeof(AgentInfo));
    AgentInfo.Size = sizeof(AgentInfo);
    if ( !MdoAgentRunGetInfo(Run, &AgentInfo) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot inspect the started interactive Agent run");
        goto publish;
    }
    Ready = true;
    if(!Options->Resume && !Member && !Options->GoalContinuation)
        MdoSessionTitleStart(Session,Options->Prompt,Options->UserMessage);

publish:
    MdoAgentSessionRelease(Agent);
    Agent = NULL;
    if ( !xrtMutexLock(g_MdoRuns.Lock) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "cannot publish interactive run state");
        goto done;
    }
    Index = MdoRunsFindLocked(Reserved.Id);
    if ( Index == SIZE_MAX ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run reservation disappeared");
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
        goto done;
    }
    Entry = &g_MdoRuns.Entries[Index];
    Stopping = g_MdoRuns.Stopping;
    if ( Ready && Run != NULL && !Stopping ) {
        bool CancelRequested = Entry->Info.CancelRequested;
        Entry->Info.Turn = Reserved.Turn;
        Entry->Info.AgentRunId = AgentInfo.Run.uRunId;
        Entry->Info.ConfigRevision = AgentInfo.ConfigRevision;
        Entry->Info.ModelGeneration = AgentInfo.ModelGeneration;
        Entry->Info.ModuleGeneration = AgentInfo.ModuleGeneration;
        Entry->Info.SkillGeneration = AgentInfo.SkillGeneration;
        Entry->Info.MemoryGeneration = AgentInfo.MemoryGeneration;
        Entry->Info.CreatedMicroseconds = AgentInfo.Run.uCreatedUs;
        Entry->Info.StartedMicroseconds = AgentInfo.Run.uStartedUs;
        Entry->Info.EndedMicroseconds = AgentInfo.Run.uEndedUs;
        Entry->Info.StartedAt = MdoUtcUs();
        if ( Entry->Info.State != AgentInfo.Run.eState && g_MdoRuns.Observer != NULL )
            g_MdoRuns.Observer(g_MdoRuns.ObserverData);
        /* Even a very fast model may finish before Start returns. Its
         * terminal state becomes public only after the pump releases it. */
        Entry->Info.State = MdoRunsTerminal(AgentInfo.Run.eState) ?
            XWORK_RUN_RUNNING : AgentInfo.Run.eState;
        Entry->Info.Result = AgentInfo.Run.eResult;
        Entry->Info.Protocol = AgentInfo.Protocol;
        Entry->Info.Resume = AgentInfo.Run.bResume;
        Entry->Info.CancelRequested = CancelRequested;
        snprintf(Entry->Info.AgentId, sizeof(Entry->Info.AgentId), "%s",
            AgentInfo.AgentId != NULL ? AgentInfo.AgentId : "");
        snprintf(Entry->Info.ModelId, sizeof(Entry->Info.ModelId), "%s",
            AgentInfo.ModelId != NULL ? AgentInfo.ModelId : "");
        snprintf(Entry->Info.ReasoningEffort,
            sizeof(Entry->Info.ReasoningEffort), "%s",
            AgentInfo.ReasoningEffort != NULL ? AgentInfo.ReasoningEffort : "");
        Entry->Session = Session;
        Entry->Run = Run;
        Entry->Route = Route; Route = NULL;
        Entry->Starting = false;
        Session = NULL;
        Run = NULL;
        --g_MdoRuns.StartingCount;
        StartingOwned = false;
        ++g_MdoRuns.ActiveCount;
        if ( g_MdoRuns.RunsStarted != UINT64_MAX ) ++g_MdoRuns.RunsStarted;
        Reserved = Entry->Info;
        Published = true;
    } else {
        Cancel = Entry->Cancel;
        Entry->Cancel = NULL;
        MdoRunsRemoveLocked(Index);
        if ( Stopping )
            MdoRunsError(Error, XWORK_ERROR_CANCELLED,
                "interactive run manager stopped while starting the run");
    }
    if ( g_MdoRuns.Observer != NULL ) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
    (void)xrtCondBroadcast(g_MdoRuns.Changed);
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    if ( Published && Info != NULL ) {
        uint32 Size = Info->Size;
        *Info = Reserved;
        Info->Size = Size;
    }
done:
    if ( !Published ) {
        if ( Cancel == NULL && g_MdoRuns.Lock != NULL &&
             xrtMutexLock(g_MdoRuns.Lock) ) {
            Index = MdoRunsFindLocked(Reserved.Id);
            if ( Index != SIZE_MAX && g_MdoRuns.Entries[Index].Starting ) {
                Cancel = g_MdoRuns.Entries[Index].Cancel;
                g_MdoRuns.Entries[Index].Cancel = NULL;
                MdoRunsRemoveLocked(Index);
                if ( g_MdoRuns.Observer != NULL ) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
                (void)xrtCondBroadcast(g_MdoRuns.Changed);
            }
            (void)xrtMutexUnlock(g_MdoRuns.Lock);
        }
        if ( Cancel != NULL ) (void)xrtCancelRequest(Cancel);
        MdoAgentRunDestroy(Run);
        if(Route)MdoApplicationRunRouteFinish(Route,XWORK_RESULT_ERROR,NULL,Error,Entered);
        MdoSessionRelease(Session);
        MdoApplicationRunRouteRelease(Route);
        xrtCancelDestroy(Cancel);
    }
    xrtCancelDestroy(StartCancel);
    if ( StartingOwned ) {
        /* A failed start still owns its local run/session until destruction
         * completes. Keep shutdown and active admission fenced through that
         * cleanup, even after its unpublished registry entry is removed. */
        (void)xrtMutexLock(g_MdoRuns.Lock);
        --g_MdoRuns.StartingCount;
        if ( g_MdoRuns.Observer != NULL )
            g_MdoRuns.Observer(g_MdoRuns.ObserverData);
        (void)xrtCondBroadcast(g_MdoRuns.Changed);
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
    }
    return Published;

unlock_reserve:
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    goto done;
}

bool MdoRunStart(const MdoRunStartOptions* Options, MdoRunInfo* Info,
    xwork_error* Error)
{
    return MdoRunStartWithOutcome(Options, Info, Error, NULL);
}

bool MdoRunGetActive(cstr Project, cstr Session, MdoRunInfo* Info)
{
    if (!g_MdoRuns.Lock || !Info || Info->Size < sizeof(*Info) ||
        !xrtMutexLock(g_MdoRuns.Lock)) return false;
    bool Found = false;
    for (size_t i = g_MdoRuns.Count; i > 0; --i) {
        const MdoRunInfo* Candidate = &g_MdoRuns.Entries[i - 1].Info;
        if (!Candidate->Terminal && !strcmp(Candidate->ProjectId, Project) &&
            !strcmp(Candidate->SessionId, Session)) {
            *Info = *Candidate;
            Found = true;
            break;
        }
    }
    xrtMutexUnlock(g_MdoRuns.Lock);
    return Found;
}

MdoSession* MdoRunForkSource(cstr Project, cstr Session, uint64* Through)
{
    MdoSession* Source = NULL;
    uint64 First = 0u;
    if (!Through || !g_MdoRuns.Lock || !xrtMutexLock(g_MdoRuns.Lock)) return NULL;
    for (size_t i = g_MdoRuns.Count; i > 0; --i) {
        MdoRunEntry* Entry = &g_MdoRuns.Entries[i - 1];
        if (Entry->Info.Terminal || strcmp(Entry->Info.ProjectId, Project) ||
            strcmp(Entry->Info.SessionId, Session)) continue;
        if (!Entry->Starting && !Entry->Finishing && Entry->Info.Turn.EventFloor &&
            !MdoApplicationRunRouteMember(Entry->Route)) {
            Source = MdoSessionRef(Entry->Session);
            First = Entry->Info.Turn.EventFloor;
        }
        break;
    }
    xrtMutexUnlock(g_MdoRuns.Lock);
    if (!Source) return NULL;

    /* The start event is published after the model checkpoint. Do not infer
     * the boundary from streamed tokens, a tool result or a resume event. */
    xwork_error Error;
    MdoSessionEventInfo Start = {.Size = sizeof(Start)};
    MdoSessionEventSnapshot* Events = MdoSessionEventReplay(Project, Session, First - 1u, 1u, &Error);
    bool Found = Events && MdoSessionEventSnapshotAt(Events, 0u, &Start) &&
        Start.EventId == First && Start.Kind == XWORK_EVENT_AGENT_START &&
        !Start.AgentDepth && !Start.Source.Member[0] && Start.UserMessageSequence;
    if (Found) *Through = Start.UserMessageSequence - 1u;
    MdoSessionEventSnapshotRelease(Events);
    if (Found) return Source;
    MdoSessionRelease(Source);
    return NULL;
}

bool MdoRunSetNextModel(cstr RunId, cstr ModelId, cstr Reasoning, xwork_error* Error)
{
    MdoSession* Session = NULL;
    xworkErrorInit(Error);
    if (g_MdoRuns.Lock && xrtMutexLock(g_MdoRuns.Lock)) {
        size_t Index = MdoRunsFindLocked(RunId);
        if (Index != SIZE_MAX) {
            MdoRunEntry* Entry = &g_MdoRuns.Entries[Index];
            if (!Entry->Starting && !Entry->Finishing && !Entry->Info.Terminal &&
                !Entry->Info.CancelRequested && !MdoApplicationRunRouteMember(Entry->Route))
                Session = MdoSessionRef(Entry->Session);
        }
        xrtMutexUnlock(g_MdoRuns.Lock);
    }
    if (!Session) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT, "the selected run is no longer available for a live model change");
        return false;
    }
    bool Ok = MdoSessionSetLiveModel(Session, ModelId, Reasoning, Error);
    MdoSessionRelease(Session);
    return Ok;
}

static bool MdoRunRequestCancellation(const char* RunId, MdoRunInfo* Info,
    bool UserStop, xwork_error* Error)
{
    size_t Index;
    xcancel* Cancel = NULL;
    MdoRunInfo Value;
    xworkErrorInit(Error);
    if ( !MdoRunsIdValid(RunId, MDO_RUN_ID_CAPACITY) ||
         (Info != NULL && Info->Size < sizeof(*Info)) ) {
        MdoRunsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid interactive run cancellation request");
        return false;
    }
    if ( !g_MdoRuns.Initialized || g_MdoRuns.Lock == NULL ||
         !xrtMutexLock(g_MdoRuns.Lock) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run manager is unavailable");
        return false;
    }
    Index = MdoRunsFindLocked(RunId);
    if ( Index == SIZE_MAX ) {
        (void)xrtMutexUnlock(g_MdoRuns.Lock);
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run was not found");
        return false;
    }
    if ( !g_MdoRuns.Entries[Index].Info.Terminal &&
         !g_MdoRuns.Entries[Index].Info.CancelRequested &&
         !g_MdoRuns.Entries[Index].Finishing ) {
        MdoRunEntry* Entry = &g_MdoRuns.Entries[Index];
        MdoRunsRestartMark(&Entry->Info, MDO_RUN_RESTART_STOPPED);
        Entry->RestartOnCancel = false;
        Entry->Info.CancelRequested = true;
        Entry->Info.UserStopped = UserStop;
        Cancel = xrtCancelRef(g_MdoRuns.Entries[Index].Cancel);
        if ( g_MdoRuns.Observer != NULL ) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
    }
    Value = g_MdoRuns.Entries[Index].Info;
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    if ( Cancel != NULL ) {
        (void)xrtCancelRequest(Cancel);
        xrtCancelDestroy(Cancel);
    }
    if ( Info != NULL ) {
        uint32 Size = Info->Size;
        *Info = Value;
        Info->Size = Size;
    }
    return true;
}

/* Recheck administrative changes against each admitted grant. A disk read
 * failure on a different key must not cancel an unrelated run. Session
 * consent is independently checked before every send and tool execution. */
void MdoServiceRecheckRuns(cstr App)
{
    struct Candidate { char Run[MDO_RUN_ID_CAPACITY], KeyId[33]; uint64 Policy; } Items[MDO_RUN_ACTIVE_MAX];
    size_t Count=0;
    if (!g_MdoRuns.Initialized || !g_MdoRuns.Lock || !xrtMutexLock(g_MdoRuns.Lock)) return;
    for (size_t i=0; i<g_MdoRuns.Count && Count<MDO_RUN_ACTIVE_MAX; ++i) {
        MdoRunEntry* E=&g_MdoRuns.Entries[i];
        if (E->Info.Terminal || E->Info.CancelRequested || !E->Service.Id[0] ||
            strcmp(E->Service.Application,App)) continue;
        memcpy(Items[Count].Run,E->Info.Id,sizeof(Items[Count].Run));
        memcpy(Items[Count].KeyId,E->Service.KeyId,33);
        Items[Count].Policy=E->Service.Policy;
        ++Count;
    }
    xrtMutexUnlock(g_MdoRuns.Lock);
    for (size_t i=0; i<Count; ++i) {
        xwork_error Error={0};
        MdoServicePrincipal Principal={0};
        if (!MdoServiceGrant(App,Items[i].KeyId,Items[i].Policy,false,&Principal))
            (void)MdoRunRequestCancellation(Items[i].Run,NULL,true,&Error);
    }
}

bool MdoRunCancel(const char* RunId, MdoRunInfo* Info, xwork_error* Error)
{
    return MdoRunRequestCancellation(RunId, Info, false, Error);
}

bool MdoRunStop(const char* RunId, MdoRunInfo* Info, xwork_error* Error)
{
    return MdoRunRequestCancellation(RunId, Info, true, Error);
}

bool MdoRunRequestContinue(cstr RunId, MdoRunInfo* Info, xwork_error* Error)
{
    xworkErrorInit(Error);
    if (!g_MdoRuns.Lock || !MdoRunsIdValid(RunId, MDO_RUN_ID_CAPACITY) ||
        !Info || Info->Size < sizeof(*Info)) return false;
    xrtMutexLock(g_MdoRuns.Lock);
    size_t Index = MdoRunsFindLocked(RunId);
    bool Ok = false;
    if (Index == SIZE_MAX) {
        MdoRunsError(Error, XWORK_ERROR_INVALID_ARGUMENT, "The stopped run was not found");
    } else {
        MdoRunInfo* Run = &g_MdoRuns.Entries[Index].Info;
        MdoRunRestartState State;
        char Saved[MDO_RUN_ID_CAPACITY];
        if (!Run->UserStopped || Run->GoalContinuation || (Run->RecoveryKnown && !Run->RecoveryRequired)) {
            MdoRunsError(Error, XWORK_ERROR_CONTEXT, "There is no stopped turn to continue");
        } else if (!MdoRunsRestartReadFile(Run->ProjectId, Run->SessionId, false, Saved, &State)) {
            MdoRunsError(Error, XWORK_ERROR_IO, "Cannot read the stopped turn");
        } else if (strcmp(Saved, RunId) || (State != MDO_RUN_RESTART_STOPPED && State != MDO_RUN_RESTART_CONTINUE)) {
            MdoRunsError(Error, XWORK_ERROR_CONTEXT, "The stopped turn has changed");
        } else if (State == MDO_RUN_RESTART_STOPPED && !MdoRunsRestartWrite(Run, MDO_RUN_RESTART_CONTINUE)) {
            MdoRunsError(Error, XWORK_ERROR_IO, "Cannot save the continuation request");
        } else {
            if (!Run->ContinuePending) {
                Run->ContinuePending = true;
                Run->ContinueBlocked = false;
                ++Run->ContinueRevision;
            }
            uint32 Size = Info->Size;
            *Info = *Run;
            Info->Size = Size;
            Ok = true;
            if (g_MdoRuns.Observer) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
        }
    }
    xrtMutexUnlock(g_MdoRuns.Lock);
    return Ok;
}

void MdoRunFinishContinue(cstr Project, cstr Session, cstr RunId, bool Blocked)
{
    if (!g_MdoRuns.Lock) return;
    xrtMutexLock(g_MdoRuns.Lock);
    char Saved[MDO_RUN_ID_CAPACITY];
    if (MdoRunContinuePending(Project, Session, Saved) && !strcmp(Saved, RunId)) {
        if (Blocked) {
            MdoRunInfo Stopped = {0};
            snprintf(Stopped.ProjectId, sizeof(Stopped.ProjectId), "%s", Project);
            snprintf(Stopped.SessionId, sizeof(Stopped.SessionId), "%s", Session);
            snprintf(Stopped.Id, sizeof(Stopped.Id), "%s", RunId);
            if (!MdoRunsRestartWrite(&Stopped, MDO_RUN_RESTART_STOPPED)) {
                xrtMutexUnlock(g_MdoRuns.Lock);
                return;
            }
        } else MdoRunsRestartClear(Project, Session, RunId);
    }
    size_t Index = MdoRunsFindLocked(RunId);
    if (Index != SIZE_MAX) {
        g_MdoRuns.Entries[Index].Info.ContinuePending = false;
        g_MdoRuns.Entries[Index].Info.ContinueBlocked = Blocked;
        ++g_MdoRuns.Entries[Index].Info.ContinueRevision;
    }
    if (g_MdoRuns.Observer) g_MdoRuns.Observer(g_MdoRuns.ObserverData);
    xrtMutexUnlock(g_MdoRuns.Lock);
}

bool MdoRunManagerGetStatus(MdoRunManagerStatus* Status)
{
    uint32 Size;
    if ( !g_MdoRuns.Initialized || Status == NULL ||
         Status->Size < sizeof(*Status) || g_MdoRuns.Lock == NULL ||
         !xrtMutexLock(g_MdoRuns.Lock) ) return false;
    Size = Status->Size;
    memset(Status, 0, sizeof(*Status));
    Status->Size = Size;
    Status->Automatic = g_MdoRuns.Options.Automatic;
    Status->Stopping = g_MdoRuns.Stopping;
    Status->PollMilliseconds = g_MdoRuns.Options.PollMilliseconds;
    Status->ActiveRuns = g_MdoRuns.ActiveCount;
    Status->StartingRuns = g_MdoRuns.StartingCount;
    Status->RetainedRuns = g_MdoRuns.Count;
    Status->MaxActive = g_MdoRuns.Options.MaxActive;
    Status->MaxRetained = g_MdoRuns.Options.MaxRetained;
    Status->RunsStarted = g_MdoRuns.RunsStarted;
    Status->RunsCompleted = g_MdoRuns.RunsCompleted;
    Status->RunsFailed = g_MdoRuns.RunsFailed;
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    return true;
}

MdoRunSnapshot* MdoRunSnapshotCreate(xwork_error* Error)
{
    MdoRunSnapshot* Snapshot = NULL;
    size_t i;
    xworkErrorInit(Error);
    if ( !g_MdoRuns.Initialized || g_MdoRuns.Lock == NULL ||
         !xrtMutexLock(g_MdoRuns.Lock) ) {
        MdoRunsError(Error, XWORK_ERROR_CONTEXT,
            "interactive run manager is unavailable");
        return NULL;
    }
    Snapshot = (MdoRunSnapshot*)xrtCalloc(1u, sizeof(*Snapshot));
    if ( Snapshot == NULL ) goto memory;
    xrtAtomic32Init(&Snapshot->Refs, 1u);
    if ( g_MdoRuns.Count != 0u ) {
        Snapshot->Items = (MdoRunSnapshotItem*)xrtCalloc(g_MdoRuns.Count,
            sizeof(*Snapshot->Items));
        if ( Snapshot->Items == NULL ) goto memory;
    }
    Snapshot->Count = g_MdoRuns.Count;
    for ( i = 0u; i < Snapshot->Count; ++i ) {
        Snapshot->Items[i].Info = g_MdoRuns.Entries[i].Info;
        if ( g_MdoRuns.Entries[i].FinalText != NULL ) {
            Snapshot->Items[i].FinalText =
                xrtStrDup(g_MdoRuns.Entries[i].FinalText);
            if ( Snapshot->Items[i].FinalText == NULL ) goto memory;
        }
    }
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    return Snapshot;
memory:
    (void)xrtMutexUnlock(g_MdoRuns.Lock);
    MdoRunSnapshotRelease(Snapshot);
    MdoRunsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
        "cannot allocate interactive run snapshot");
    return NULL;
}

MdoRunSnapshot* MdoRunSnapshotRef(MdoRunSnapshot* Snapshot)
{
    uint32 Refs;
    if ( Snapshot == NULL ) return NULL;
    Refs = xrtAtomic32Load(&Snapshot->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 Expected = Refs;
        if ( Refs == 0u || Refs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&Snapshot->Refs, &Expected, Refs + 1u,
                XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) ) return Snapshot;
        Refs = Expected;
    }
}

void MdoRunSnapshotRelease(MdoRunSnapshot* Snapshot)
{
    uint32 Previous;
    size_t i;
    if ( Snapshot == NULL ) return;
    Previous = xrtAtomic32FetchSub(&Snapshot->Refs, 1u, XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    for ( i = 0u; i < Snapshot->Count; ++i )
        xrtFree(Snapshot->Items[i].FinalText);
    xrtFree(Snapshot->Items);
    memset(Snapshot, 0, sizeof(*Snapshot));
    xrtFree(Snapshot);
}

size_t MdoRunSnapshotCount(const MdoRunSnapshot* Snapshot)
{
    return Snapshot != NULL ? Snapshot->Count : 0u;
}

bool MdoRunSnapshotAt(const MdoRunSnapshot* Snapshot, size_t Index,
    MdoRunInfo* Info)
{
    uint32 Size;
    if ( Snapshot == NULL || Index >= Snapshot->Count || Info == NULL ||
         Info->Size < sizeof(*Info) ) return false;
    Size = Info->Size;
    *Info = Snapshot->Items[Index].Info;
    Info->Size = Size;
    return true;
}

bool MdoRunSnapshotFind(const MdoRunSnapshot* Snapshot, const char* RunId,
    MdoRunInfo* Info)
{
    size_t i;
    if ( Snapshot == NULL || RunId == NULL ) return false;
    for ( i = 0u; i < Snapshot->Count; ++i ) {
        if ( strcmp(Snapshot->Items[i].Info.Id, RunId) == 0 )
            return MdoRunSnapshotAt(Snapshot, i, Info);
    }
    return false;
}

bool MdoRunSnapshotResultAt(const MdoRunSnapshot* Snapshot, size_t Index,
    const char** Text, size_t* Size)
{
    if ( Snapshot == NULL || Index >= Snapshot->Count || Text == NULL ||
         Size == NULL ) return false;
    *Text = Snapshot->Items[Index].FinalText;
    *Size = Snapshot->Items[Index].Info.FinalTextBytes;
    return true;
}

bool MdoRunSnapshotResult(const MdoRunSnapshot* Snapshot, const char* RunId,
    const char** Text, size_t* Size)
{
    size_t i;
    if ( Snapshot == NULL || RunId == NULL ) return false;
    for ( i = 0u; i < Snapshot->Count; ++i ) {
        if ( strcmp(Snapshot->Items[i].Info.Id, RunId) == 0 )
            return MdoRunSnapshotResultAt(Snapshot, i, Text, Size);
    }
    return false;
}

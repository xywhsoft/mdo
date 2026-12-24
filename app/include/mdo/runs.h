#ifndef MDO_RUNS_H
#define MDO_RUNS_H

#include <xsbase.h>
#include <xwork.h>

#include "models.h"
#include "sessions.h"

#include "turn.h"
#define MDO_RUN_FINAL_TEXT_LIMIT (64u * 1024u)

typedef struct MdoRunSnapshot MdoRunSnapshot;

typedef struct MdoRunManagerOptions {
    uint32 Size;
    bool Automatic;
    uint32 PollMilliseconds;
    size_t MaxActive;
    size_t MaxRetained;
    xwork_approval_fn OnApproval;
    void* ApprovalUserData;
    xwork_permission_fn OnPermission;
    void* PermissionUserData;
    bool UseRunPermissionScope;
    xwork_hook_fn OnHook;
    void* HookUserData;
    xwork_event_fn OnEvent;
    void* EventUserData;
    xwork_model_complete_fn OnModelComplete;
    void* ModelUserData;
    /* When supplied, the manager pins this aggregate for its full lifetime;
     * each open managed session takes an additional temporary reference. */
    void* OwnerUserData;
    xwork_agent_owner_retain_fn OnOwnerRetain;
    xwork_agent_owner_release_fn OnOwnerRelease;
} MdoRunManagerOptions;

typedef struct MdoRunStartOptions {
    uint32 Size;
    const char* ProjectId;
    const char* SessionId;
    const char* Prompt; /* required unless Resume is true. */
    const xllm_message* UserMessage; /* borrowed through run creation */
    const char (*AttachmentIds)[33]; /* session-local IDs, borrowed */
    size_t AttachmentCount; /* zero for text-only and resume */
    uint32 TimeoutMilliseconds; /* zero means no run deadline. */
    bool Resume;
    /* Opaque recovery view token accepted by the user. Recomputed against
     * the exact Agent instance immediately before the resume starts. */
    const char* RecoveryToken;
    /* Optional client correlation for one resume submission; read-only
     * confirmation uses it, without automatically replaying the run. */
    const char* ClientResumeId;
    const xwork_resume_options* ResumeOptions;
    /* Complete queue-bound profile, borrowed until start returns. During
     * recovery these optional values assert the already-saved profile. */
    const char* ProfileModelId;
    const char* ProfileReasoningEffort;
    const char* ProfilePermissionProfile;
    /* A queued start records both IDs before Agent Start. The callback is
     * synchronous and its context is borrowed only until this call returns. */
    const char* QueueItemId;
    bool (*OnPrepared)(void* UserData, const char* RunId,
        uint64 AgentRunId);
    void* PreparedUserData;
    uint32 Origin; /* Host provenance; unrelated to the selected runtime role. */
    const xvalue* MemberRoute; /* Native adapter: explicit owned-member recovery. */
    /* Publish the cancellable native identity before opening/preparing a
     * session. A false return fences a cancelled queue submission. */
    bool (*OnReserved)(void* UserData, const char* RunId, xwork_error* Error);
    bool AutomaticRecovery; /* Background recovery must not undo a user stop. */
    cstr ExpectedAttempt; /* compare after acquiring the session reservation */
    bool TimerRecovery;
    bool GoalContinuation; /* Internal only. Preserve any interrupted turn. */
} MdoRunStartOptions;

typedef struct MdoRunInfo {
    uint32 Size;
    uint64 AgentRunId;
    uint64 ConfigRevision;
    uint64 ModelGeneration;
    uint64 ModuleGeneration;
    uint64 SkillGeneration;
    uint64 MemoryGeneration;
    int64 CreatedAt;
    int64 StartedAt;
    int64 EndedAt;
    uint64 CreatedMicroseconds;
    uint64 StartedMicroseconds;
    uint64 EndedMicroseconds;
    uint64 AgentTurns;
    uint64 ModelCalls;
    uint64 ToolCalls;
    uint64 Compactions;
    size_t FinalTextBytes;
    xwork_run_state State;
    xwork_result Result;
    xwork_error_code ErrorCode;
    MdoModelProtocol Protocol;
    /* Terminal state is published after releasing this run's live session,
     * so a caller can immediately start another turn in the same session. */
    bool Terminal;
    bool CancelRequested;
    bool Resume;
    bool GoalContinuation;
    bool FinalTextAvailable;
    bool FinalTextTruncated;
    char Id[MDO_RUN_ID_CAPACITY];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char AgentId[MDO_SESSION_IDENTITY_CAPACITY];
    char ModelId[MDO_SESSION_IDENTITY_CAPACITY];
    char ReasoningEffort[MDO_SESSION_REASONING_CAPACITY];
    char ClientResumeId[33];
    MdoAgentStorageWait StorageWait;
    /* Captured from the durable Agent tail before releasing the runtime. */
    bool RecoveryKnown;
    bool RecoveryRequired;
    bool Finishing;
    bool UserStopped;
    bool ContinuePending;
    bool ContinueBlocked;
    uint32 ContinueRevision;
    const char* ModelWait;
    MdoTurnRecovery Turn;
} MdoRunInfo;

/* Preserve lifecycle State for cancellation and admission. Both the session
 * and its goal display the same live activity while the run owns the turn. */
static inline const char* MdoRunActivity(const MdoRunInfo* Info)
{
    if (Info->Terminal) return NULL;
    if (Info->CancelRequested) return "stopping";
    if (Info->Finishing) return "finishing";
    if (Info->StorageWait == MDO_AGENT_STORAGE_FULL) return "waiting_disk_full";
    if (Info->StorageWait == MDO_AGENT_STORAGE_IO) return "waiting_storage";
    if (Info->ModelWait) return Info->ModelWait;
    return Info->State == XWORK_RUN_RUNNING ? "running" : "starting";
}

typedef struct MdoRunManagerStatus {
    uint32 Size;
    bool Automatic;
    bool Stopping;
    uint32 PollMilliseconds;
    size_t ActiveRuns;
    size_t StartingRuns;
    size_t RetainedRuns;
    size_t MaxActive;
    size_t MaxRetained;
    uint64 RunsStarted;
    uint64 RunsCompleted;
    uint64 RunsFailed;
} MdoRunManagerStatus;

void MdoRunManagerOptionsInit(MdoRunManagerOptions* Options);
void MdoRunStartOptionsInit(MdoRunStartOptions* Options);
bool MdoRunManagerInit(xwork_runtime* Runtime,
    const MdoRunManagerOptions* Options, xwork_error* Error);
void MdoRunManagerUnit(void);
bool MdoRunManagerPump(size_t* Completed, xwork_error* Error);
bool MdoRunManagerGetStatus(MdoRunManagerStatus* Status);
bool MdoRunManagerSuspendForUpdate(bool* Starting);

bool MdoRunStart(const MdoRunStartOptions* Options, MdoRunInfo* Info,
    xwork_error* Error);
/* An empty ID means there is no saved interactive execution. */
bool MdoRunRestartRead(cstr Project, cstr Session,
    char Id[MDO_RUN_ID_CAPACITY], bool* Stopped, bool* Shutdown);
/* Distinguish an unreadable restart record from absence of any work. */
bool MdoRunReadIntent(cstr Project, cstr Session, char Id[MDO_RUN_ID_CAPACITY],
    bool* Stopped, bool* Continue, bool* Update);
bool MdoRunUpdateRestartPending(cstr Project, cstr Session);
bool MdoRunContinuePending(cstr Project, cstr Session, char Id[MDO_RUN_ID_CAPACITY]);
bool MdoRunRequestContinue(cstr RunId, MdoRunInfo* Info, xwork_error* Error);
void MdoRunFinishContinue(cstr Project, cstr Session, cstr RunId, bool Blocked);
/* MayHaveExecuted is set before entering Agent Start. A false result with
 * this flag clear is safe to retry; a set flag requires run review. */
bool MdoRunStartWithOutcome(const MdoRunStartOptions* Options,
    MdoRunInfo* Info, xwork_error* Error, bool* MayHaveExecuted);
/* Cancellation is idempotent. A retained terminal run is returned unchanged. */
bool MdoRunCancel(const char* RunId, MdoRunInfo* Info,
    xwork_error* Error);
bool MdoRunStop(const char* RunId, MdoRunInfo* Info, xwork_error* Error);
bool MdoRunGetInfo(const char* RunId,MdoRunInfo* Info);
bool MdoRunGetActive(cstr Project, cstr Session, MdoRunInfo* Info);
/* Pins only an admitted root run. The returned sequence excludes its entire
 * logical turn, including earlier attempts of a resumed turn. */
MdoSession* MdoRunForkSource(cstr Project, cstr Session, uint64* Through);
bool MdoRunSetNextModel(cstr RunId, cstr ModelId, cstr Reasoning, xwork_error* Error);

MdoRunSnapshot* MdoRunSnapshotCreate(xwork_error* Error);
MdoRunSnapshot* MdoRunSnapshotRef(MdoRunSnapshot* Snapshot);
void MdoRunSnapshotRelease(MdoRunSnapshot* Snapshot);
size_t MdoRunSnapshotCount(const MdoRunSnapshot* Snapshot);
bool MdoRunSnapshotAt(const MdoRunSnapshot* Snapshot, size_t Index,
    MdoRunInfo* Info);
bool MdoRunSnapshotFind(const MdoRunSnapshot* Snapshot, const char* RunId,
    MdoRunInfo* Info);
/* Text is borrowed from Snapshot and remains valid until its final release. */
bool MdoRunSnapshotResultAt(const MdoRunSnapshot* Snapshot, size_t Index,
    const char** Text, size_t* Size);
bool MdoRunSnapshotResult(const MdoRunSnapshot* Snapshot, const char* RunId,
    const char** Text, size_t* Size);

/* Observer runs under the manager lock; enqueue only, never reenter. */
void MdoRunObserve(void (*Changed)(void*), void* Data);

#endif

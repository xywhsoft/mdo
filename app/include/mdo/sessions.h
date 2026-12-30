#ifndef MDO_SESSIONS_H
#define MDO_SESSIONS_H

#include <xsbase.h>
#include <xwork.h>

#include "agents.h"
/* True only for the managed, idempotent durable display sink. */
bool MdoSessionEventSinkRetrySafe(xwork_event_fn Sink);

/* Components of the same local preflight estimate, never billed usage. */
typedef struct MdoModelInputEstimate {
    uint64 System, User, Assistant, Results, Tools;
    uint64 ToolCount, McpCount;
    char ToolHash[17], SystemHash[17], McpHash[17], ToolChange[16];
    bool GoalPresent, GoalBound;
} MdoModelInputEstimate;
/* Only local identifiers, enumerated tags and pre-admission balances. */
typedef struct MdoRetryTrace {
    uint64 StartedMs; /* match a live attempt, never used as a stored identifier */
    uint32 OrdinaryLeft, StreamLeft, StreamUsed;
    bool HasStreamUsed;
    char LocalId[33], Code[40], Type[40], Decision[32];
} MdoRetryTrace;
const char* MdoSessionFailureTag(const char* Tag);
bool MdoSessionEventBridgeMeasured(void* Data, const xwork_event* Event,
    const MdoModelInputEstimate* Estimate, const MdoRetryTrace* Retry);

/* A process receipt is JSON embedded in a JSONL string. Allow for a
 * second escaping pass without enlarging ordinary streamed text. */
#define MDO_PROCESS_RECEIPT_BYTES (144u * 1024u)
#define MDO_SESSION_EVENT_MAX_BYTES (2u * MDO_PROCESS_RECEIPT_BYTES + 32u * 1024u)
bool MdoSessionIsProcessReceipt(xwork_event_kind Kind, const char* ToolName);

#define MDO_SESSION_ID_CAPACITY 33u
#define MDO_PROJECT_ID_CAPACITY 65u
#define MDO_SESSION_TITLE_CAPACITY 257u
#define MDO_SESSION_IDENTITY_CAPACITY 129u
#define MDO_SESSION_REASONING_CAPACITY 33u
#define MDO_SESSION_WORKSPACE_CAPACITY 2049u
#define MDO_SESSION_PATH_CAPACITY 256u
/* Serialized input records share the portable session file budget. */
#define MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES (32u * 1024u * 1024u)
#define MDO_SESSION_MEMBER_HISTORY_ERROR \
    "This conversation contains persistent member contexts. Editing, retrying, clearing or forking only one ledger is unsafe; continue with a new message or create a new conversation."

typedef struct MdoSession MdoSession;
typedef struct MdoSessionCatalog MdoSessionCatalog;
typedef struct MdoSessionEventSnapshot MdoSessionEventSnapshot;
#define MDO_SESSION_RUNTIME_BUSY_ERROR "session already has an active runtime"
#define MDO_SESSION_RUNTIME_CLAIMED_ERROR "session changed or acquired another runtime while opening"
typedef struct MdoSessionEventSource {
    char Namespace[129],Member[65],Agent[129];
} MdoSessionEventSource;
typedef struct MdoSessionEventSink {
    xwork_event_fn OnEvent;
    void* UserData;
    xwork_agent_owner_retain_fn Retain;
    xwork_agent_owner_release_fn Release;
} MdoSessionEventSink;

typedef enum MdoSessionStatus {
    MDO_SESSION_ACTIVE = 1,
    MDO_SESSION_ARCHIVED,
    MDO_SESSION_TRASH
} MdoSessionStatus;

#define MDO_SESSION_STATUS_ACTIVE_FLAG (1u << 0)
#define MDO_SESSION_STATUS_ARCHIVED_FLAG (1u << 1)
#define MDO_SESSION_STATUS_TRASH_FLAG (1u << 2)
#define MDO_SESSION_STATUS_ALL_FLAGS \
    (MDO_SESSION_STATUS_ACTIVE_FLAG | MDO_SESSION_STATUS_ARCHIVED_FLAG | \
     MDO_SESSION_STATUS_TRASH_FLAG)

typedef struct MdoSessionCreateOptions {
    uint32 Size;
    const char* ProjectId;       /* required portable identifier. */
    const char* Title;           /* NULL selects "New session". */
    MdoAgentSessionOptions Agent;
    const char* RequestedId;     /* NULL generates an ID; otherwise reserved. */
    bool AutoTitle;              /* Explicit opt-in; existing/custom titles stay manual. */
    bool SkipGitBaseline;        /* Service-only opt-out for new conversation sessions. */
} MdoSessionCreateOptions;

/* Open-time callbacks are intentionally separate from durable identity.
 * Agent/model/workspace selection is restored from meta.json. */
typedef struct MdoSessionRuntimeOptions {
    uint32 Size;
    xcancel* Cancel;
    uint64 Deadline;
    xwork_approval_fn OnApproval;
    void* ApprovalUserData;
    xwork_permission_fn OnPermission;
    void* PermissionUserData;
    const char* ServiceExecutionId; /* Only from an admitted, executable service job. */
    bool UseRunPermissionScope;
    xwork_hook_fn OnHook;
    void* HookUserData;
    xwork_event_fn OnEvent;
    void* EventUserData;
    xwork_model_acquire_fn OnAcquireModel;
    void* ModelUserData;
    void* OwnerUserData;
    xwork_agent_owner_retain_fn OnOwnerRetain;
    xwork_agent_owner_release_fn OnOwnerRelease;
    /* Queue-bound profile. Model/reasoning apply under the exclusive runtime
     * reservation. Permission is retained for queue storage compatibility;
     * execution always uses the latest session permission. */
    const char* ProfileModelId;
    const char* ProfileReasoningEffort;
    const char* ProfilePermissionProfile;
    /* A new user message closes an interrupted response under the exclusive
     * runtime reservation. Resume/inspection leave it available for retry. */
    bool PrepareNewTurn;
} MdoSessionRuntimeOptions;

typedef struct MdoSessionForkOptions {
    uint32 Size;
    const char* Title;           /* NULL inherits the source title. */
    uint64 ThroughSequence;      /* UINT64_MAX selects the retained tail. */
    MdoSessionRuntimeOptions Runtime;
    const char* RequestedId;     /* NULL generates an ID; never overwrite one. */
} MdoSessionForkOptions;

typedef enum MdoSessionOutcome {
    MDO_SESSION_OUTCOME_NONE = 0,
    MDO_SESSION_OUTCOME_SUCCEEDED = 1,
    MDO_SESSION_OUTCOME_FAILED = 2,
    MDO_SESSION_OUTCOME_CANCELLED = 3,
    MDO_SESSION_OUTCOME_KEEP = 4 /* Record a message without changing the result. */
} MdoSessionOutcome;

typedef struct MdoSessionInfo {
    uint32 Size;
    uint64 Revision;
    int64 CreatedAt;
    int64 UpdatedAt;
    bool Pinned;
    bool RuntimeOpen;            /* transient; never persisted to meta.json. */
    MdoSessionStatus Status;
    MdoSessionStatus PreviousStatus;
    MdoModelProtocol Protocol;
    uint32 MaxOutputTokens;
    uint64 ConfigRevision;
    uint64 ModelGeneration;
    uint64 ModuleGeneration;
    uint64 SkillGeneration;
    uint64 ForkedThroughSequence;
    char Id[MDO_SESSION_ID_CAPACITY];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char ParentSessionId[MDO_SESSION_ID_CAPACITY];
    char Title[MDO_SESSION_TITLE_CAPACITY];
    char AgentId[MDO_SESSION_IDENTITY_CAPACITY];
    char ModelId[MDO_SESSION_IDENTITY_CAPACITY];
    char ReasoningEffort[MDO_SESSION_REASONING_CAPACITY];
    char PermissionProfile[MDO_SESSION_REASONING_CAPACITY];
    char WorkspaceRoot[MDO_SESSION_WORKSPACE_CAPACITY];
    int64 LastActivatedAt;       /* user navigation, independent of metadata edits. */
    uint32 TitleState;           /* 0 manual/legacy, 1 waiting, 2 pending, 3 model, 4 fallback. */
    int64 LastMessageAt;         /* User submissions and completed root replies only. */
    int64 LastRunAt;
    MdoSessionOutcome LastRunOutcome;
    uint64 AccessEpoch; /* changes on trash and clear, retained across restore */
} MdoSessionInfo;

typedef struct MdoSessionDiagnostic {
    uint32 Size;
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Message[256];
} MdoSessionDiagnostic;

typedef struct MdoSessionQuery {
    uint32 Size;
    const char* ProjectId;       /* NULL searches every project. */
    const char* Text;            /* NULL/empty matches every session. */
    uint32 StatusFlags;          /* zero selects all states. */
    bool PinnedOnly;
    size_t Limit;                /* zero selects the bounded default. */
} MdoSessionQuery;

/* UI journal event outside xwork's live callback vocabulary. */
#define MDO_SESSION_EVENT_HISTORY_TRUNCATED \
    ((xwork_event_kind)(XWORK_EVENT_RECOVERY_RESOLVED + 1))

/* Borrowed string views returned by an owned event snapshot. */
typedef struct MdoModelFailureInfo {
    bool Present, Delivered;
    char RequestId[160], Phase[32], TransportError[32], Progress[16], Reason[32];
    int32 TransportStatus, SystemError;
    uint32 ResponseStatus;
    uint64 DurationMs, TimeoutMs, LastProgressMs;
    MdoRetryTrace Retry;
} MdoModelFailureInfo;

bool MdoSessionWriteModelFailure(xvalue* Object, const MdoModelFailureInfo* Failure);

typedef struct MdoSessionEventInfo {
    uint32 Size;
    uint32 SchemaVersion;
    uint64 EventId;
    /* Read projection only: last original delta represented by this event.
     * Zero in journal records and ordinary event replay. */
    uint64 AggregateEndId;
    uint64 SourceEventId;
    int64 OccurredAt;
    xwork_event_kind Kind;
    uint64 AgentTurn;
    uint64 UserMessageSequence;
    uint32 AgentDepth;
    uint64 AgentId;
    uint64 RunId;
    char QueueItemId[33]; /* Present only on a queue-bound main Agent start. */
    bool GoalContinuation; /* A host-created continuation, for presentation. */
    char GoalHostRunId[49]; /* Durable receipt for goal-bound root execution. */
    uint64 TaskId;
    uint64 ArtifactId;
    uint64 ParentRunId;
    uint64 DelegationId;
    uint64 ParentAgentTurn;
    xwork_tool_effects Effects;
    uint32 TaskState;
    uint64 TaskRevision;
    uint64 InputTokens;
    uint64 OutputTokens;
    uint64 TotalTokens;
    bool Success;
    bool EffectApplied;
    bool TextTruncated;
    const char* Text;
    const char* ToolName;
    const char* ToolCallId;
    const char* ArtifactPath;
    const char* Model;
    const char* ModelId;
    uint64 ContextWindowTokens;
    bool ContextAvailable;
    bool ContextExact;
    uint64 ContextFillTokens;
    uint64 ContextGrowthTokens;
    uint64 ContextInputTokens;
    uint64 ContextInputBudgetTokens;
    uint64 ContextCompactThresholdTokens;
    /* Optional compaction breakdown. All three counts are local estimates. */
    uint64 ContextActiveTokens, ContextToolTokens, ContextSummaryTokens;
    char ContextBasis[24];
    /* Model-facing failure, including context summarization. Empty for
     * unrelated Agent errors and older records. */
    char ModelErrorKind[48];
    MdoModelFailureInfo ModelFailure;
    uint32 ModelHttpStatus;
    char ModelRequestId[129];
    char ModelFinishReason[129];
    uint32 ModelToolCallCount;
    uint32 ModelAttempts;
    char ModelWaitKind[48];
    uint32 ModelRetryAfterMs; /* zero: the scheduled attempt has started */
    MdoSessionEventSource Source; /* Actual persistent member, empty for ordinary runs. */
    uint64 ModelFirstByteMs, ModelFirstTokenMs, ModelRequestDurationMs;
    /* Completed stream records replace only transient previews in this range. */
    uint64 StreamFirstId, StreamThroughId;
    bool StreamVolatile;
    uint64 ModelRequestBytes;
    uint32 UsageReported;
    uint64 CachedInputTokens, CacheWriteTokens, ReasoningTokens;
    MdoModelInputEstimate InputEstimate;
    bool HasModelUsage;
} MdoSessionEventInfo;

/* Product bootstrap (or an embedder) initializes MdoProjectLifecycle before
 * this manager. Session handles and callback owners pin a shared project lease. */
bool MdoSessionManagerInit(xwork_runtime* Runtime);
void MdoSessionManagerUnit(void);
/* Service owner timer only. True requests another bounded batch. */
bool MdoSessionCollectProcessOutputs(uint64 MaxBytes, uint64 MaxAgeSeconds);
uint64 MdoSessionManagerGeneration(void);

void MdoSessionCreateOptionsInit(MdoSessionCreateOptions* Options);
void MdoSessionRuntimeOptionsInit(MdoSessionRuntimeOptions* Options);
void MdoSessionForkOptionsInit(MdoSessionForkOptions* Options);
void MdoSessionQueryInit(MdoSessionQuery* Query);

MdoSession* MdoSessionCreate(const MdoSessionCreateOptions* Options,
    xwork_error* Error);
MdoSession* MdoSessionOpen(const char* ProjectId, const char* SessionId,
    const MdoSessionRuntimeOptions* Options, xwork_error* Error);
MdoSession* MdoSessionFork(MdoSession* Source,
    const MdoSessionForkOptions* Options, xwork_error* Error);
/* Loads metadata for archived/trash administration without creating an
 * Agent. MdoSessionAgentRef returns NULL for this handle. */
MdoSession* MdoSessionLoad(const char* ProjectId, const char* SessionId,
    xwork_error* Error);
MdoSession* MdoSessionRef(MdoSession* Session);
void MdoSessionRelease(MdoSession* Session);
bool MdoSessionGetInfo(MdoSession* Session, MdoSessionInfo* Info);
/* Records navigation without changing the content/profile revision. */
bool MdoSessionActivate(MdoSession* Session, xwork_error* Error);
/* Best-effort sidebar metadata; never advances the content revision. */
bool MdoSessionRecordActivity(const char* ProjectId, const char* SessionId,
    bool Message, MdoSessionOutcome Outcome);
const char* MdoSessionOutcomeName(MdoSessionOutcome Outcome);
/* Member execution shares the parent's live permission mode even when the
 * parent's own runtime closes. Each acquire needs the matching release. */
MdoApprovalScope* MdoSessionPermissionScopeAcquire(const char* ProjectId,const char* SessionId,xwork_error* Error);
void MdoSessionPermissionScopeRelease(const char* ProjectId,const char* SessionId,MdoApprovalScope* Scope);
MdoAgentSession* MdoSessionAgentRef(MdoSession* Session);
/* Native adapters for an interactive run backed by an owned member. Sink is
 * borrowed until Retain succeeds. Rebinding changes only this live runtime,
 * never the session's configured Agent or the global default. */
bool MdoSessionVisibleSink(MdoSession*,MdoSessionEventSink*);
bool MdoSessionUseAgent(MdoSession*,MdoAgentSession*,const char* Namespace,const char* Member,xwork_error*);

bool MdoSessionRename(MdoSession* Session, const char* Title,
    xwork_error* Error);
/* Best effort after the first accepted main-user turn; never fails that run. */
void MdoSessionTitleStart(MdoSession* Session, const char* Prompt,
    const xllm_message* UserMessage);
/* Revalidate a recovered idle session before atomically changing its next-run
 * model, reasoning and permission profile. NULL fields retain their value. */
bool MdoSessionSetLiveModel(MdoSession* Session, cstr ModelId, cstr Reasoning, xwork_error* Error);
bool MdoSessionSetProfile(MdoSession* Session, const char* ModelId,
    const char* ReasoningEffort, const char* PermissionProfile,
    const MdoSessionRuntimeOptions* Runtime, xwork_error* Error);
bool MdoSessionSetAgentProfile(MdoSession* Session, const char* AgentId,
    const char* ModelId, const char* ReasoningEffort, const char* PermissionProfile,
    const MdoSessionRuntimeOptions* Runtime, xwork_error* Error);
/* Persist and apply ask/full access without recreating a running Agent.
 * The handle's revision is revalidated under the manager lock. */
bool MdoSessionSetPermission(MdoSession* Session, const char* Permission,
    xwork_error* Error);
bool MdoSessionSetPinned(MdoSession* Session, bool Pinned,
    xwork_error* Error);
bool MdoSessionSetArchived(MdoSession* Session, bool Archived,
    xwork_error* Error);
bool MdoSessionMoveToTrash(MdoSession* Session, xwork_error* Error);
bool MdoSessionRestore(MdoSession* Session, xwork_error* Error);
bool MdoSessionLastSequence(MdoSession* Session, uint64* LastSequence,
    xwork_error* Error);
/* The caller must present the recovery view's revision and ledger sequence.
 * Fails if a run is active, the state changed, or tool decisions are pending. */
bool MdoSessionFinishInterrupted(MdoSession* Session,
    uint64 ExpectedRevision, uint64 ExpectedLastSequence,
    uint64* FinishedSequence, xwork_error* Error);
bool MdoSessionClear(MdoSession* Session, xwork_error* Error);
/* Own an idle, recovered runtime. Uses its cancellation/deadline and event
 * bridge; never manufactures a user turn or removes transcript records. */
bool MdoSessionCompact(MdoSession* Session, xwork_error* Error);
bool MdoSessionTruncateAfter(MdoSession* Session, uint64 ThroughSequence,
    xwork_error* Error);
typedef enum MdoSessionMessageMutationResult {
    MDO_SESSION_MESSAGE_OK = 0,
    MDO_SESSION_MESSAGE_CHANGED,
    MDO_SESSION_MESSAGE_FAILED
} MdoSessionMessageMutationResult;
/* Edit/retry must identify the original top-level agent_start event, not just
 * a ledger sequence that can be reused after truncation. Refuses without
 * changing files when that event no longer owns ThroughSequence + 1. */
MdoSessionMessageMutationResult MdoSessionTruncateMessage(MdoSession* Session,
    uint64 ThroughSequence, uint64 SourceEventId, xwork_error* Error);
/* Returns owned UTF-8 JSON containing meta and a checkpointed xllm snapshot.
 * Release with xrtFree. Artifacts and UI events remain separate exports. */
str MdoSessionExportJson(MdoSession* Session, size_t* Size,
    xwork_error* Error);

/* Nonblocking session-owned capture: current metadata, quiescent checkpoint,
 * UI events, todo and direct attachment reference/fork writers are fixed for
 * the callback. API callers must additionally freeze attachment/draft/queue
 * storage with the API capture guard. Read performs bounded external
 * Home reads/copies only; no network, manager APIs or callback reentry. */
typedef bool (*MdoSessionCaptureReadFn)(const MdoSessionInfo* Info,
    void* UserData, xwork_error* Error);
bool MdoSessionWithCapture(MdoSession* Session, MdoSessionCaptureReadFn Read,
    void* UserData, xwork_error* Error);
/* Offline capture of an idle persisted session, including archived/trash.
 * Owner pins this project (shared or exclusive); no Agent/profile is opened.
 * API sidecar writers must additionally be excluded by its capture guard. */
struct MdoProjectLease;
bool MdoSessionWithStoredCapture(const char* ProjectId, const char* SessionId,
    struct MdoProjectLease* Owner, MdoSessionCaptureReadFn Read,
    void* UserData, xwork_error* Error);

MdoSessionCatalog* MdoSessionCatalogSnapshot(xwork_error* Error);
MdoSessionCatalog* MdoSessionCatalogSearch(const MdoSessionQuery* Query,
    xwork_error* Error);
MdoSessionCatalog* MdoSessionCatalogRef(MdoSessionCatalog* Catalog);
void MdoSessionCatalogRelease(MdoSessionCatalog* Catalog);
uint64 MdoSessionCatalogGeneration(const MdoSessionCatalog* Catalog);
MdoSessionCatalog* MdoSessionDispatchCatalog(xwork_error* Error);
uint64 MdoSessionDispatchRevision(void);
bool MdoSessionRuntimeOpen(cstr Project, cstr Session);
bool MdoSessionCatalogChanged(void);
size_t MdoSessionCatalogCount(const MdoSessionCatalog* Catalog);
bool MdoSessionCatalogAt(const MdoSessionCatalog* Catalog, size_t Index,
    MdoSessionInfo* Info);
size_t MdoSessionCatalogDiagnosticCount(const MdoSessionCatalog* Catalog);
bool MdoSessionCatalogDiagnosticAt(const MdoSessionCatalog* Catalog,
    size_t Index, MdoSessionDiagnostic* Diagnostic);

/* Replays up to Limit events strictly after AfterEventId. Limit zero selects
 * the default; values above the public maximum are rejected. */
MdoSessionEventSnapshot* MdoSessionEventReplay(const char* ProjectId,
    const char* SessionId, uint64 AfterEventId, size_t Limit,
    xwork_error* Error);
/* Reverse chronological pagination of top-level user turns. Returned JSON
 * is owned; items are ordered oldest first. Before=0 selects the latest page.
 * Limit is 1..64. Summaries are UTF-8 prefixes; complete events remain in the
 * append-only journal and can be read separately using their stable IDs. */
xvalue* MdoSessionConversationTurns(const char* ProjectId, const char* SessionId,
    uint64 Before, size_t Limit, xwork_error* Error);
/* Read projection diagnostics only. Never persisted or sent to model context. */
#define MDO_CONVERSATION_NOTICE_LIMIT 16u
typedef enum MdoConversationNoticeKind {
    MDO_CONVERSATION_SCAN_LIMIT = 1,
    MDO_CONVERSATION_INVALID_RECORD,
    MDO_CONVERSATION_TEXT_LIMIT,
    MDO_CONVERSATION_EVENT_LIMIT,
    MDO_CONVERSATION_UNREADABLE_EVENT
} MdoConversationNoticeKind;
typedef struct MdoConversationNotice {
    MdoConversationNoticeKind Kind;
    uint64 BeforeEventId; /* zero places the notice after the retained events */
    uint64 Offset;        /* stable identity inside the anchored file generation */
} MdoConversationNotice;

typedef struct MdoConversationPageInfo {
    char Epoch[65];
    /* False when the filesystem needs mtime for identity; append can then
     * change Epoch. Such a view cannot identify a one-time recovery attempt. */
    bool StableEpoch;
    uint64 NextBefore;
    bool HasMore;
    bool Delta;
    /* Optional root input for a reply page that starts inside its user turn.
     * Strings are borrowed from the returned snapshot until its release. */
    MdoSessionEventInfo ActionPrompt;
    uint64 NextScanBefore;
    bool HasScanBefore;
    size_t NoticeCount;
    MdoConversationNotice Notices[MDO_CONVERSATION_NOTICE_LIMIT];
} MdoConversationPageInfo;
void MdoSessionConversationPageNotice(MdoConversationPageInfo* Page,
    MdoConversationNoticeKind Kind, uint64 BeforeEventId, uint64 Offset);
/* One anchored journal view. Before pages backwards; After + matching Epoch
 * pages forwards. Text deltas are aggregated, tool bodies remain previews.
 * The file generation changes on atomic history replacement, independently
 * of ordinary append, profile edits and session titles. */
MdoSessionEventSnapshot* MdoSessionConversationPage(const char* ProjectId,
    const char* SessionId, uint64 Before, uint64 After, const char* Epoch,
    size_t Turns, MdoConversationPageInfo* Page, xwork_error* Error);
/* Newest main attempt's start and terminal records, independent of UI paging. */
MdoSessionEventSnapshot* MdoSessionRecoveryPage(const char* ProjectId,
    const char* SessionId, MdoConversationPageInfo* Page, xwork_error* Error);
/* Whole user turns with the same bounded text budget as display pages. */
MdoSessionEventSnapshot* MdoSessionConversationTurnPageAt(const char* Project,
    const char* Session, uint64 Before, uint64 After, const char* Epoch,
    size_t Turns, bool HasScanBefore, uint64 ScanBefore,
    MdoConversationPageInfo* Page, xwork_error* Error);
/* Display pages preserve complete public replies and the execution preceding
 * them; the UI chooses how many pages fill its viewport. */
MdoSessionEventSnapshot* MdoSessionConversationReplyPage(const char* ProjectId,
    const char* SessionId, uint64 Before, uint64 After, const char* Epoch,
    size_t Replies, MdoConversationPageInfo* Page, xwork_error* Error);
/* An epoch-bound byte cursor makes even an all-malformed region pageable. */
MdoSessionEventSnapshot* MdoSessionConversationReplyPageAt(const char* ProjectId,
    const char* SessionId, uint64 Before, uint64 After, const char* Epoch,
    size_t Replies, bool HasScanBefore, uint64 ScanBefore,
    MdoConversationPageInfo* Page, xwork_error* Error);
MdoSessionEventSnapshot* MdoSessionEventSnapshotRef(
    MdoSessionEventSnapshot* Snapshot);
void MdoSessionEventSnapshotRelease(MdoSessionEventSnapshot* Snapshot);
size_t MdoSessionEventSnapshotCount(const MdoSessionEventSnapshot* Snapshot);
bool MdoSessionEventSnapshotAt(const MdoSessionEventSnapshot* Snapshot,
    size_t Index, MdoSessionEventInfo* Info);
uint64 MdoSessionEventSnapshotNextCursor(
    const MdoSessionEventSnapshot* Snapshot);
uint64 MdoSessionEventSnapshotLatestId(
    const MdoSessionEventSnapshot* Snapshot);
const char* MdoSessionEventSnapshotEpoch(const MdoSessionEventSnapshot* Snapshot);
bool MdoSessionEventSnapshotHistoryLost(
    const MdoSessionEventSnapshot* Snapshot);
/* Positive evidence only: a missing or trimmed event leaves the start
 * uncertain. Does not create or change session state. */
bool MdoSessionEventQueueStartSeen(const char* ProjectId,
    const char* SessionId, const char* QueueItemId, uint64 AgentRunId,
    bool* Seen);
bool MdoSessionEventQueueInput(const char* ProjectId, const char* SessionId,
    const char* QueueItemId, uint64* EventId, uint64* AgentRunId);

/* The bundled todo tool (and legacy mdo.todo records) projects the latest successful main-Agent
 * snapshot into a bounded Home sidecar. A missing sidecar loads as empty and
 * never creates Home. The returned value is caller-owned. Project/Reset take
 * a shared lifecycle lease before any sidecar write, including direct calls. */
bool MdoSessionTodoProject(const char* ProjectId, const char* SessionId,
    uint64 EventId, const xwork_event* Event);
bool MdoSessionTodoLoad(const char* ProjectId, const char* SessionId,
    xvalue** Output);
/* Replace a stale plan with an explicit empty projection. */
bool MdoSessionTodoReset(const char* ProjectId, const char* SessionId);

#endif

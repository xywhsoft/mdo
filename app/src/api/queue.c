#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "profile.h"
#include "write_admission.h"
#include "../sessions/internal.h"
#include "../sessions/sidecars/queue.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/runs.h"
#include "../../include/mdo/sessions.h"
#include "../../include/mdo/project_lifecycle.h"
#include "../../include/mdo/goals.h"

static xmutex* g_MdoQueueLock;
static xmutex* g_MdoQueueWakeLock;
static xcond* g_MdoQueueChanged;
static bool g_MdoQueuePending;

/* All receipt resolution is serialized by g_MdoQueueLock. Keep only bounded
 * progress in memory. Eviction simply causes one fresh lookup. */
typedef struct MdoQueueScan {
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY], Item[33];
    MdoQueueEventCursor Cursor;
} MdoQueueScan;
static MdoQueueScan g_MdoQueueScans[MDO_QUEUE_MAX_ITEMS];
static size_t g_MdoQueueNextScan;

typedef struct MdoDispatchRetry {
    uint64 InspectAfter;
    char Item[33];
    unsigned Failures;
    uint64 After;
    char Confirming[33];
    unsigned ConfirmationReads;
    uint64 ConfirmAfter;
    char Settling[MDO_RUN_ID_CAPACITY];
    unsigned SettlementReads;
    uint64 ReadAfter;
} MdoDispatchRetry;

typedef struct MdoQueueWork {
    char Project[MDO_PROJECT_ID_CAPACITY];
    char Session[MDO_SESSION_ID_CAPACITY];
    unsigned RestartAttempt;
    uint64 RestartAfter;
    MdoDispatchRetry Retry;
    struct MdoQueueWork* Next;
} MdoQueueWork;
static MdoQueueWork* g_MdoQueueWork;
static bool g_MdoQueueRescan;

void MdoApiQueueWake(void)
{
    if (!g_MdoQueueWakeLock || !g_MdoQueueChanged) return;
    xrtMutexLock(g_MdoQueueWakeLock);
    g_MdoQueuePending = true;
    xrtCondSignal(g_MdoQueueChanged);
    xrtMutexUnlock(g_MdoQueueWakeLock);
}

static void MdoQueueScheduleWork(const char* Project, const char* Session, bool Wake,
    unsigned RestartAttempt, uint64 RestartAfter, const MdoDispatchRetry* Retry)
{
    xrtMutexLock(g_MdoQueueWakeLock);
    MdoQueueWork** Next = &g_MdoQueueWork;
    while (*Next && (strcmp((*Next)->Project, Project) || strcmp((*Next)->Session, Session)))
        Next = &(*Next)->Next;
    if (!*Next) {
        MdoQueueWork* Work = xrtCalloc(1u, sizeof(*Work));
        if (Work) {
            snprintf(Work->Project, sizeof(Work->Project), "%s", Project);
            snprintf(Work->Session, sizeof(Work->Session), "%s", Session);
            *Next = Work;
        } else g_MdoQueueRescan = true;
    }
    if (*Next && Retry) (*Next)->Retry = *Retry;
    if (*Next && RestartAttempt) {
        (*Next)->RestartAttempt = RestartAttempt;
        (*Next)->RestartAfter = RestartAfter;
    }
    if (Wake) {
        /* New input, stop/resume and terminal notifications take precedence
         * over a delayed restart check. Preserve its ownership guards. */
        if (*Next) { (*Next)->RestartAfter = 0u; (*Next)->Retry.InspectAfter = 0u; }
        g_MdoQueuePending = true;
        xrtCondSignal(g_MdoQueueChanged);
    }
    xrtMutexUnlock(g_MdoQueueWakeLock);
}

void MdoApiQueueSchedule(cstr Project, cstr Session, bool Wake)
{
    MdoQueueScheduleWork(Project, Session, Wake, 0u, 0u, NULL);
}

static void MdoQueueSchedulePath(const char* Path)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY];
    if (strncmp(Path, "sessions/", sizeof("sessions/") - 1u)) return;
    const char* Part = Path + sizeof("sessions/") - 1u;
    size_t ProjectBytes = strcspn(Part, "/");
    if (!Part[ProjectBytes] || !ProjectBytes || ProjectBytes >= sizeof(Project)) return;
    memcpy(Project, Part, ProjectBytes); Project[ProjectBytes] = 0;
    Part += ProjectBytes + 1u;
    size_t SessionBytes = strcspn(Part, "/");
    if (!Part[SessionBytes] || !SessionBytes || SessionBytes >= sizeof(Session)) return;
    memcpy(Session, Part, SessionBytes); Session[SessionBytes] = 0;
    MdoApiQueueSchedule(Project, Session, true);
}

/* Cancellation is a durable fence independent of a run's admission receipt.
 * It also prevents a late queue POST or a second tab from reviving the ID. */
static bool MdoQueueCancelled(const char* Project, const char* Session,
    const char* Id, bool* Cancelled)
{
    char Path[MDO_SESSION_PATH_CAPACITY]; xfileinfo Info;
    int n = snprintf(Path, sizeof(Path), "sessions/%s/%s/queue-cancellations/%s.json", Project, Session, Id);
    return n > 0 && (size_t)n < sizeof(Path) && MdoHomeExternalStat(Path, Cancelled, &Info) &&
        (!*Cancelled || Info.Type == XFILE_TYPE_FILE);
}

static bool MdoQueueCancelFence(const char* Project, const char* Session, const char* Id)
{
    bool Cancelled = false;
    if (!MdoQueueCancelled(Project, Session, Id, &Cancelled)) return false;
    if (Cancelled) return true;
    char Path[MDO_SESSION_PATH_CAPACITY], Json[160];
    xwork_error Error;
    MdoSessionEventSnapshot* Events = MdoSessionEventReplay(Project, Session, UINT64_MAX, 1u, &Error);
    if (!Events) return false;
    uint64 Anchor = MdoSessionEventSnapshotLatestId(Events);
    MdoSessionEventSnapshotRelease(Events);
    int n = snprintf(Path, sizeof(Path), "sessions/%s/%s/queue-cancellations/%s.json", Project, Session, Id);
    int bytes = snprintf(Json, sizeof(Json), "{\"schema_version\":1,\"id\":\"%s\",\"after_event_id\":%llu}", Id, (unsigned long long)Anchor);
    return n > 0 && (size_t)n < sizeof(Path) && bytes > 0 && (size_t)bytes < sizeof(Json) &&
        MdoHomeAtomicWrite(Path, Json, (size_t)bytes, false);
}

static bool MdoQueueCancellationAnchor(const char* Project, const char* Session, const char* Id, uint64* Anchor)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Bytes[160]; xfileinfo Info; bool Exists;
    *Anchor = 0u;
    int n = snprintf(Path, sizeof(Path), "sessions/%s/%s/queue-cancellations/%s.json", Project, Session, Id);
    if (n <= 0 || (size_t)n >= sizeof(Path) || !MdoHomeExternalStat(Path, &Exists, &Info)) return false;
    if (!Exists) return true;
    if (Info.Type != XFILE_TYPE_FILE || !Info.Size || Info.Size > sizeof(Bytes)) return false;
    xfile File = MdoHomeOpenRead(Path);
    bool Ok = File && xrtReadFull(File, Bytes, (size_t)Info.Size, NULL);
    if (File && !xrtClose(File)) Ok = false;
    xvalue* Root = Ok ? xrtJsonParse(xrtStrViewN(Bytes, (size_t)Info.Size)) : NULL;
    const xvalue* Value = xrtValueObjectGet(Root, XRT_STR_LITERAL("after_event_id"));
    if (Ok && Value) Ok = MdoQueueUInt(Root, "after_event_id", Anchor) && *Anchor <= UINT64_C(9007199254740991);
    xrtValueRelease(Root); return Ok;
}

bool MdoApiQueueInit(void)
{
    if ( g_MdoQueueLock != NULL ) return true;
    g_MdoQueueLock = xrtMutexCreate();
    g_MdoQueueWakeLock = xrtMutexCreate();
    g_MdoQueueChanged = xrtCondCreate();
    if (g_MdoQueueLock && g_MdoQueueWakeLock && g_MdoQueueChanged) return true;
    MdoApiQueueUnit();
    return false;
}

void MdoApiQueueUnit(void)
{
    memset(g_MdoQueueScans, 0, sizeof(g_MdoQueueScans));
    g_MdoQueueNextScan = 0u;
    while (g_MdoQueueWork) {
        MdoQueueWork* Entry = g_MdoQueueWork;
        g_MdoQueueWork = Entry->Next;
        xrtFree(Entry);
    }
    if ( g_MdoQueueLock != NULL ) xrtMutexDestroy(g_MdoQueueLock);
    if (g_MdoQueueChanged) xrtCondDestroy(g_MdoQueueChanged);
    if (g_MdoQueueWakeLock) xrtMutexDestroy(g_MdoQueueWakeLock);
    g_MdoQueueLock = NULL;
    g_MdoQueueChanged = NULL;
    g_MdoQueueWakeLock = NULL;
    g_MdoQueuePending = false;
    g_MdoQueueRescan = false;
}

bool MdoApiQueueCaptureTryLock(void)
{
    return g_MdoQueueLock != NULL && xrtMutexTryLock(g_MdoQueueLock);
}

void MdoApiQueueCaptureUnlock(void)
{
    xrtMutexUnlock(g_MdoQueueLock);
}

static bool MdoQueueReceiptPath(char Path[MDO_SESSION_PATH_CAPACITY],
    const char* ProjectId, const char* SessionId, const char* Id)
{
    int Written = snprintf(Path, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/queue-receipts/%s.json", ProjectId, SessionId, Id);
    return Written > 0 && (size_t)Written < MDO_SESSION_PATH_CAPACITY;
}

/* A receipt survives queue removal. A malformed receipt fails closed: the
 * same queue ID must never become available merely because storage is bad. */
static bool MdoQueueReceiptLoad(const char* ProjectId,
    const char* SessionId, const char* Id, bool* Exists, MdoQueueReceipt* Receipt)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    xfileinfo Info;
    xfile File = NULL;
    char Bytes[MDO_QUEUE_RECEIPT_FILE_MAX + 1u];
    bool Ok = false;
    *Exists = false; memset(Receipt, 0, sizeof(*Receipt));
    if ( !MdoQueueReceiptPath(Path, ProjectId, SessionId, Id) ||
         !MdoHomeExternalStat(Path, Exists, &Info) ) return false;
    if ( !*Exists ) return true;
    if ( Info.Type != XFILE_TYPE_FILE || (Info.Available & XFILE_INFO_SIZE) == 0u ||
         Info.Size == 0u || Info.Size > MDO_QUEUE_RECEIPT_FILE_MAX ) return false;
    File = MdoHomeOpenRead(Path);
    if ( File != NULL && xrtReadFull(File, Bytes, (size_t)Info.Size, NULL) )
        Ok = MdoQueueReceiptParse(xrtStrViewN(Bytes, (size_t)Info.Size), Id, Receipt);
    if ( File != NULL && !xrtClose(File) ) Ok = false;
    return Ok;
}

static bool MdoQueueReceiptReadEx(const char* ProjectId,
    const char* SessionId, const char* Id, bool* Exists,
    char RunId[MDO_RUN_ID_CAPACITY], char PreparedRunId[MDO_RUN_ID_CAPACITY], uint64* AgentRunId)
{
    MdoQueueReceipt Receipt;
    RunId[0] = '\0';
    if (PreparedRunId) PreparedRunId[0] = '\0';
    if (AgentRunId) *AgentRunId = 0u;
    if (!MdoQueueReceiptLoad(ProjectId, SessionId, Id, Exists, &Receipt)) return false;
    if (Receipt.Schema == 1u || Receipt.Schema == 5u) memcpy(RunId, Receipt.RunId, MDO_RUN_ID_CAPACITY);
    if (Receipt.Schema == 3u || Receipt.Schema == 4u) {
        if (PreparedRunId) memcpy(PreparedRunId, Receipt.RunId, MDO_RUN_ID_CAPACITY);
        if (AgentRunId) *AgentRunId = Receipt.AgentRunId;
    }
    return true;
}

static bool MdoQueueReceiptRead(const char* ProjectId,
    const char* SessionId, const char* Id, bool* Exists,
    char RunId[MDO_RUN_ID_CAPACITY])
{
    return MdoQueueReceiptReadEx(ProjectId, SessionId, Id, Exists,
        RunId, NULL, NULL);
}

static bool MdoQueueReceiptWrite(const char* ProjectId,
    const char* SessionId, const char* Id, const char* RunId)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Bytes[MDO_QUEUE_RECEIPT_FILE_MAX];
    char ExistingRun[MDO_RUN_ID_CAPACITY];
    char PreparedRun[MDO_RUN_ID_CAPACITY];
    bool Exists;
    int Written;
    if ( !MdoQueueReceiptPath(Path, ProjectId, SessionId, Id) ||
         !MdoQueueReceiptReadEx(ProjectId, SessionId, Id, &Exists,
            ExistingRun, PreparedRun, NULL) ) return false;
    if ( Exists && ExistingRun[0] != '\0' )
        return strcmp(ExistingRun, RunId) == 0;
    if ( Exists && PreparedRun[0] != '\0' &&
         strcmp(PreparedRun, RunId) != 0 ) return false;
    Written = snprintf(Bytes, sizeof(Bytes),
        "{\"schema_version\":1,\"id\":\"%s\",\"run_id\":\"%s\"}",
        Id, RunId);
    return Written > 0 && (size_t)Written < sizeof(Bytes) &&
        MdoHomeAtomicWrite(Path, Bytes, (size_t)Written, false);
}

static bool MdoQueueLookupInput(cstr Project, cstr Session, cstr Id, uint64* EventId, uint64* AgentRun)
{
    MdoQueueScan* Scan = NULL;
    for (size_t i = 0; i < MDO_QUEUE_MAX_ITEMS; ++i) {
        MdoQueueScan* Entry = &g_MdoQueueScans[i];
        if (!strcmp(Entry->Item, Id) && !strcmp(Entry->Session, Session) && !strcmp(Entry->Project, Project)) {
            Scan = Entry;
            break;
        }
    }
    if (!Scan) {
        Scan = &g_MdoQueueScans[g_MdoQueueNextScan++ % MDO_QUEUE_MAX_ITEMS];
        Scan->Cursor.Offset = 0u;
        snprintf(Scan->Item, sizeof(Scan->Item), "%s", Id);
        snprintf(Scan->Session, sizeof(Scan->Session), "%s", Session);
        snprintf(Scan->Project, sizeof(Scan->Project), "%s", Project);
    }
    return MdoSessionsInternalQueueInput(Project, Session, Id, EventId, AgentRun, &Scan->Cursor);
}

static bool MdoQueueInputAnchor(const char* Project, const char* Session, const char* Id, uint64* EventId)
{
    bool Exists; MdoQueueReceipt Receipt;
    *EventId = 0u;
    if (!MdoQueueReceiptLoad(Project, Session, Id, &Exists, &Receipt)) return false;
    if (!Exists || Receipt.Schema == 2u || Receipt.Schema == 4u) return true;
    if (Receipt.Schema == 5u) { *EventId = Receipt.InputEventId; return true; }
    uint64 AgentRun;
    if (!MdoQueueLookupInput(Project, Session, Id, EventId, &AgentRun)) return false;
    if (*EventId && Receipt.Schema == 1u) {
        char Path[MDO_SESSION_PATH_CAPACITY], Json[MDO_QUEUE_RECEIPT_FILE_MAX];
        int n = snprintf(Json, sizeof(Json),
            "{\"schema_version\":5,\"id\":\"%s\",\"run_id\":\"%s\",\"input_event_id\":%llu,\"agent_run_id\":%llu}",
            Id, Receipt.RunId, (unsigned long long)*EventId, (unsigned long long)AgentRun);
        if (!MdoQueueReceiptPath(Path, Project, Session, Id) || n <= 0 || (size_t)n >= sizeof(Json) ||
            !MdoHomeAtomicWrite(Path, Json, (size_t)n, false)) return false;
    }
    return true;
}

/* Only a matching, durable main-Agent start event can promote a prepared
 * receipt. Missing or trimmed evidence remains an explicit review state. */
static bool MdoQueueReceiptResolve(const char* ProjectId,
    const char* SessionId, const char* Id, bool* Exists,
    char RunId[MDO_RUN_ID_CAPACITY])
{
    char PreparedRunId[MDO_RUN_ID_CAPACITY];
    uint64 AgentRunId;
    uint64 EventId, FoundRun;
    if ( !MdoQueueReceiptReadEx(ProjectId, SessionId, Id, Exists,
            RunId, PreparedRunId, &AgentRunId) ) return false;
    if ( !*Exists || PreparedRunId[0] == '\0' || !AgentRunId ) return true;
    if (!MdoQueueLookupInput(ProjectId, SessionId, Id, &EventId, &FoundRun)) return false;
    if (!EventId || FoundRun != AgentRunId) return true;
    if ( !MdoQueueReceiptWrite(ProjectId, SessionId, Id,
            PreparedRunId) ) return false;
    memcpy(RunId, PreparedRunId, MDO_RUN_ID_CAPACITY);
    return true;
}

bool MdoApiQueueRunRecordReserved(const char* ProjectId,
    const char* SessionId, const char* Id, const char* RunId, xwork_error* Error)
{
    char Path[MDO_SESSION_PATH_CAPACITY], Json[MDO_QUEUE_RECEIPT_FILE_MAX];
    char Existing[MDO_RUN_ID_CAPACITY], Prepared[MDO_RUN_ID_CAPACITY];
    bool Exists = false, Cancelled = false, Ok = false;
    xrtMutexLock(g_MdoQueueLock);
    if ( MdoQueueCancelled(ProjectId, SessionId, Id, &Cancelled) && !Cancelled &&
         MdoQueueReceiptReadEx(ProjectId, SessionId, Id, &Exists, Existing, Prepared, NULL) &&
         Exists && !Existing[0] && (!Prepared[0] || !strcmp(Prepared, RunId)) &&
         MdoQueueReceiptPath(Path, ProjectId, SessionId, Id) ) {
        int n = snprintf(Json, sizeof(Json),
            "{\"schema_version\":4,\"id\":\"%s\",\"state\":\"starting\",\"run_id\":\"%s\"}", Id, RunId);
        Ok = n > 0 && (size_t)n < sizeof(Json) && MdoHomeAtomicWrite(Path, Json, (size_t)n, false);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (!Ok && Error) {
        xworkErrorInit(Error); Error->eCode = Cancelled ? XWORK_ERROR_CANCELLED : XWORK_ERROR_IO;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", Cancelled ?
            "queued message was cancelled before session preparation" : "cannot persist the queued run reservation");
    }
    return Ok;
}

bool MdoApiQueueRunRecordPrepared(const char* ProjectId,
    const char* SessionId, const char* Id, const char* RunId,
    uint64 AgentRunId)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Bytes[MDO_QUEUE_RECEIPT_FILE_MAX];
    char ExistingRun[MDO_RUN_ID_CAPACITY];
    char PreparedRun[MDO_RUN_ID_CAPACITY];
    char CheckedRun[MDO_RUN_ID_CAPACITY];
    uint64 ExistingAgent = 0u;
    bool Exists;
    bool Ok = false;
    int Written;
    if ( ProjectId == NULL || SessionId == NULL || Id == NULL ||
         RunId == NULL || AgentRunId == 0u ||
         !MdoQueueRunId(xrtStrView(RunId), CheckedRun) ||
         !MdoQueueReceiptPath(Path, ProjectId, SessionId, Id) )
        return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return false;
    xrtMutexLock(g_MdoQueueLock);
    bool Cancelled = false;
    if ( MdoQueueCancelled(ProjectId, SessionId, Id, &Cancelled) && !Cancelled &&
         MdoQueueReceiptReadEx(ProjectId, SessionId, Id, &Exists,
            ExistingRun, PreparedRun, &ExistingAgent) && Exists &&
         ExistingRun[0] == '\0' ) {
        if ( PreparedRun[0] != '\0' && ExistingAgent )
            Ok = strcmp(PreparedRun, RunId) == 0 &&
                ExistingAgent == AgentRunId;
        else if ( !PreparedRun[0] || !strcmp(PreparedRun, RunId) ) {
            Written = snprintf(Bytes, sizeof(Bytes),
                "{\"schema_version\":3,\"id\":\"%s\","
                "\"state\":\"starting\",\"run_id\":\"%s\","
                "\"agent_run_id\":%llu}", Id, RunId,
                (unsigned long long)AgentRunId);
            Ok = Written > 0 && (size_t)Written < sizeof(Bytes) &&
                MdoHomeAtomicWrite(Path, Bytes, (size_t)Written, false);
        }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Ok;
}

/* Persist admission before starting the runtime. An interrupted start keeps
 * this marker, so another page cannot silently replay the same submission. */
static bool MdoQueueReceiptClaim(const char* ProjectId,
    const char* SessionId, const char* Id)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Bytes[MDO_QUEUE_RECEIPT_FILE_MAX];
    int Written;
    if ( !MdoQueueReceiptPath(Path, ProjectId, SessionId, Id) )
        return false;
    Written = snprintf(Bytes, sizeof(Bytes),
        "{\"schema_version\":2,\"id\":\"%s\",\"state\":\"starting\"}", Id);
    return Written > 0 && (size_t)Written < sizeof(Bytes) &&
        MdoHomeAtomicWrite(Path, Bytes, (size_t)Written, false);
}

static bool MdoQueueLoad(const char* Path, MdoQueue* Queue)
{
    bool Exists = false, Ok = false;
    xfileinfo Info;
    xfile File = NULL;
    char* Bytes = NULL;
    memset(Queue, 0, sizeof(*Queue));
    if ( !MdoHomeExternalStat(Path, &Exists, &Info) ) return false;
    if ( !Exists ) return true;
    if ( Info.Type != XFILE_TYPE_FILE || (Info.Available & XFILE_INFO_SIZE) == 0u ||
         Info.Size > MDO_QUEUE_FILE_MAX || Info.Size > SIZE_MAX - 1u ) return false;
    File = MdoHomeOpenRead(Path); Bytes = (char*)xrtMalloc((size_t)Info.Size + 1u);
    if ( File != NULL && Bytes != NULL && (Info.Size == 0u ||
         xrtReadFull(File, Bytes, (size_t)Info.Size, NULL)) ) {
        Bytes[Info.Size] = '\0';
        Ok = MdoQueueParse(xrtStrViewN(Bytes, (size_t)Info.Size), Queue);
    }
    xrtFree(Bytes);
    if ( File != NULL && !xrtClose(File) ) Ok = false;
    if ( !Ok ) MdoQueueRelease(Queue);
    return Ok;
}

static bool MdoQueueResolveItem(cstr Project, cstr Session, MdoQueueItem* Item, bool* Consumed)
{
    bool ReceiptExists, Cancelled = false;
    char ReceiptRunId[MDO_RUN_ID_CAPACITY];
    *Consumed = false;
    if (!MdoQueueCancelled(Project, Session, Item->Id, &Cancelled) ||
        !MdoQueueReceiptResolve(Project, Session, Item->Id, &ReceiptExists, ReceiptRunId)) return false;
    if (!Cancelled) return MdoQueueReceiptApply(Item, ReceiptExists, ReceiptRunId);
    uint64 Input = 0u;
    if (!MdoQueueInputAnchor(Project, Session, Item->Id, &Input)) return false;
    if (Input) *Consumed = true;
    else {
        if (Item->State != MDO_QUEUE_EDITING) Item->State = MDO_QUEUE_CANCELLED;
        Item->HoldForEdit = false;
        Item->StartClaimed = false;
        Item->RunId[0] = '\0';
        Item->Priority = false;
    }
    return true;
}

static bool MdoQueueRead(const char* Path, const char* ProjectId,
    const char* SessionId, MdoQueue* Queue)
{
    if (!MdoQueueLoad(Path, Queue)) return false;
    for (size_t i = 0u; i < Queue->Count;) {
        bool Consumed;
        if (!MdoQueueResolveItem(ProjectId, SessionId, &Queue->Items[i], &Consumed)) {
            MdoQueueRelease(Queue);
            return false;
        }
        if (Consumed) MdoQueueRemove(Queue, i);
        else ++i;
    }

    /* Recover a crash between the fence and the queue rewrite. Cancelled
     * drafts never block a newer pending input at the dispatch head. */
    for ( size_t a = 0u; a < Queue->Count; ++a )
        if ( Queue->Items[a].State == MDO_QUEUE_CANCELLED ) {
            size_t b = a + 1u;
            while ( b < Queue->Count && Queue->Items[b].State == MDO_QUEUE_CANCELLED ) ++b;
            if ( b == Queue->Count ) break;
            MdoQueueItem Item = Queue->Items[b];
            memmove(&Queue->Items[a+1u], &Queue->Items[a], (b-a)*sizeof(Item));
            Queue->Items[a] = Item;
        }
    return true;
}

/* MdoQueueRead places retained cancelled drafts last. They still own their
 * attachments and storage, but never take a dispatch slot. Staged input
 * and pending edits must continue to fence admission. */
static bool MdoQueueHasWorkItems(const MdoQueue* Queue)
{
    return Queue->Count && Queue->Items[0].State != MDO_QUEUE_CANCELLED;
}

static bool MdoQueueIdleForGoal(const MdoQueue* Queue)
{
    /* Cancelling a not-yet-sent draft pauses the queue, not the goal.
     * Explicit goal stops are persisted separately in the goal record. */
    return !MdoQueueHasWorkItems(Queue) && !Queue->CancelRunId[0] &&
        (!Queue->Paused || !strcmp(Queue->Error, "queue_stopped"));
}

bool MdoApiQueueAttachmentReferenced(const char* ProjectId,
    const char* SessionId, const char* Id, bool* Referenced)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Queue;
    size_t i, j;
    bool Ok;
    int Written;
    if ( ProjectId == NULL || SessionId == NULL || Id == NULL ||
         Referenced == NULL ) return false;
    *Referenced = false;
    Written = snprintf(Path, sizeof(Path), "sessions/%s/%s/queue.json",
        ProjectId, SessionId);
    if ( Written <= 0 || (size_t)Written >= sizeof(Path) ) return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return false;
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, ProjectId, SessionId, &Queue);
    if ( Ok ) {
        for ( i = 0u; i < Queue.Count && !*Referenced; ++i )
            for ( j = 0u; j < Queue.Items[i].AttachmentCount; ++j )
                if ( strcmp(Queue.Items[i].Attachments[j], Id) == 0 ) {
                    *Referenced = true;
                    break;
                }
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Ok;
}

static xvalue* MdoQueueActionValue(const MdoQueueAction* Action)
{
    xvalue* Value = xrtValueObject();
    if ( Value && MdoApiValueSetString(Value, "id", Action->Id) &&
         MdoApiValueSetString(Value, "kind", Action->Kind) &&
         MdoApiValueSetString(Value, "item", Action->Item) &&
         MdoApiValueSetString(Value, "before", Action->Before) &&
         MdoApiValueSetUInt(Value, "revision", Action->Revision) &&
         MdoApiValueSetUInt(Value, "draft_revision", Action->DraftRevision) ) return Value;
    xrtValueRelease(Value); return NULL;
}

static xvalue* MdoQueueValue(const MdoQueue* Queue, bool IncludeClaim)
{
    xvalue* Root = xrtValueObject();
    xvalue* Items = xrtValueArray();
    xvalue* Discard = xrtValueArray();
    xvalue* Actions = xrtValueArray();
    size_t i;
    bool Ok = Root != NULL && Items != NULL && Discard != NULL && Actions != NULL;
    for ( i = 0u; Ok && i < Queue->Count; ++i ) {
        const MdoQueueItem* Source = &Queue->Items[i];
        xvalue* Item = xrtValueObject();
        Ok = Item != NULL &&
            MdoApiValueSetString(Item, "id", Source->Id) &&
            MdoApiValueSetStringView(Item, "text",
                xrtStrViewN(Source->Text, Source->TextSize)) &&
            MdoApiValueSetString(Item, "state",
                Source->State == MDO_QUEUE_CANCELLED ? "cancelled" : Source->State == MDO_QUEUE_EDITING ? "editing" : Source->State == MDO_QUEUE_STAGED ? "staged" :
                (Source->State == MDO_QUEUE_SENDING ? "sending" :
                "pending")) &&
            MdoAttachmentIdsWriteValue(Item, Source->Attachments,
                Source->AttachmentCount) &&
            MdoApiValueSetBool(Item, "priority", Source->Priority) &&
            (!Source->HoldForEdit || MdoApiValueSetBool(Item, "hold_for_edit", true)) &&
            MdoApiProfileSet(Item, "profile", &Source->Profile) &&
            (Source->State != MDO_QUEUE_EDITING ||
             xrtValueObjectSetNew(Item, XRT_STR_LITERAL("edit"), MdoQueueActionValue(&Source->Edit))) &&
            (!IncludeClaim || !Source->StartClaimed ||
             MdoApiValueSetBool(Item, "start_claimed", true)) &&
            (Source->RunId[0] == '\0' ||
             MdoApiValueSetString(Item, "run_id", Source->RunId)) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok = MdoApiValueSetTake(Root, "items", &Items);
    for ( i = 0u; Ok && i < Queue->DiscardCount; ++i )
        Ok = MdoApiValueAppendString(Discard, Queue->DiscardImages[i]);
    if ( Ok ) Ok = MdoApiValueSetTake(Root, "discard_images", &Discard);
    for ( i = 0u; Ok && i < Queue->ActionCount; ++i ) {
        xvalue* Action = MdoQueueActionValue(&Queue->Actions[i]);
        Ok = MdoApiValueAppendTake(Actions, &Action);
        xrtValueRelease(Action);
    }
    if ( Ok ) Ok = MdoApiValueSetUInt(Root, "revision", Queue->Revision) &&
        (!IncludeClaim || MdoApiValueSetBool(Root, "compact_actions", true)) &&
        (!IncludeClaim || MdoApiValueSetBool(Root, "native_dispatch", true)) &&
        (!IncludeClaim || MdoApiValueSetUInt(Root, "remaining_items",
            MDO_QUEUE_MAX_ITEMS - Queue->Count)) &&
        MdoApiValueSetBool(Root, "managed", Queue->Managed) &&
        MdoApiValueSetBool(Root, "paused", Queue->Paused) &&
        MdoApiValueSetString(Root, "error", Queue->Error) &&
        MdoApiValueSetString(Root, "cancel_run_id", Queue->CancelRunId) &&
        MdoApiValueSetString(Root, "last_run_id", Queue->LastRunId) &&
        MdoApiValueSetTake(Root, "actions", &Actions);
    xrtValueRelease(Items);
    xrtValueRelease(Discard);
    xrtValueRelease(Actions);
    if ( !Ok ) { xrtValueRelease(Root); return NULL; }
    return Root;
}

static bool MdoQueueWriteWithLimitStatus(const char* Path, MdoQueue* Queue,
    bool* DocumentTooLarge)
{
    if ( Queue->Revision >= UINT64_C(9007199254740991) ) return false;
    Queue->Revision++;
    xvalue* Data = MdoQueueValue(Queue, false);
    char* Json;
    size_t Size = 0u;
    bool Ok;
    if ( Data == NULL || !MdoApiValueSetUInt(Data, "schema_version", 8u) ) {
        xrtValueRelease(Data);
        return false;
    }
    Json = xrtJsonStringify(Data, false, &Size);
    if ( DocumentTooLarge && Json && Size > MDO_QUEUE_FILE_MAX )
        *DocumentTooLarge = true;
    Ok = Json != NULL && Size <= MDO_QUEUE_FILE_MAX &&
        MdoHomeAtomicWrite(Path, Json, Size, false);
    if (Ok) MdoQueueSchedulePath(Path);
    xrtFree(Json);
    xrtValueRelease(Data);
    return Ok;
}

static bool MdoQueueWrite(const char* Path, MdoQueue* Queue)
{
    return MdoQueueWriteWithLimitStatus(Path, Queue, NULL);
}

static bool MdoQueueWithdrawPath(char* Path, const char* Project, const char* Session, const char* Id)
{
    int Written = snprintf(Path, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/queue-withdrawn/%s.json", Project, Session, Id);
    return Written > 0 && (size_t)Written < MDO_SESSION_PATH_CAPACITY;
}

static bool MdoQueueWithdrawn(const char* Project, const char* Session, const char* Id, bool* Exists)
{
    char Path[MDO_SESSION_PATH_CAPACITY]; xfileinfo Info;
    return MdoQueueWithdrawPath(Path, Project, Session, Id) &&
        MdoHomeExternalStat(Path, Exists, &Info) &&
        (!*Exists || Info.Type == XFILE_TYPE_FILE);
}

/* Attachment DELETE already serialized its reference check. A failed marker
 * write leaves the deleted image missing, so retrying DELETE can acknowledge
 * the durable marker without touching another attachment. */
bool MdoApiQueueDiscardAcknowledged(const char* ProjectId,
    const char* SessionId, const char* Id)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Checked[33];
    MdoQueue Queue;
    size_t Index;
    bool Ok;
    int Written;
    if ( ProjectId == NULL || SessionId == NULL || Id == NULL ||
         !MdoQueueId(xrtStrView(Id), Checked) ) return false;
    Written = snprintf(Path, sizeof(Path), "sessions/%s/%s/queue.json",
        ProjectId, SessionId);
    if ( Written <= 0 || (size_t)Written >= sizeof(Path) ) return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return false;
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, ProjectId, SessionId, &Queue);
    if ( Ok ) {
        Index = MdoQueueDiscardFind(&Queue, Checked);
        if ( Index != SIZE_MAX ) {
            --Queue.DiscardCount;
            if ( Index < Queue.DiscardCount )
                memmove(&Queue.DiscardImages[Index],
                    &Queue.DiscardImages[Index + 1u],
                    (Queue.DiscardCount - Index) *
                    sizeof(Queue.DiscardImages[0]));
            memset(&Queue.DiscardImages[Queue.DiscardCount], 0,
                sizeof(Queue.DiscardImages[0]));
            Ok = MdoQueueWrite(Path, &Queue);
        }
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Ok;
}

static bool MdoQueuePath(MdoApiContext* Context,
    char Path[MDO_SESSION_PATH_CAPACITY], MdoSessionStatus* Status,
    char ProjectId[MDO_PROJECT_ID_CAPACITY],
    char SessionId[MDO_SESSION_ID_CAPACITY])
{
    MdoSession* Session;
    MdoSessionInfo Info;
    xwork_error Error;
    int Written;
    if ( (Context->ParamCount != 2u && Context->ParamCount != 3u) ||
         !MdoQueueCaptureId(Context->Params[0], ProjectId,
            MDO_PROJECT_ID_CAPACITY) ||
         !MdoQueueCaptureId(Context->Params[1], SessionId,
            MDO_SESSION_ID_CAPACITY) ) return false;
    Written = snprintf(Path, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/queue.json", ProjectId, SessionId);
    if ( Written <= 0 || (size_t)Written >= MDO_SESSION_PATH_CAPACITY )
        return false;
    memset(&Error, 0, sizeof(Error));
    Session = MdoSessionLoad(ProjectId, SessionId, &Error);
    if ( Session == NULL ) return false;
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return false;
    }
    MdoSessionRelease(Session);
    *Status = Info.Status;
    return true;
}

static bool MdoQueueReply(MdoApiContext* Context, uint16 Status,
    MdoQueue* Queue)
{
    xvalue* Data = MdoQueueValue(Queue, true);
    MdoQueueRelease(Queue);
    if ( Data == NULL ) return MdoApiReplyError(Context, 503u,
        "queue_unavailable", "The queue response could not be created", NULL);
    /* The snapshot adds admission fields and an envelope to the file data. */
    return MdoApiReplySuccessTakeBounded(Context, Status, Data, NULL,
        MDO_QUEUE_FILE_MAX + 16384u);
}

static bool MdoQueueRunPath(char Path[MDO_SESSION_PATH_CAPACITY],
    const char* ProjectId, const char* SessionId)
{
    int Written;
    if ( ProjectId == NULL || SessionId == NULL ) return false;
    Written = snprintf(Path, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/queue.json", ProjectId, SessionId);
    return Written > 0 && (size_t)Written < MDO_SESSION_PATH_CAPACITY;
}

bool MdoApiQueueContinuationPending(const char* ProjectId, const char* SessionId)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Queue;
    if ( !g_MdoQueueLock || !MdoQueueRunPath(Path, ProjectId, SessionId) ) return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId, MDO_PROJECT_LEASE_SHARED, NULL);
    if ( !Lease ) return false;
    xrtMutexLock(g_MdoQueueLock);
    bool Pending = false;
    if ( MdoQueueRead(Path, ProjectId, SessionId, &Queue) ) {
        Pending = Queue.Managed && !Queue.Paused && Queue.Count &&
            (Queue.Items[0].State == MDO_QUEUE_PENDING || Queue.Items[0].State == MDO_QUEUE_SENDING);
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Pending;
}

void MdoApiQueueFollowRecovery(cstr Project, cstr Session, cstr Run, cstr Previous)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    if (!g_MdoQueueLock || !MdoQueueRunPath(Path, Project, Session)) return;
    xrtMutexLock(g_MdoQueueLock);
    MdoQueue Queue;
    bool Changed = MdoQueueRead(Path, Project, Session, &Queue) && Queue.Count &&
        Queue.Items[0].State == MDO_QUEUE_PENDING && !Queue.CancelRunId[0] &&
        ((Queue.Paused && (!strcmp(Queue.Error, "queue_previous_run_unknown") ||
            !strcmp(Queue.Error, "queue_stopped"))) || (!Queue.Paused && Previous &&
            (!Queue.LastRunId[0] || !strcmp(Queue.LastRunId, Previous))));
    if (Changed) {
        Queue.Paused = false;
        Queue.Error[0] = Queue.CancelRunId[0] = '\0';
        snprintf(Queue.LastRunId, sizeof(Queue.LastRunId), "%s", Run);
        for (size_t i = 0u; i < Queue.Count; ++i) Queue.Items[i].Priority = false;
        Changed = MdoQueueWrite(Path, &Queue);
    }
    MdoQueueRelease(&Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Changed) MdoApiLiveChanged(NULL);
}

static bool MdoQueueRunMatches(const MdoQueueItem* Item, xstrview Prompt,
    const char Attachments[4][33], size_t AttachmentCount)
{
    return Item->State == MDO_QUEUE_SENDING &&
        Item->TextSize == Prompt.Size &&
        (Prompt.Size == 0u ||
         memcmp(Item->Text, Prompt.Data, Prompt.Size) == 0) &&
        Item->AttachmentCount == AttachmentCount &&
        memcmp(Item->Attachments, Attachments,
            sizeof(Item->Attachments)) == 0;
}

MdoApiQueueRunStatus MdoApiQueueRunPrepare(const char* ProjectId,
    const char* SessionId, const char* Id, xstrview Prompt,
    const char Attachments[4][33], size_t AttachmentCount,
    MdoApiProfile* Profile)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Queue;
    MdoApiQueueRunStatus Result = MDO_API_QUEUE_RUN_UNAVAILABLE;
    size_t Index;
    if ( Profile != NULL ) memset(Profile, 0, sizeof(*Profile));
    if ( !MdoQueueRunPath(Path, ProjectId, SessionId) || Id == NULL ||
         Attachments == NULL || Profile == NULL ) return Result;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return MDO_API_QUEUE_RUN_UNAVAILABLE;
    xrtMutexLock(g_MdoQueueLock);
    if ( MdoQueueRead(Path, ProjectId, SessionId, &Queue) ) {
        Index = MdoQueueFind(&Queue, Id);
        Result = MDO_API_QUEUE_RUN_CONFLICT;
        if ( Index != SIZE_MAX && (!Queue.Managed || Index == 0u) ) {
            const MdoQueueItem* Item = &Queue.Items[Index];
            if ( MdoQueueRunMatches(Item, Prompt, Attachments,
                    AttachmentCount) ) {
                bool Exists;
                char RunId[MDO_RUN_ID_CAPACITY];
                if ( !MdoQueueReceiptRead(ProjectId, SessionId, Id,
                        &Exists, RunId) )
                    Result = MDO_API_QUEUE_RUN_UNAVAILABLE;
                else {
                    Result = Item->RunId[0] != '\0' ||
                        (Exists && RunId[0] != '\0') ?
                        MDO_API_QUEUE_RUN_ACCEPTED :
                        (Exists ? MDO_API_QUEUE_RUN_STARTING :
                        MDO_API_QUEUE_RUN_READY);
                    if ( Result == MDO_API_QUEUE_RUN_READY )
                        *Profile = Item->Profile;
                }
            }
        } else {
            bool Exists;
            char RunId[MDO_RUN_ID_CAPACITY];
            if ( MdoQueueReceiptRead(ProjectId, SessionId, Id,
                    &Exists, RunId) ) {
                if ( Exists ) Result = RunId[0] != '\0' ?
                    MDO_API_QUEUE_RUN_ACCEPTED : MDO_API_QUEUE_RUN_STARTING;
            } else Result = MDO_API_QUEUE_RUN_UNAVAILABLE;
        }
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Result;
}

MdoApiQueueRunStatus MdoApiQueueRunClaim(const char* ProjectId,
    const char* SessionId, const char* Id, xstrview Prompt,
    const char Attachments[4][33], size_t AttachmentCount,
    const MdoApiProfile* ExpectedProfile)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Queue;
    MdoApiQueueRunStatus Result = MDO_API_QUEUE_RUN_UNAVAILABLE;
    size_t Index;
    bool Exists;
    char RunId[MDO_RUN_ID_CAPACITY];
    if ( !MdoQueueRunPath(Path, ProjectId, SessionId) || Id == NULL ||
         Attachments == NULL || ExpectedProfile == NULL ) return Result;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return MDO_API_QUEUE_RUN_UNAVAILABLE;
    xrtMutexLock(g_MdoQueueLock);
    if ( MdoQueueRead(Path, ProjectId, SessionId, &Queue) ) {
        Index = MdoQueueFind(&Queue, Id);
        Result = MDO_API_QUEUE_RUN_CONFLICT;
        if ( Index != SIZE_MAX && (!Queue.Managed || Index == 0u) &&
             MdoQueueRunMatches(&Queue.Items[Index], Prompt, Attachments,
                AttachmentCount) &&
             MdoApiProfileEqual(&Queue.Items[Index].Profile,
                ExpectedProfile) ) {
            if ( MdoQueueReceiptRead(ProjectId, SessionId, Id,
                    &Exists, RunId) ) {
                Result = Queue.Items[Index].RunId[0] != '\0' ||
                    (Exists && RunId[0] != '\0') ?
                    MDO_API_QUEUE_RUN_ACCEPTED :
                    (Exists ? MDO_API_QUEUE_RUN_STARTING :
                    (MdoQueueReceiptClaim(ProjectId, SessionId, Id) ?
                        MDO_API_QUEUE_RUN_READY :
                        MDO_API_QUEUE_RUN_UNAVAILABLE));
            } else Result = MDO_API_QUEUE_RUN_UNAVAILABLE;
        }
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Result;
}

bool MdoApiQueueRunReleaseClaim(const char* ProjectId,
    const char* SessionId, const char* Id)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char RunId[MDO_RUN_ID_CAPACITY];
    bool Exists;
    bool Ok = false;
    if ( Id == NULL || !MdoQueueReceiptPath(Path, ProjectId,
            SessionId, Id) ) return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return false;
    xrtMutexLock(g_MdoQueueLock);
    if ( MdoQueueReceiptRead(ProjectId, SessionId, Id,
            &Exists, RunId) && Exists && RunId[0] == '\0' )
        Ok = MdoHomeRemove(Path, false);
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Ok;
}

bool MdoApiQueueRunBind(const char* ProjectId, const char* SessionId,
    const char* Id, xstrview Prompt, const char Attachments[4][33],
    size_t AttachmentCount, const char* RunId)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Queue;
    size_t Index;
    bool Ok = false;
    char ValidRunId[MDO_RUN_ID_CAPACITY];
    if ( !MdoQueueRunPath(Path, ProjectId, SessionId) || Id == NULL ||
         Attachments == NULL || RunId == NULL ||
         !MdoQueueRunId(xrtStrView(RunId), ValidRunId) ) return false;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(ProjectId,
        MDO_PROJECT_LEASE_SHARED, NULL);
    if ( Lease == NULL ) return false;
    xrtMutexLock(g_MdoQueueLock);
    if ( MdoQueueRead(Path, ProjectId, SessionId, &Queue) ) {
        Index = MdoQueueFind(&Queue, Id);
        if ( Index != SIZE_MAX &&
             MdoQueueRunMatches(&Queue.Items[Index], Prompt, Attachments,
                AttachmentCount) &&
             (Queue.Items[Index].RunId[0] == '\0' ||
              strcmp(Queue.Items[Index].RunId, RunId) == 0) &&
             MdoQueueReceiptWrite(ProjectId, SessionId, Id, RunId) ) {
            memcpy(Queue.Items[Index].RunId, RunId, strlen(RunId) + 1u);
            Ok = MdoQueueWrite(Path, &Queue);
        } else if ( Index == SIZE_MAX || Queue.Items[Index].State == MDO_QUEUE_CANCELLED ) {
            /* A second page may remove the item while its run starts. The
             * durable claim still belongs to this start and must acquire
             * the resulting run ID. */
            bool Exists;
            char ReceiptRunId[MDO_RUN_ID_CAPACITY];
            Ok = MdoQueueReceiptRead(ProjectId, SessionId, Id,
                &Exists, ReceiptRunId) && Exists &&
                MdoQueueReceiptWrite(ProjectId, SessionId, Id, RunId);
        }
        MdoQueueRelease(&Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoProjectLeaseRelease(Lease);
    return Ok;
}

bool MdoApiQueueRoute(MdoApiContext* Context)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char Id[MDO_QUEUE_ID_SIZE + 1u];
    MdoSessionStatus SessionStatus;
    MdoQueue Queue;
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    xstrview IdView = { 0 };
    xstrview Text = { 0 };
    char Attachments[4][33] = {{ 0 }};
    size_t AttachmentCount = 0u;
    MdoApiProfile Profile = { 0 };
    bool First = false;
    bool Priority = false;
    bool Stage = false;
    bool HoldForEdit = false;
    bool ResumeStopped = false;
    bool Managed = false;
    bool Add = Context->Request->head->MethodCode == XHTTP_METHOD_POST;
    bool Ok;
    bool AttachmentLocked = false;
    bool Duplicate = false;
    bool Full = false;
    bool DocumentTooLarge = false;
    bool Consumed = false;
    size_t Index = SIZE_MAX;

    if ( !MdoQueuePath(Context, Path, &SessionStatus,
            ProjectId, SessionId) )
        return MdoApiReplyError(Context, 404u, "session_not_found",
            "The requested session does not exist", NULL);
    if ( Add ) {
        if ( SessionStatus != MDO_SESSION_ACTIVE )
            return MdoApiReplyError(Context, 409u, "session_state_conflict",
                "The session must be active before queueing a prompt", NULL);
        BodyStatus = MdoApiJsonBodyReadBounded(Context, &Body,
            MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES);
        if ( BodyStatus != MDO_API_BODY_OK )
            return MdoApiReplyBodyError(Context, BodyStatus);
        {
            const xvalue* References = xrtValueObjectGet(Body.Value,
                XRT_STR_LITERAL("attachments"));
            const xvalue* PriorityValue = xrtValueObjectGet(Body.Value,
                XRT_STR_LITERAL("priority"));
            const xvalue* StageValue = xrtValueObjectGet(Body.Value,
                XRT_STR_LITERAL("stage"));
            const xvalue* ProfileValue = xrtValueObjectGet(Body.Value,
                XRT_STR_LITERAL("profile"));
            const xvalue* ManagedValue = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("managed"));
            const xvalue* HoldValue = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("hold_for_edit"));
            const xvalue* ResumeValue = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("resume_stopped"));
            Ok = xrtValueType(Body.Value) == XVALUE_OBJECT &&
                xrtValueCount(Body.Value) == (References == NULL ? 3u : 4u) +
                    (PriorityValue == NULL ? 0u : 1u) +
                    (StageValue == NULL ? 0u : 1u) +
                    (ProfileValue == NULL ? 0u : 1u) + (ManagedValue == NULL ? 0u : 1u) +
                    (HoldValue == NULL ? 0u : 1u) + (ResumeValue == NULL ? 0u : 1u) &&
                MdoQueueString(Body.Value, "id", &IdView) &&
                MdoQueueString(Body.Value, "text", &Text) &&
                MdoQueueBool(Body.Value, "first", &First) &&
                (ManagedValue == NULL || MdoQueueBool(Body.Value, "managed", &Managed)) &&
                (PriorityValue == NULL ||
                 MdoQueueBool(Body.Value, "priority", &Priority)) &&
                (StageValue == NULL ||
                 MdoQueueBool(Body.Value, "stage", &Stage)) &&
                (HoldValue == NULL || (MdoQueueBool(Body.Value, "hold_for_edit", &HoldForEdit) && Stage)) &&
                (ResumeValue == NULL || (MdoQueueBool(Body.Value, "resume_stopped", &ResumeStopped) && Managed && !Stage)) &&
                (ProfileValue == NULL ||
                 (MdoApiProfileRead(ProfileValue, &Profile) &&
                  Profile.Present)) &&
                MdoQueueId(IdView, Id) &&
                (References == NULL ||
                 MdoAttachmentIdsRead(References, Attachments,
                    &AttachmentCount)) &&
                MdoQueueText(Text, AttachmentCount != 0u);
        }
        if ( Ok && AttachmentCount ) {
            AttachmentLocked = MdoApiAttachmentLock();
            if ( !AttachmentLocked ) {
                MdoApiJsonBodyUnit(&Body);
                return MdoApiReplyError(Context, 503u, "attachment_unavailable",
                    "Attachment storage is unavailable", NULL);
            }
            Ok = MdoAttachmentIdsExist(ProjectId, SessionId, Attachments, AttachmentCount);
        }
        if ( !Ok ) {
            if ( AttachmentLocked ) MdoApiAttachmentUnlock();
            MdoApiJsonBodyUnit(&Body);
            return MdoApiReplyError(Context, 422u, "queue_item_invalid",
                "Expected a bounded prompt, item ID and first flag", NULL);
        }
    }
    char Predecessor[MDO_RUN_ID_CAPACITY] = {0};
    if ( Add && Managed ) {
        MdoRunInfo Run = {0}; Run.Size = sizeof(Run);
        if ( MdoRunGetActive(ProjectId, SessionId, &Run) )
            snprintf(Predecessor, sizeof(Predecessor), "%s", Run.Id);
    }
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, ProjectId, SessionId, &Queue);
    if ( Ok && Add ) {
        bool Cancelled = false;
        Ok = MdoQueueCancelled(ProjectId, SessionId, Id, &Cancelled);
        Consumed = Cancelled;
        Index = MdoQueueFind(&Queue, Id);
        if ( Ok && !Consumed && Index != SIZE_MAX ) {
            Duplicate = Queue.Items[Index].TextSize != Text.Size ||
                (Text.Size != 0u &&
                 memcmp(Queue.Items[Index].Text, Text.Data, Text.Size) != 0) ||
                Queue.Items[Index].AttachmentCount != AttachmentCount ||
                Queue.Items[Index].Priority != Priority ||
                memcmp(Queue.Items[Index].Attachments, Attachments,
                    sizeof(Attachments)) != 0 ||
                !MdoApiProfileEqual(&Queue.Items[Index].Profile,
                    &Profile);
        } else if ( Ok && !Consumed ) {
            char RunId[MDO_RUN_ID_CAPACITY];
            Ok = MdoQueueReceiptRead(ProjectId, SessionId, Id,
                &Consumed, RunId);
            if ( Ok && !Consumed ) Ok = MdoQueueWithdrawn(ProjectId, SessionId, Id, &Consumed);
            if ( Ok && !Consumed ) {
                Full = Queue.Count >= MDO_QUEUE_MAX_ITEMS;
                if ( Managed && (!Queue.Count || (MdoQueueIdleForGoal(&Queue) && !Queue.Paused) ||
                    (ResumeStopped && Queue.Paused && !strcmp(Queue.Error, "queue_stopped"))) ) {
                    Queue.Paused = false; Queue.Error[0] = '\0';
                    /* Preserve the current predecessor even when it finishes
                     * before the dispatcher next scans this new queue. */
                    snprintf(Queue.LastRunId, sizeof(Queue.LastRunId), "%s", Predecessor);
                    Queue.CancelRunId[0] = '\0';
                }
                Queue.Managed = Queue.Managed || Managed;
                if ( !Full ) {
                    Ok = MdoQueueInsert(&Queue, Id, Text,
                        Attachments, AttachmentCount, First, Priority,
                        Stage ? MDO_QUEUE_STAGED : MDO_QUEUE_PENDING,
                        &Profile);
                    if ( Ok ) {
                        Queue.Items[MdoQueueFind(&Queue, Id)].HoldForEdit = HoldForEdit;
                        Ok = MdoQueueWriteWithLimitStatus(Path, &Queue, &DocumentTooLarge);
                    }
                }
            }
        }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if ( AttachmentLocked ) MdoApiAttachmentUnlock();
    if ( Add ) MdoApiJsonBodyUnit(&Body);
    if ( DocumentTooLarge ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        413u, "input_document_too_large", "Session input storage capacity exceeded", NULL); }
    if ( !Ok ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        503u, "queue_unavailable", "The queue could not be read or saved", NULL); }
    if ( Add && Index == SIZE_MAX && !Duplicate && !Full && !Consumed ) {
        /* Queue admission can race a very fast run. Only the actual root start
         * clears its previous result; admission must not erase a later finish. */
        (void)MdoSessionRecordActivity(ProjectId, SessionId, true, MDO_SESSION_OUTCOME_KEEP);
    }
    if ( Duplicate || Full || Consumed ) {
        MdoQueueRelease(&Queue);
        return MdoApiReplyError(Context, Full ? 422u : 409u,
            Consumed ? "queue_item_consumed" :
                (Duplicate ? "queue_id_conflict" : "queue_full"),
            Consumed ? "This queue item already started a run" :
                (Duplicate ? "The queue item ID already has different text" :
                    "The queue has reached its item limit"), NULL);
    }
    return MdoQueueReply(Context, Add && Index == SIZE_MAX ? 201u : 200u,
        &Queue);
}

/* Record cleanup before a draft drops its last image reference. A crash
 * after that draft write leaves this ID in queue.json for the next page to
 * retry. Attachment DELETE still checks every reference before removing it. */
bool MdoApiQueueDiscardRoute(MdoApiContext* Context)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char Id[33];
    MdoSessionStatus SessionStatus;
    MdoQueue Queue;
    const xhttp1head* Head = Context->Request->head;
    bool Ok;
    bool Full = false;
    if ( Context->ParamCount != 3u ||
         !MdoQueuePath(Context, Path, &SessionStatus,
            ProjectId, SessionId) ||
         !MdoQueueId(Context->Params[2], Id) )
        return MdoApiReplyError(Context, 404u, "attachment_not_found",
            "The requested session or image does not exist", NULL);
    if ( ((Head->Flags & (uint32)XHTTP1_CONTENT_LENGTH) != 0u &&
          Head->ContentLength != 0u) ||
         (Head->Flags & (uint32)XHTTP1_TRANSFER_ENCODING) != 0u )
        return MdoApiReplyError(Context, 400u, "body_not_allowed",
            "This operation does not accept a request body", NULL);
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, ProjectId, SessionId, &Queue);
    if ( Ok && MdoQueueDiscardFind(&Queue, Id) == SIZE_MAX ) {
        Full = !MdoQueueDiscardAdd(&Queue, Id);
        if ( !Full ) Ok = MdoQueueWrite(Path, &Queue);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if ( !Ok ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        503u, "queue_unavailable", "Image cleanup could not be recorded",
        NULL); }
    if ( Full ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        507u, "queue_cleanup_full",
        "Too many images are awaiting cleanup", NULL); }
    return MdoQueueReply(Context, 200u, &Queue);
}

#include "queue_lifecycle.inc.c"

bool MdoApiQueueItemRoute(MdoApiContext* Context)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char Id[MDO_QUEUE_ID_SIZE + 1u];
    MdoSessionStatus SessionStatus;
    MdoQueue Queue;
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    xstrview StateView;
    MdoQueueState NextState = MDO_QUEUE_PENDING;
    bool Change = Context->Request->head->MethodCode == XHTTP_METHOD_PUT;
    bool Read = Context->Request->head->MethodCode == XHTTP_METHOD_GET ||
        Context->Request->head->MethodCode == XHTTP_METHOD_HEAD;
    bool Ok;
    bool Conflict = false;
    bool CleanupFull = false;
    size_t Index;

    if ( !MdoQueuePath(Context, Path, &SessionStatus,
            ProjectId, SessionId) ||
         Context->ParamCount != 3u ||
         !MdoQueueId(Context->Params[2], Id) )
        return MdoApiReplyError(Context, 404u, "queue_item_not_found",
            "The queue item does not exist", NULL);
    if ( Read ) {
        return MdoQueueStatusReply(Context, ProjectId, SessionId, Id);
    }
    if ( Change ) {
        if ( SessionStatus != MDO_SESSION_ACTIVE )
            return MdoApiReplyError(Context, 409u, "session_state_conflict",
                "The session must be active to update its queue", NULL);
        BodyStatus = MdoApiJsonBodyRead(Context, &Body);
        if ( BodyStatus != MDO_API_BODY_OK )
            return MdoApiReplyBodyError(Context, BodyStatus);
        Ok = xrtValueType(Body.Value) == XVALUE_OBJECT &&
            xrtValueCount(Body.Value) == 1u &&
            MdoQueueString(Body.Value, "state", &StateView) &&
            MdoQueueParseState(StateView, false, &NextState);
        MdoApiJsonBodyUnit(&Body);
        if ( !Ok ) return MdoApiReplyError(Context, 422u,
            "queue_state_invalid", "Expected pending or sending state", NULL);
    } else {
        const xhttp1head* Head = Context->Request->head;
        if ( ((Head->Flags & (uint32)XHTTP1_CONTENT_LENGTH) != 0u &&
              Head->ContentLength != 0u) ||
             (Head->Flags & (uint32)XHTTP1_TRANSFER_ENCODING) != 0u )
            return MdoApiReplyError(Context, 400u, "body_not_allowed",
                "This operation does not accept a request body", NULL);
    }
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, ProjectId, SessionId, &Queue);
    if ( Ok ) {
        Index = MdoQueueFind(&Queue, Id);
        if ( Change ) {
            Conflict = Index == SIZE_MAX ||
                Queue.Items[Index].HoldForEdit ||
                !((Queue.Items[Index].State == MDO_QUEUE_STAGED &&
                   NextState == MDO_QUEUE_PENDING) ||
                  (Queue.Items[Index].State == MDO_QUEUE_PENDING &&
                   NextState == MDO_QUEUE_SENDING) ||
                  (Queue.Items[Index].State == MDO_QUEUE_SENDING &&
                   Queue.Items[Index].RunId[0] == '\0' &&
                   NextState == MDO_QUEUE_PENDING));
            if ( !Conflict && Queue.Items[Index].State == MDO_QUEUE_SENDING ) {
                bool ReceiptExists;
                char ReceiptRunId[MDO_RUN_ID_CAPACITY];
                Ok = MdoQueueReceiptRead(ProjectId, SessionId, Id,
                    &ReceiptExists, ReceiptRunId);
                Conflict = Ok && ReceiptExists;
            }
            if ( !Conflict ) {
                Queue.Items[Index].State = NextState;
                Ok = MdoQueueWrite(Path, &Queue);
            }
        } else if ( Index != SIZE_MAX &&
                    (Queue.Items[Index].State == MDO_QUEUE_EDITING ||
                     (Queue.Managed && (Queue.Items[Index].State == MDO_QUEUE_SENDING ||
                        Queue.Items[Index].Priority) && !Queue.Paused))) {
            Conflict = true;
        } else if ( Index != SIZE_MAX ) {
            if ( Queue.Items[Index].RunId[0] != '\0' )
                Ok = MdoQueueReceiptWrite(ProjectId, SessionId, Id,
                    Queue.Items[Index].RunId);
            if ( Ok && Queue.Items[Index].RunId[0] == '\0' &&
                 !Queue.Items[Index].StartClaimed ) {
                size_t ImageIndex;
                for ( ImageIndex = 0u;
                      ImageIndex < Queue.Items[Index].AttachmentCount;
                      ++ImageIndex )
                    if ( !MdoQueueDiscardAdd(&Queue,
                            Queue.Items[Index].Attachments[ImageIndex]) ) {
                        CleanupFull = true;
                        break;
                    }
            }
            if ( Ok && !CleanupFull ) {
                xrtFree(Queue.Items[Index].Text);
                if ( Index + 1u < Queue.Count )
                    memmove(&Queue.Items[Index], &Queue.Items[Index + 1u],
                        (Queue.Count - Index - 1u) * sizeof(Queue.Items[0]));
                Queue.Count--;
                memset(&Queue.Items[Queue.Count], 0, sizeof(Queue.Items[0]));
                Ok = MdoQueueWrite(Path, &Queue);
            }
        }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if ( !Ok ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        503u, "queue_unavailable", "The queue could not be read or saved", NULL); }
    if ( CleanupFull ) { MdoQueueRelease(&Queue); return MdoApiReplyError(
        Context, 507u, "queue_cleanup_full",
        "Too many cancelled images are awaiting cleanup", NULL); }
    if ( Conflict ) { MdoQueueRelease(&Queue); return MdoApiReplyError(Context,
        409u, "queue_state_conflict", "The queue item changed state", NULL); }
    return MdoQueueReply(Context, 200u, &Queue);
}

#include "queue_actions.inc.c"
#include "goal.inc.c"
#include "queue_dispatch.inc.c"

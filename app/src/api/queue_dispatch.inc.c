#include "../../include/mdo/update.h"
#include "../sessions/internal.h"

static xthread* g_MdoQueueThread;
static xatomic32 g_MdoQueueStopping;

static void MdoQueueResponseUnit(MdoApplicationResponse* Response)
{
    xrtFree(Response->Body); xrtFree(Response->ContentType); xrtFree(Response->Revision);
    memset(Response, 0, sizeof(*Response));
}

static bool MdoQueueDispatchPaths(cstr Project, cstr Session,
    char Path[MDO_SESSION_PATH_CAPACITY], bool* QueueExists, bool* GoalExists)
{
    char GoalPath[MDO_SESSION_PATH_CAPACITY];
    xfileinfo Stored;
    return MdoQueueRunPath(Path, Project, Session) &&
        MdoGoalPath(GoalPath, Project, Session) &&
        MdoHomeExternalStat(Path, QueueExists, &Stored) &&
        MdoHomeExternalStat(GoalPath, GoalExists, &Stored);
}

static bool MdoQueueDispatchSession(const MdoSessionInfo* Session)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    bool QueueExists = false, GoalExists = false;
    if (!MdoQueueDispatchPaths(Session->ProjectId, Session->Id, Path, &QueueExists, &GoalExists)) return true;
    if (!QueueExists && !GoalExists) return false;
    MdoQueue Queue;
    MdoRunInfo Active = {0}, Last = {0};
    xwork_error Error;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(Session->ProjectId, MDO_PROJECT_LEASE_SHARED, NULL);
    if ( !Lease ) return true;
    bool RetryQueue = false, RetryGoal = false;
    Active.Size = sizeof(Active);
    (void)MdoRunGetActive(Session->ProjectId, Session->Id, &Active);
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if ( !Ok ) { RetryQueue = true; goto done; }
    for ( size_t i = 0u; i < Queue.Count; ++i ) if ( Queue.Items[i].State == MDO_QUEUE_EDITING ) {
        (void)MdoQueueFinishEdit(Session->ProjectId, Session->Id, &Queue.Items[i]);
        RetryQueue = true;
        MdoQueueRelease(&Queue); goto done;
    }
    if (GoalExists && !Active.Id[0])
        MdoGoalDispatch(Session, !Queue.Count && !Queue.Paused, Queue.CancelRunId);
    if (!Queue.Managed || !Queue.Count || Queue.Paused ||
        (Queue.Items[0].State != MDO_QUEUE_SENDING && Queue.Items[0].State != MDO_QUEUE_PENDING)) {
        MdoQueueRelease(&Queue); goto done;
    }
    /* Refresh after reading run state. All changes below are under the same
     * queue lock as reorder, extraction and HTTP run claims. */
    MdoQueueRelease(&Queue);
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Queue);
    if ( !Ok || !Queue.Managed || !Queue.Count || Queue.Paused ) {
        RetryQueue = !Ok;
        xrtMutexUnlock(g_MdoQueueLock); MdoQueueRelease(&Queue); goto done;
    }
    MdoQueueItem* Head = &Queue.Items[0];
    uint64 Revision = Queue.Revision;
    bool Start = false;
    MdoSessionOutcome Outcome = MDO_SESSION_OUTCOME_KEEP;
    char Cancel[MDO_RUN_ID_CAPACITY] = {0};
    if ( Head->State == MDO_QUEUE_SENDING && Head->RunId[0] ) {
        uint64 Input = 0u;
        if (MdoQueueInputAnchor(Session->ProjectId, Session->Id, Head->Id, &Input) && Input) {
            snprintf(Queue.LastRunId, sizeof(Queue.LastRunId), "%s", Head->RunId);
            Queue.CancelRunId[0] = '\0';
            MdoQueueRemove(&Queue, 0u); (void)MdoQueueWrite(Path, &Queue);
        } else if (!Active.Id[0]) {
            Queue.Paused = true; snprintf(Queue.Error, sizeof(Queue.Error), "queue_confirmation_pending");
            (void)MdoQueueWrite(Path, &Queue);
        }
    } else if ( Head->State == MDO_QUEUE_SENDING ) {
        bool Exists = false; char Run[MDO_RUN_ID_CAPACITY], Reserved[MDO_RUN_ID_CAPACITY];
        MdoRunInfo Preparing = {0}; Preparing.Size = sizeof(Preparing);
        bool Read = MdoQueueReceiptReadEx(Session->ProjectId, Session->Id, Head->Id, &Exists, Run, Reserved, NULL);
        bool Owned = Read && Exists && (!Reserved[0] ||
            (MdoRunGetInfo(Reserved, &Preparing) && !Preparing.Terminal));
        if (!Owned && !Active.Id[0]) {
            Queue.Paused = true;
            snprintf(Queue.Error, sizeof(Queue.Error), "queue_confirmation_pending");
            (void)MdoQueueWrite(Path, &Queue);
        }
    } else if ( Head->State == MDO_QUEUE_PENDING ) {
        if ( Active.Id[0] ) {
            bool Changed = strcmp(Queue.LastRunId, Active.Id) != 0;
            snprintf(Queue.LastRunId, sizeof(Queue.LastRunId), "%s", Active.Id);
            if ( Head->Priority && !Active.CancelRequested ) {
                if ( Queue.CancelRunId[0] && strcmp(Queue.CancelRunId, Active.Id) ) {
                    Queue.Paused = true;
                    snprintf(Queue.Error, sizeof(Queue.Error), "queue_run_changed");
                } else {
                    snprintf(Queue.CancelRunId, sizeof(Queue.CancelRunId), "%s", Active.Id);
                    snprintf(Cancel, sizeof(Cancel), "%s", Active.Id);
                }
                Changed = true;
            }
            if ( Changed ) {
                if ( !MdoQueueWrite(Path, &Queue) ) Cancel[0] = '\0';
                else if ( Queue.Paused ) Outcome = MDO_SESSION_OUTCOME_FAILED;
            }
        } else {
            Last.Size = sizeof(Last);
            bool Found = Queue.LastRunId[0] && MdoRunGetInfo(Queue.LastRunId, &Last);
            if ( Queue.LastRunId[0] && (!Found || !Last.Terminal ||
                 ((Last.State == XWORK_RUN_CANCELLED || Last.CancelRequested) && !Head->Priority)) ) {
                Queue.Paused = true;
                snprintf(Queue.Error, sizeof(Queue.Error), "%s", !Found ? "queue_previous_run_unknown" :
                    Last.State == XWORK_RUN_CANCELLED || Last.CancelRequested ? "queue_stopped" : "queue_previous_run_failed");
                if ( MdoQueueWrite(Path, &Queue) ) Outcome = !strcmp(Queue.Error, "queue_stopped") ?
                    MDO_SESSION_OUTCOME_CANCELLED : MDO_SESSION_OUTCOME_FAILED;
            } else {
                Head->State = MDO_QUEUE_SENDING;
                Queue.LastRunId[0] = '\0';
                Start = MdoQueueWrite(Path, &Queue);
            }
        }
    }
    RetryQueue = !Queue.Paused && Queue.Count != 0u;
    xrtMutexUnlock(g_MdoQueueLock);
    if ( Outcome != MDO_SESSION_OUTCOME_KEEP )
        (void)MdoSessionRecordActivity(Session->ProjectId, Session->Id, false, Outcome);
    if ( Cancel[0] ) { MdoRunInfo Info = {0}; Info.Size = sizeof(Info); (void)MdoRunCancel(Cancel, &Info, &Error); }
    if ( Start ) {
        /* Reuse the complete production start path: image capability/ownership,
         * profile, exact queue claim, prepared receipt and uncertain admission. */
        xvalue* Body = xrtValueObject();
        bool Built = Body && MdoApiValueSetString(Body, "prompt", Head->Text) &&
            MdoApiValueSetString(Body, "queue_item_id", Head->Id) &&
            (!Head->AttachmentCount || MdoAttachmentIdsWriteValue(Body, Head->Attachments, Head->AttachmentCount));
        xhttp1head Http = {0}; Http.MethodCode = XHTTP_METHOD_POST;
        xhttpfield ContentType = { XRT_STR_LITERAL("Content-Type"), XRT_STR_LITERAL("application/json") };
        Http.Fields = &ContentType; Http.FieldCount = 1u;
        XS_HttpReq Request = {0}; Request.head = &Http;
        MdoApplicationResponse Response = {0};
        MdoApiContext Context = {0}; Context.Request = &Request;
        Context.ParamCount = 2u; Context.Params[0] = xrtStrView(Session->ProjectId);
        Context.Params[1] = xrtStrView(Session->Id); Context.ApplicationBody = Body;
        Context.ApplicationResponse = &Response;
        if ( Built ) (void)MdoApiRunStartRoute(&Context);
        xvalue* Reply = Response.Body ? xrtJsonParse(xrtStrViewN(Response.Body, Response.Bytes)) : NULL;
        const xvalue* Data = xrtValueObjectGet(Reply, XRT_STR_LITERAL("data"));
        const xvalue* Failure = xrtValueObjectGet(Reply, XRT_STR_LITERAL("error"));
        xstrview Code = {0}, RunId = {0};
        (void)MdoQueueString(Failure, "code", &Code);
        (void)MdoQueueString(Data, "id", &RunId);
        xrtMutexLock(g_MdoQueueLock);
        MdoQueue After;
        bool Blocked = false;
        if ( MdoQueueRead(Path, Session->ProjectId, Session->Id, &After) ) {
            size_t Index = MdoQueueFind(&After, Head->Id);
            if ( Index != SIZE_MAX && After.Items[Index].State == MDO_QUEUE_SENDING ) {
                MdoQueueItem* Sent = &After.Items[Index];
                if ( Response.Status == 202u && Sent->RunId[0] && RunId.Size ) {
                    snprintf(After.LastRunId, sizeof(After.LastRunId), "%s", Sent->RunId);
                    After.CancelRunId[0] = '\0';
                    uint64 Input = 0u;
                    if (MdoQueueInputAnchor(Session->ProjectId, Session->Id, Sent->Id, &Input) && Input)
                        MdoQueueRemove(&After, Index);
                } else if ( Code.Size == 12u && !memcmp(Code.Data, "session_busy", 12u) && !Sent->StartClaimed )
                    Sent->State = MDO_QUEUE_PENDING;
                else {
                    After.Paused = true;
                    if ( !Sent->StartClaimed && !Sent->RunId[0] ) Sent->State = MDO_QUEUE_PENDING;
                    snprintf(After.Error, sizeof(After.Error), "%.*s", (int)(Code.Size ? Code.Size : 17u),
                        Code.Size ? Code.Data : "queue_unavailable");
                }
                Blocked = MdoQueueWrite(Path, &After) && After.Paused;
            }
            MdoQueueRelease(&After);
        }
        xrtMutexUnlock(g_MdoQueueLock);
        if ( Blocked ) (void)MdoSessionRecordActivity(Session->ProjectId, Session->Id, false, MDO_SESSION_OUTCOME_FAILED);
        xrtValueRelease(Reply); xrtValueRelease(Body); MdoQueueResponseUnit(&Response);
        MdoApiLiveChanged(NULL);
    }
    if ( Queue.Revision != Revision ) MdoApiLiveChanged(NULL);
    MdoQueueRelease(&Queue);
done:
    if (GoalExists) {
        MdoGoal Goal;
        xrtMutexLock(g_MdoQueueLock);
        RetryGoal = !MdoGoalRead(Session->ProjectId, Session->Id, &Goal) ||
            Goal.Run[0] || Goal.Status == MDO_GOAL_ACTIVE || MdoGoalRecoverable(&Goal);
        xrtMutexUnlock(g_MdoQueueLock);
    }
    MdoProjectLeaseRelease(Lease);
    return RetryQueue || RetryGoal;
}

static bool MdoQueueHasWork(cstr Project, cstr Session)
{
    bool QueueExists = false, GoalExists = false;
    char Path[MDO_SESSION_PATH_CAPACITY];
    return !MdoQueueDispatchPaths(Project, Session, Path, &QueueExists, &GoalExists) ||
        QueueExists || GoalExists;
}

static void MdoQueueDiscover(void)
{
    MdoSessionCatalog* Catalog = MdoSessionsPendingCatalog(MdoQueueHasWork);
    if (!Catalog) {
        xrtMutexLock(g_MdoQueueWakeLock);
        g_MdoQueueRescan = true;
        xrtMutexUnlock(g_MdoQueueWakeLock);
        return;
    }
    for (size_t i = 0u; i < MdoSessionCatalogCount(Catalog) &&
        !xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE); ++i) {
        MdoSessionInfo Session = {0}; Session.Size = sizeof(Session);
        if (MdoSessionCatalogAt(Catalog, i, &Session))
            MdoQueueSchedule(Session.ProjectId, Session.Id, false);
    }
    MdoSessionCatalogRelease(Catalog);
}

static int32 MdoQueueThread(ptr User)
{
    (void)User;
    uint64 Discovered = 0u;
    while ( !xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE) ) {
        xrtMutexLock(g_MdoQueueWakeLock);
        if (!g_MdoQueuePending) (void)xrtCondWaitFor(g_MdoQueueChanged, g_MdoQueueWakeLock, 250u);
        g_MdoQueuePending = false;
        xrtMutexUnlock(g_MdoQueueWakeLock);
        if (xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE)) break;
        if ( MdoUpdateInstalling() || MdoUpdateBlocked() ) continue;
        /* Participate in purge/restore admission just like an HTTP writer. */
        char Token[MDO_API_WRITE_TOKEN_CAPACITY];
        if ( !MdoApiWriteToken(Token) ) continue;
        xhttpfield Field = { XRT_STR_LITERAL("X-Mdo-Write-Token"), xrtStrView(Token) };
        xhttp1head Head = {0}; Head.Fields = &Field; Head.FieldCount = 1u;
        XS_HttpReq Request = {0}; Request.head = &Head;
        MdoApplicationResponse Response = {0};
        MdoApiContext Gate = {0}; Gate.Request = &Request; Gate.ApplicationResponse = &Response;
        if ( MdoApiWriteEnter(&Gate, false, false) ) {
            uint64 Revision = MdoSessionDispatchRevision();
            xrtMutexLock(g_MdoQueueWakeLock);
            bool Rescan = g_MdoQueueRescan;
            g_MdoQueueRescan = false;
            xrtMutexUnlock(g_MdoQueueWakeLock);
            if (Rescan || Discovered != Revision) {
                MdoQueueDiscover();
                Discovered = Revision;
            }
            MdoQueueWork* Batch;
            MdoQueueWork* Tail = NULL;
            size_t Count = 0u;
            xrtMutexLock(g_MdoQueueWakeLock);
            Batch = g_MdoQueueWork;
            while (g_MdoQueueWork && Count < 32u) {
                Tail = g_MdoQueueWork;
                g_MdoQueueWork = g_MdoQueueWork->Next;
                ++Count;
            }
            if (Tail) Tail->Next = NULL;
            xrtMutexUnlock(g_MdoQueueWakeLock);
            for (MdoQueueWork* Work = Batch; Work;) {
                MdoQueueWork* Next = Work->Next;
                xwork_error Error;
                MdoSession* Stored = MdoSessionLoad(Work->Project, Work->Session, &Error);
                MdoSessionInfo Session = {0}; Session.Size = sizeof(Session);
                bool Active = Stored && MdoSessionGetInfo(Stored, &Session) && Session.Status == MDO_SESSION_ACTIVE;
                bool RetryLoad = false;
                if (!Stored && (Error.eCode == XWORK_ERROR_IO || Error.eCode == XWORK_ERROR_OUT_OF_MEMORY)) {
                    char Path[MDO_SESSION_PATH_CAPACITY];
                    bool QueueExists = false, GoalExists = false;
                    snprintf(Session.ProjectId, sizeof(Session.ProjectId), "%s", Work->Project);
                    snprintf(Session.Id, sizeof(Session.Id), "%s", Work->Session);
                    RetryLoad = !MdoQueueDispatchPaths(Session.ProjectId, Session.Id, Path, &QueueExists, &GoalExists) ||
                        QueueExists || GoalExists;
                }
                MdoSessionRelease(Stored);
                if (RetryLoad || (Active && MdoQueueDispatchSession(&Session)))
                    MdoQueueSchedule(Work->Project, Work->Session, false);
                xrtFree(Work);
                Work = Next;
            }
            MdoApiWriteLeave(&Gate);
        }
        MdoQueueResponseUnit(&Response);
    }
    return 0;
}

bool MdoApiQueueStart(void)
{
    if ( g_MdoQueueThread ) return true;
    if ( !g_MdoQueueLock ) return false;
    xrtAtomic32Store(&g_MdoQueueStopping, 0, XMEMORY_RELEASE);
    g_MdoQueueThread = xrtThreadCreate(MdoQueueThread, NULL, 0u);
    return g_MdoQueueThread != NULL;
}

void MdoApiQueueStop(void)
{
    xrtAtomic32Store(&g_MdoQueueStopping, 1, XMEMORY_RELEASE);
    MdoApiQueueWake();
    if ( g_MdoQueueThread ) { (void)xrtThreadWait(g_MdoQueueThread); xrtThreadDestroy(g_MdoQueueThread); }
    g_MdoQueueThread = NULL;
}

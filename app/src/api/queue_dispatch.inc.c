#include "../../include/mdo/update.h"
#include "../sessions/internal.h"

static xthread* g_MdoQueueThread;
static xatomic32 g_MdoQueueStopping;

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

typedef struct MdoQueueContinuation {
    const MdoSessionInfo* Session;
    cstr Predecessor;
} MdoQueueContinuation;

static bool MdoQueueReserveContinuation(void* Data, const char* NewRun, xwork_error* Error)
{
    (void)NewRun;
    MdoQueueContinuation* Intent = Data;
    char Saved[MDO_RUN_ID_CAPACITY];
    if (MdoRunContinuePending(Intent->Session->ProjectId, Intent->Session->Id, Saved) &&
        !strcmp(Saved, Intent->Predecessor)) return true;
    Error->eCode = XWORK_ERROR_CONTEXT;
    snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", "The continuation request has changed");
    return false;
}

static bool MdoQueueTryRecovery(const MdoSessionInfo* Session, cstr Requested,
    const MdoTurnRecovery* Timer)
{
    MdoRecoveryView View;
    xwork_error Error;
    if (!MdoRecoveryInspect(Session->ProjectId, Session->Id, &View, &Error)) {
        bool Retry = MdoRecoveryRetryable(&Error);
        if (Requested && !Retry) MdoRunFinishContinue(Session->ProjectId, Session->Id, Requested, true);
        return Retry;
    }
    bool Retry = false;
    bool Blocked = View.Required;
    xwork_recovery_decision Decisions[MDO_API_RECOVERY_CALL_MAX];
    xwork_resume_options Resume;
    if (View.CheckpointUnavailable || xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE) ||
        MdoUpdateInstalling() || MdoUpdateBlocked()) Retry = true;
    else if ((Timer ? View.StableHistory && !View.UserStopped &&
            !View.GoalContinuation && MdoTurnScheduled(&View.Turn) &&
            !strcmp(View.Turn.Attempt, Timer->Attempt) && !xworkRecoverySnapshotCount(View.Snapshot) :
            View.Interrupted || (Requested && View.StableHistory)) &&
        MdoRecoveryPlan(&View, Decisions, MDO_API_RECOVERY_CALL_MAX, &Resume)) {
        MdoRunStartOptions Options;
        MdoRunInfo Run = {.Size = sizeof(Run)};
        MdoQueueContinuation Intent = {Session, Requested};
        MdoRunStartOptionsInit(&Options);
        Options.ProjectId = Session->ProjectId;
        Options.SessionId = Session->Id;
        Options.Resume = true;
        Options.AutomaticRecovery = !Requested;
        Options.TimerRecovery = Timer != NULL;
        Options.ExpectedAttempt = Timer ? Timer->Attempt : NULL;
        Options.RecoveryToken = View.Token;
        Options.ResumeOptions = &Resume;
        Options.Origin = MDO_ORIGIN_USER;
        if (Requested) {
            Options.OnReserved = MdoQueueReserveContinuation;
            Options.PreparedUserData = &Intent;
        }
        bool Entered = false;
        if (MdoStartContinuation(&Options, MDO_CONTINUE_QUEUE, Timer ? Timer->Attempt : Requested,
            &Run, &Error, &Entered)) Blocked = false;
        else if (!Entered) Retry = MdoRecoveryRetryable(&Error);
    }
    MdoRecoveryUnit(&View);
    if (Timer && !Retry && Blocked) (void)MdoTurnPause(Session->ProjectId, Session->Id, Timer->Attempt);
    if (Requested && !Retry) MdoRunFinishContinue(Session->ProjectId, Session->Id, Requested, Blocked);
    return Retry;
}

static bool MdoQueuePauseForRestart(const MdoSessionInfo* Session, const char* Path,
    const MdoQueue* Current, cstr Reason)
{
    MdoQueue Queue;
    xrtMutexLock(g_MdoQueueLock);
    bool Ready = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Queue) &&
        Queue.Revision == Current->Revision;
    if (Ready && Queue.Count) {
        if (!Queue.Paused) {
            Queue.Paused = true;
            snprintf(Queue.Error, sizeof(Queue.Error), "%s", Reason);
            Ready = MdoQueueWrite(Path, &Queue);
        } else Ready = !strcmp(Queue.Error, Reason);
    }
    MdoQueueRelease(&Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ready) MdoApiLiveChanged(NULL);
    return Ready;
}

static bool MdoQueueAdoptSaved(const MdoSessionInfo* Session, const char* Path, MdoQueue* Queue)
{
    if (Queue->Managed || Queue->Paused || !MdoQueueHasWorkItems(Queue)) return true;
    MdoQueue Current;
    xrtMutexLock(g_MdoQueueLock);
    bool Ready = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Current) &&
        Current.Revision == Queue->Revision;
    bool Adopt = Ready && !Current.Managed && !Current.Paused && MdoQueueHasWorkItems(&Current);
    for (size_t i = 0u; Adopt && i < Current.Count; ++i) {
        MdoQueueItem* Item = &Current.Items[i];
        if (Item->State == MDO_QUEUE_CANCELLED) continue;
        Adopt = Item->State == MDO_QUEUE_PENDING && !Item->StartClaimed && !Item->RunId[0];
    }
    if (Adopt) {
        Current.Managed = true;
        Ready = MdoQueueWrite(Path, &Current);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ready) {
        MdoQueueRelease(Queue);
        *Queue = Current;
        if (Adopt) MdoApiLiveChanged(NULL);
    } else MdoQueueRelease(&Current);
    return Ready;
}

/* Record a local pre-start failure. A fresh queue read must still exclude
 * durable claims and runs before the input can return to pending. */
static bool MdoQueueDeferStart(MdoDispatchRetry* Retry, const MdoQueueItem* Item, xstrview Code)
{
    if (Item->StartClaimed || Item->RunId[0]) return false;
    bool Busy = xrtStrEqual(Code, XRT_STR_LITERAL("run_limit_reached")) ||
        xrtStrEqual(Code, XRT_STR_LITERAL("session_busy")) ||
        xrtStrEqual(Code, XRT_STR_LITERAL("session_runtime_busy"));
    if (!Busy && !xrtStrEqual(Code, XRT_STR_LITERAL("session_read_failed")) &&
        !xrtStrEqual(Code, XRT_STR_LITERAL("queue_unavailable")) &&
        !xrtStrEqual(Code, XRT_STR_LITERAL("attachment_unavailable")) &&
        !xrtStrEqual(Code, XRT_STR_LITERAL("model_profile_login_pending")) &&
        !xrtStrEqual(Code, XRT_STR_LITERAL("model_profile_login_unavailable"))) return false;
    if (strcmp(Retry->Item, Item->Id)) {
        snprintf(Retry->Item, sizeof(Retry->Item), "%s", Item->Id);
        Retry->Failures = 0u;
    }
    /* No claim and no run: a temporarily unreadable session or a login
     * still restoring must not strand the entire queue. Saturate the delay
     * at 16 seconds, never the number of safe pre-admission checks. */
    if (!Busy && Retry->Failures < 6u) ++Retry->Failures;
    Retry->After = MdoDeadlineAfterUs(Busy ? 250000u : 250000u << Retry->Failures);
    return true;
}

/* A missing predecessor, prepared receipt or input event can lag a finished
 * run. Re-read evidence only. Never clear an execution claim to make progress. */
static bool MdoQueueWaitForEvidence(MdoDispatchRetry* Retry, const MdoQueueItem* Head)
{
    if (strcmp(Retry->Confirming, Head->Id)) {
        snprintf(Retry->Confirming, sizeof(Retry->Confirming), "%s", Head->Id);
        Retry->ConfirmationReads = 0u;
    } else if (Retry->ConfirmationReads && !MdoDeadlineExpired(Retry->ConfirmAfter)) return true;
    if (Retry->ConfirmationReads >= 4u) return false;
    Retry->ConfirmAfter = MdoDeadlineAfterUs(250000u << Retry->ConfirmationReads++);
    return true;
}

static bool MdoQueueDispatchSession(const MdoSessionInfo* Session, unsigned RestartAttempt,
    bool* RetryRestart, MdoDispatchRetry* Retry)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    char Saved[MDO_RUN_ID_CAPACITY] = {0};
    bool ExplicitStop, Continue, UpdateRestart;
    bool QueueExists = false, GoalExists = false;
    MdoTurnRecovery Timer;
    /* Reading recovery evidence is not optional. Losing a wake here can
     * strand a lone timer, or send a queued message before its predecessor. */
    if (!MdoQueueDispatchPaths(Session->ProjectId, Session->Id, Path, &QueueExists, &GoalExists) ||
        !MdoRunReadIntent(Session->ProjectId, Session->Id, Saved, &ExplicitStop, &Continue, &UpdateRestart) ||
        !MdoTurnRead(Session->ProjectId, Session->Id, &Timer)) {
        xrtClearError();
        *RetryRestart = RestartAttempt != 0u;
        if (!*RetryRestart) Retry->InspectAfter = MdoDeadlineAfterUs(3000000u);
        return !*RetryRestart;
    }
    /* A takeover may span a process restart. Only the exact completed
     * predecessor with its durable public result can replace a lost live ID. */
    bool Completed=!Saved[0] && MdoServiceReservedSession(Session->Id) &&
        MdoServiceReservedRun(Timer.Id) && !strcmp(Timer.State,"completed") &&
        MdoServiceJobCompleted(Timer.Id,Session->Id);
    bool Scheduled = MdoTurnScheduled(&Timer);
    if (!QueueExists && !GoalExists && !UpdateRestart && !Continue && !Scheduled) return false;
    if (UpdateRestart && !RestartAttempt) {
        MdoQueueScheduleWork(Session->ProjectId, Session->Id, false, 1u, 0u, Retry);
        return false;
    }
    MdoQueue Queue;
    MdoRunInfo Active = {0}, Last = {0};
    xwork_error Error;
    MdoProjectLease* Lease = MdoProjectLeaseAcquire(Session->ProjectId, MDO_PROJECT_LEASE_SHARED, NULL);
    if ( !Lease ) { *RetryRestart = RestartAttempt != 0u; return true; }
    bool RetryQueue = false, RetryGoal = false;
    Active.Size = sizeof(Active);
    (void)MdoRunGetActive(Session->ProjectId, Session->Id, &Active);
    if (Continue) {
        /* A user turn can adopt a goal mid-run. Settle it before consuming a
         * saved Continue, even when the request arrived during cancellation. */
        if (!Active.Id[0] && GoalExists)
            MdoGoalDispatch(Session, false, "", NULL, NULL, RetryRestart, Retry);
        RetryQueue = Active.Id[0] || MdoQueueTryRecovery(Session, Saved, NULL);
        /* Re-evaluate queued input after the continuation has changed its predecessor. */
        if (!RetryQueue && (QueueExists || GoalExists)) MdoApiQueueSchedule(Session->ProjectId, Session->Id, false);
        goto done;
    }
    if (UpdateRestart && Active.Id[0]) { *RetryRestart = true; goto done; }
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if ( !Ok ) { RetryQueue = true; *RetryRestart = RestartAttempt != 0u; goto done; }
    if (RestartAttempt && !Active.Id[0] && !MdoQueueAdoptSaved(Session, Path, &Queue)) {
        *RetryRestart = true;
        MdoQueueRelease(&Queue); goto done;
    }
    for ( size_t i = 0u; i < Queue.Count; ++i ) if ( Queue.Items[i].State == MDO_QUEUE_EDITING ) {
        (void)MdoQueueFinishEdit(Session->ProjectId, Session->Id, &Queue.Items[i]);
        RetryQueue = true;
        *RetryRestart = RestartAttempt != 0u;
        MdoQueueRelease(&Queue); goto done;
    }
    if (Scheduled && !Active.Id[0] && !ExplicitStop &&
        !(Queue.Managed && !Queue.Paused && Queue.Count && Queue.Items[0].Priority)) {
        /* A pending follow-up is not an active continuation. Expose the
         * previous turn to GET /recovery and manual resume while the timer
         * waits. FollowRecovery rebinds this queue to the winning attempt. */
        bool Hold = Queue.Managed && !Queue.Paused && Queue.Count &&
            Queue.Items[0].State == MDO_QUEUE_PENDING && !Queue.CancelRunId[0];
        bool Ready = !Hold || MdoQueuePauseForRestart(Session, Path, &Queue, "queue_previous_run_unknown");
        MdoQueueRelease(&Queue);
        if (!Ready) { RetryQueue = true; goto done; }
        uint64 Now = (uint64)MdoUtcUs();
        if (Timer.RetryAt > Now) {
            uint64 Delay = Timer.RetryAt - Now;
            if (Delay > 30000000u) Delay = 30000000u;
            MdoQueueScheduleWork(Session->ProjectId, Session->Id, false, 1u,
                MdoDeadlineAfterUs(Delay), Retry);
        } else if (MdoQueueTryRecovery(Session, NULL, &Timer)) {
            MdoQueueScheduleWork(Session->ProjectId, Session->Id, false, 1u,
                MdoDeadlineAfterUs(3000000u), Retry);
        } else if (QueueExists || GoalExists) RetryQueue = true;
        goto done;
    }
    if (RestartAttempt && ExplicitStop && !Active.Id[0] && Queue.Managed && Queue.Count &&
        !Queue.Paused && !Queue.CancelRunId[0] && (!Queue.LastRunId[0] || !strcmp(Queue.LastRunId, Saved)) &&
        Queue.Items[0].State == MDO_QUEUE_PENDING && !Queue.Items[0].Priority) {
        *RetryRestart = !MdoQueuePauseForRestart(Session, Path, &Queue, "queue_stopped");
        MdoQueueRelease(&Queue);
        goto done;
    }
    if (RestartAttempt && !Active.Id[0] && !ExplicitStop && !Queue.CancelRunId[0]) {
        Last.Size = sizeof(Last);
        bool UnknownPredecessor = Queue.Managed && Queue.LastRunId[0] &&
            !(Completed && !strcmp(Queue.LastRunId,Timer.Attempt)) &&
            !MdoRunGetInfo(Queue.LastRunId, &Last);
        bool RecoveryQueue = Queue.Managed && Queue.Count &&
            Queue.Items[0].State == MDO_QUEUE_PENDING &&
            (!Queue.Paused || !strcmp(Queue.Error, "queue_previous_run_unknown"));
        if (RecoveryQueue && (Saved[0] || UnknownPredecessor)) {
            const char* InterruptedRun = Saved[0] ? Saved : Queue.LastRunId;
            *RetryRestart = true;
            if (MdoQueuePauseForRestart(Session, Path, &Queue, "queue_previous_run_unknown")) {
                if (GoalExists && MdoGoalOwnsQueueRecovery(Session, InterruptedRun))
                    MdoGoalDispatch(Session, true, "", InterruptedRun, NULL, RetryRestart, Retry);
                else *RetryRestart = MdoQueueTryRecovery(Session, NULL, NULL);
            }
            MdoQueueRelease(&Queue);
            goto done;
        }
        if (Queue.Count && Queue.Items[0].State == MDO_QUEUE_SENDING && !Queue.Paused &&
            (Saved[0] || UnknownPredecessor || Queue.Items[0].RunId[0]))
            *RetryRestart = true;
        else if (UpdateRestart || (!Queue.Count && !Queue.Paused &&
            MdoServiceReservedRun(Timer.Id) && MdoServiceReservedSession(Session->Id) &&
            !strcmp(Timer.State,"running") && !strcmp(Timer.Attempt,Saved))) {
            if (GoalExists && MdoGoalOwnsQueueRecovery(Session, Saved))
                MdoGoalDispatch(Session, MdoQueueIdleForGoal(&Queue), "", NULL, Saved, RetryRestart, Retry);
            else *RetryRestart = MdoQueueTryRecovery(Session, NULL, NULL);
            MdoQueueRelease(&Queue);
            goto done;
        }
    }
    if (GoalExists && !Active.Id[0]) {
        const char* Stopped = Queue.Paused && MdoQueueHasWorkItems(&Queue) && Queue.LastRunId[0] &&
            !strcmp(Queue.Error, "queue_stopped") ? Queue.LastRunId : NULL;
        cstr RestartRun = RestartAttempt && !ExplicitStop && Saved[0] ? Saved : NULL;
        MdoGoalDispatch(Session, MdoQueueIdleForGoal(&Queue) || Stopped, Queue.CancelRunId, Stopped,
            RestartRun, RetryRestart, Retry);
    }
    if (!Queue.Managed || !Queue.Count || Queue.Paused ||
        (Queue.Items[0].State != MDO_QUEUE_SENDING && Queue.Items[0].State != MDO_QUEUE_PENDING)) {
        MdoQueueRelease(&Queue); goto done;
    }
    /* A waiting head needs no second queue scan or job publication check.
     * Keep the regular wake and recheck everything before any mutation.
     * Do not delay steering, predecessor settlement or receipt recovery. */
    if (Queue.Items[0].State == MDO_QUEUE_PENDING && !Queue.Items[0].Priority) {
        MdoRunManagerStatus Slots = {.Size = sizeof(Slots)};
        if ((Active.Id[0] && !strcmp(Queue.LastRunId, Active.Id)) ||
            (!Active.Id[0] && !Queue.LastRunId[0] && MdoRunManagerGetStatus(&Slots) &&
             Slots.ActiveRuns + Slots.StartingRuns >= Slots.MaxActive)) {
            RetryQueue = true;
            MdoQueueRelease(&Queue); goto done;
        }
    }
    char Published[33]={0};
    if (!Active.Id[0] && Queue.Items[0].State==MDO_QUEUE_PENDING &&
        MdoServiceReservedRun(Queue.Items[0].Id)) {
        memcpy(Published,Queue.Items[0].Id,33);
        if (!MdoServicePublished(Published)) {
            RetryQueue=true;
            MdoQueueRelease(&Queue); goto done;
        }
    }
    /* Refresh after reading run state. All changes below are under the same
     * queue lock as reorder, extraction and HTTP run claims. */
    MdoQueueRelease(&Queue);
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueRead(Path, Session->ProjectId, Session->Id, &Queue);
    if ( !Ok || !Queue.Managed || !MdoQueueHasWorkItems(&Queue) || Queue.Paused ) {
        RetryQueue = !Ok;
        xrtMutexUnlock(g_MdoQueueLock); MdoQueueRelease(&Queue); goto done;
    }
    MdoQueueItem* Head = &Queue.Items[0];
    if (!Active.Id[0] && Head->State==MDO_QUEUE_PENDING && MdoServiceReservedRun(Head->Id) &&
        strcmp(Head->Id,Published)) {
        RetryQueue=true;
        xrtMutexUnlock(g_MdoQueueLock); MdoQueueRelease(&Queue); goto done;
    }
    uint64 Revision = Queue.Revision;
    /* A second I/O failure may have left the sending flag on disk. Repair
     * only this process's exact failed attempt, never a saved/claimed run. */
    if (Retry->UnstartedRevision != Revision || strcmp(Retry->Item, Head->Id) ||
        Head->State != MDO_QUEUE_SENDING || Head->StartClaimed || Head->RunId[0] ||
        Active.Id[0] || ExplicitStop) Retry->UnstartedRevision = 0u;
    bool Start = false;
    MdoSessionOutcome Outcome = MDO_SESSION_OUTCOME_KEEP;
    char Cancel[MDO_RUN_ID_CAPACITY] = {0};
    if ( Head->State == MDO_QUEUE_SENDING && Head->RunId[0] ) {
        uint64 Input = 0u;
        if (MdoQueueInputAnchor(Session->ProjectId, Session->Id, Head->Id, &Input) && Input) {
            snprintf(Queue.LastRunId, sizeof(Queue.LastRunId), "%s", Head->RunId);
            Queue.CancelRunId[0] = '\0';
            MdoQueueRemove(&Queue, 0u); (void)MdoQueueWrite(Path, &Queue);
        } else if (!Active.Id[0] && !MdoQueueWaitForEvidence(Retry, Head)) {
            Queue.Paused = true; snprintf(Queue.Error, sizeof(Queue.Error), "queue_confirmation_pending");
            (void)MdoQueueWrite(Path, &Queue);
        }
    } else if ( Retry->UnstartedRevision ) {
        if (MdoDeadlineExpired(Retry->After)) {
            Head->State = MDO_QUEUE_PENDING;
            if (MdoQueueWrite(Path, &Queue)) Retry->UnstartedRevision = 0u;
            else Retry->InspectAfter = MdoDeadlineAfterUs(3000000u);
        }
    } else if ( Head->State == MDO_QUEUE_SENDING ) {
        bool Exists = false; char Run[MDO_RUN_ID_CAPACITY], Reserved[MDO_RUN_ID_CAPACITY];
        MdoRunInfo Preparing = {0}; Preparing.Size = sizeof(Preparing);
        bool Read = MdoQueueReceiptReadEx(Session->ProjectId, Session->Id, Head->Id, &Exists, Run, Reserved, NULL);
        bool Owned = Read && Exists && Reserved[0] &&
            MdoRunGetInfo(Reserved, &Preparing) && !Preparing.Terminal;
        if (!Owned && !Active.Id[0] && !MdoQueueWaitForEvidence(Retry, Head)) {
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
        } else if (strcmp(Retry->Item, Head->Id) || MdoDeadlineExpired(Retry->After)) {
            Last.Size = sizeof(Last);
            bool Found = Queue.LastRunId[0] && MdoRunGetInfo(Queue.LastRunId, &Last);
            if (!Found && Completed && !strcmp(Queue.LastRunId,Timer.Attempt)) {
                Found=true;
                Last.Terminal=true;
                Last.State=XWORK_RUN_SUCCEEDED;
            }
            MdoRunManagerStatus Status = {.Size = sizeof(Status)};
            if (Queue.LastRunId[0] && !Found && MdoQueueWaitForEvidence(Retry, Head)) {
                /* Keep both the predecessor and the pending input intact. */
            } else if (Found && Last.Terminal && Last.RecoveryRequired &&
                       (Last.State == XWORK_RUN_FAILED || Last.State == XWORK_RUN_TIMED_OUT) && !Head->Priority) {
                /* A follow-up must not implicitly abandon the unfinished input. */
                Queue.Paused = true;
                snprintf(Queue.Error, sizeof(Queue.Error), "queue_previous_run_unknown");
                (void)MdoQueueWrite(Path, &Queue);
            } else if ( Queue.LastRunId[0] && (!Found ||
                 (Last.Terminal && (Last.State == XWORK_RUN_CANCELLED || Last.CancelRequested) && !Head->Priority)) ) {
                Queue.Paused = true;
                snprintf(Queue.Error, sizeof(Queue.Error), "%s", Found ? "queue_stopped" : "queue_previous_run_unknown");
                if ( MdoQueueWrite(Path, &Queue) ) Outcome = !strcmp(Queue.Error, "queue_stopped") ?
                    MDO_SESSION_OUTCOME_CANCELLED : MDO_SESSION_OUTCOME_FAILED;
            } else if ((!Found || Last.Terminal) && (!MdoRunManagerGetStatus(&Status) ||
                Status.ActiveRuns + Status.StartingRuns < Status.MaxActive)) {
                /* Leave the head pending and editable while workers drain. */
                Retry->Confirming[0] = '\0';
                Head->State = MDO_QUEUE_SENDING;
                Queue.LastRunId[0] = '\0';
                Start = MdoQueueWrite(Path, &Queue);
            }
        }
    }
    RetryQueue = !Queue.Paused && MdoQueueHasWorkItems(&Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if ( Outcome != MDO_SESSION_OUTCOME_KEEP )
        (void)MdoSessionRecordActivity(Session->ProjectId, Session->Id, false, Outcome);
    if ( Cancel[0] ) { MdoRunInfo Info = {0}; Info.Size = sizeof(Info); (void)MdoRunCancel(Cancel, &Info, &Error); }
    if ( Start ) {
        /* Start outside the queue lock. The second claim verifies this
         * snapshot against any edits or cancellations made in the gap. */
        MdoAcceptedTurn Turn = {0};
        Turn.ProjectId = Session->ProjectId;
        Turn.SessionId = Session->Id;
        Turn.Prompt = Head->Text;
        Turn.Origin = MDO_ORIGIN_USER;
        memcpy(Turn.QueueItemId, Head->Id, sizeof(Turn.QueueItemId));
        memcpy(Turn.AttachmentIds, Head->Attachments, sizeof(Turn.AttachmentIds));
        Turn.AttachmentCount = Head->AttachmentCount;
        MdoRunInfo Info;
        MdoOperationFailure Failure;
        bool Started = MdoStartAcceptedTurn(&Turn, &Info, &Failure);
        xstrview Code = xrtStrView(Failure.Code);
        bool Defer = !Started && !Failure.MayHaveExecuted && MdoQueueDeferStart(Retry, Head, Code);
        Retry->UnstartedRevision = Defer ? Queue.Revision : 0u;
        xrtMutexLock(g_MdoQueueLock);
        MdoQueue After;
        bool Blocked = false;
        if ( MdoQueueRead(Path, Session->ProjectId, Session->Id, &After) ) {
            size_t Index = MdoQueueFind(&After, Head->Id);
            if ( Index != SIZE_MAX && After.Items[Index].State == MDO_QUEUE_SENDING ) {
                MdoQueueItem* Sent = &After.Items[Index];
                if ( Started && Info.Id[0] && !strcmp(Sent->RunId, Info.Id) ) {
                    snprintf(After.LastRunId, sizeof(After.LastRunId), "%s", Sent->RunId);
                    After.CancelRunId[0] = '\0';
                    uint64 Input = 0u;
                    if (MdoQueueInputAnchor(Session->ProjectId, Session->Id, Sent->Id, &Input) && Input)
                        MdoQueueRemove(&After, Index);
                } else if ( Defer && !Sent->StartClaimed && !Sent->RunId[0] )
                    Sent->State = MDO_QUEUE_PENDING;
                else {
                    Retry->UnstartedRevision = 0u;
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
    MdoTurnRecovery Timer;
    char Saved[MDO_RUN_ID_CAPACITY];
    bool Stopped, Continue, Update;
    return !MdoQueueDispatchPaths(Project, Session, Path, &QueueExists, &GoalExists) ||
        QueueExists || GoalExists || !MdoRunReadIntent(Project, Session, Saved, &Stopped, &Continue, &Update) ||
        Continue || Update || !MdoTurnRead(Project, Session, &Timer) || MdoTurnScheduled(&Timer);
}

static bool MdoQueueDiscover(bool Startup)
{
    MdoSessionCatalog* Catalog = MdoSessionsPendingCatalog(MdoQueueHasWork);
    if (!Catalog) {
        xrtMutexLock(g_MdoQueueWakeLock);
        g_MdoQueueRescan = true;
        xrtMutexUnlock(g_MdoQueueWakeLock);
        return false;
    }
    for (size_t i = 0u; i < MdoSessionCatalogCount(Catalog) &&
        !xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE); ++i) {
        MdoSessionInfo Session = {0}; Session.Size = sizeof(Session);
        if (MdoSessionCatalogAt(Catalog, i, &Session)) {
            bool Restart = Startup || MdoRunUpdateRestartPending(Session.ProjectId, Session.Id);
            MdoQueueScheduleWork(Session.ProjectId, Session.Id, false, Restart ? 1u : 0u, 0u, NULL);
        }
    }
    MdoSessionCatalogRelease(Catalog);
    return true;
}

static int32 MdoQueueThread(ptr User)
{
    (void)User;
    uint64 Discovered = 0u;
    uint64 UpdateRevision = 0u;
    bool Startup = true;
    while ( !xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE) ) {
        xrtMutexLock(g_MdoQueueWakeLock);
        if (!g_MdoQueuePending) (void)xrtCondWaitFor(g_MdoQueueChanged, g_MdoQueueWakeLock, 250u);
        g_MdoQueuePending = false;
        xrtMutexUnlock(g_MdoQueueWakeLock);
        if (xrtAtomic32Load(&g_MdoQueueStopping, XMEMORY_ACQUIRE)) break;
        MdoUpdateStatus Update = {0};
        (void)MdoUpdateGetStatus(&Update);
        if (Update.Installing || (Update.Enabled && Update.Required && Update.Available)) continue;
        /* Enter before discovering work. Purge and restore exclude this
         * whole batch, without borrowing the generation of a browser. */
        if (MdoWriteAcquire(false, NULL) == MDO_WRITE_OK) {
            if (MdoUpdateInstalling() || MdoUpdateBlocked()) {
                MdoWriteRelease(false);
                continue;
            }
            MdoServiceRetryResult();
            uint64 Revision = MdoSessionDispatchRevision();
            xrtMutexLock(g_MdoQueueWakeLock);
            bool Rescan = g_MdoQueueRescan;
            g_MdoQueueRescan = false;
            xrtMutexUnlock(g_MdoQueueWakeLock);
            if (Startup || Rescan || Discovered != Revision || UpdateRevision != Update.ResumeRevision) {
                if (MdoQueueDiscover(Startup)) {
                    Startup = false;
                    UpdateRevision = Update.ResumeRevision;
                }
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
                if ((Work->RestartAttempt && Work->RestartAfter && !MdoDeadlineExpired(Work->RestartAfter)) ||
                    (Work->Retry.InspectAfter && !MdoDeadlineExpired(Work->Retry.InspectAfter))) {
                    MdoQueueScheduleWork(Work->Project, Work->Session, false,
                        Work->RestartAttempt, Work->RestartAfter, &Work->Retry);
                    xrtFree(Work); Work = Next; continue;
                }
                xwork_error Error;
                MdoSession* Stored = MdoSessionLoad(Work->Project, Work->Session, &Error);
                MdoSessionInfo Session = {0}; Session.Size = sizeof(Session);
                bool Active = Stored && MdoSessionGetInfo(Stored, &Session) && Session.Status == MDO_SESSION_ACTIVE;
                bool RetryLoad = false;
                if (!Stored && (Error.eCode == XWORK_ERROR_IO || Error.eCode == XWORK_ERROR_OUT_OF_MEMORY))
                    RetryLoad = MdoQueueHasWork(Work->Project, Work->Session);
                MdoSessionRelease(Stored);
                bool RetryRestart = RetryLoad;
                if (RetryLoad || (Active && MdoQueueDispatchSession(&Session, Work->RestartAttempt, &RetryRestart, &Work->Retry)))
                    MdoQueueScheduleWork(Work->Project, Work->Session, false, 0u, 0u, &Work->Retry);
                if (RetryRestart && Work->RestartAttempt) {
                    MdoRunManagerStatus Status = {.Size = sizeof(Status)};
                    bool AtCapacity = MdoRunManagerGetStatus(&Status) &&
                        Status.ActiveRuns + Status.StartingRuns >= Status.MaxActive;
                    MdoRunInfo Live = {.Size = sizeof(Live)};
                    bool Draining = MdoRunUpdateRestartPending(Work->Project, Work->Session) &&
                        MdoRunGetActive(Work->Project, Work->Session, &Live);
                    /* Keep the restart intent across long transient outages.
                     * Dispatch rechecks persisted stop, ownership and recovery
                     * evidence on every attempt. Never downgrade to a fresh run. */
                    unsigned Attempt = Work->RestartAttempt;
                    if (!AtCapacity && !Draining && Attempt < 7u) ++Attempt;
                    uint64 Delay = AtCapacity || Draining || Attempt <= 6u ? 3000000u : 30000000u;
                    MdoQueueScheduleWork(Work->Project, Work->Session, false,
                        Attempt, MdoDeadlineAfterUs(Delay), &Work->Retry);
                }
                xrtFree(Work);
                Work = Next;
            }
            MdoWriteRelease(false);
        }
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

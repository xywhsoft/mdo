/* Included by the queue owner. Receipt reconciliation reads persisted
 * execution evidence, including the window between reservation and bind. */
bool MdoReadSubmissionReceipt(cstr Project, cstr Session, cstr Id,
    MdoSubmissionReceipt* Receipt, MdoOperationFailure* Failure)
{
    memset(Receipt, 0, sizeof(*Receipt));
    bool Exists = false, Cancelled = false, Ok;
    char Run[MDO_RUN_ID_CAPACITY] = {0}, Reserved[MDO_RUN_ID_CAPACITY] = {0};
    uint64 Anchor = 0u;
    uint64 Input = 0u;
    bool Retained = false;
    xrtMutexLock(g_MdoQueueLock);
    Ok = MdoQueueCancelled(Project, Session, Id, &Cancelled) &&
        MdoQueueReceiptResolve(Project, Session, Id, &Exists, Run) &&
        MdoQueueReceiptReadEx(Project, Session, Id, &Exists, Run, Reserved, NULL) &&
        (!Cancelled || MdoQueueCancellationAnchor(Project, Session, Id, &Anchor));
    if (Ok) Ok = MdoQueueInputAnchor(Project, Session, Id, &Input);
    if (Ok && Cancelled) {
        char Path[MDO_SESSION_PATH_CAPACITY]; MdoQueue Queue;
        Ok = MdoQueueRunPath(Path, Project, Session) && MdoQueueRead(Path, Project, Session, &Queue);
        if (Ok) { Retained = MdoQueueFind(&Queue, Id) != SIZE_MAX; MdoQueueRelease(&Queue); }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (!Ok) return MdoOperationFail(Failure, 503u, "queue_unavailable",
        "The message status could not be read");
    if (!Exists && !Cancelled) return MdoOperationFail(Failure, 404u,
        "queue_receipt_not_found", "The queue receipt does not exist");
    const char* Identity = Run[0] ? Run : Reserved;
    MdoRunInfo Info = {0}; Info.Size = sizeof(Info);
    bool Live = Identity[0] && MdoRunGetInfo(Identity, &Info) &&
        !strcmp(Info.ProjectId, Project) && !strcmp(Info.SessionId, Session);
    bool Executed = Input != 0u;
    bool Terminal = Live ? Info.Terminal : Cancelled;
    const char* Phase = Live && Info.Terminal && !Executed && !Info.CancelRequested ? "unconfirmed" : Live ? (Info.Terminal ?
        (Info.State == XWORK_RUN_SUCCEEDED ? "completed" :
         Info.State == XWORK_RUN_CANCELLED || Info.CancelRequested ? "cancelled" : "failed") :
        (Cancelled || Info.CancelRequested ? "stopping" : Executed ? "running" : "preparing")) :
        Cancelled ? "cancelled" : Executed ? "accepted" : "unconfirmed";
    snprintf(Receipt->RunId, sizeof(Receipt->RunId), "%s", Identity);
    Receipt->State = Cancelled && Terminal && !Executed ? "cancelled" : Run[0] ? "accepted" : "starting";
    Receipt->Phase = Phase;
    Receipt->Terminal = Terminal;
    Receipt->CancelRequested = Cancelled || (Live && Info.CancelRequested);
    Receipt->Anchor = Anchor;
    Receipt->Input = Input;
    Receipt->Cancelled = Cancelled;
    Receipt->Retained = Retained;
    return true;
}

/* A negative probe can only keep a slot occupied. A positive one still
 * requires the normal locked reconciliation before capacity is released. */
bool MdoSubmissionCancellationConfirmed(cstr Project, cstr Session, cstr Id)
{
    bool Fenced = false;
    MdoSubmissionReceipt Receipt;
    MdoOperationFailure Failure = {0};
    if (!MdoQueueCancelled(Project, Session, Id, &Fenced) || !Fenced ||
        !MdoReadSubmissionReceipt(Project, Session, Id, &Receipt, &Failure) ||
        !Receipt.Cancelled || !Receipt.Terminal) return false;
    /* The native ID may not yet be bound. Match the active turn as the
     * service status endpoint does before reporting cancellation complete. */
    MdoRunInfo Active = {.Size = sizeof(Active)};
    return !MdoRunGetActive(Project, Session, &Active) || strcmp(Active.Turn.Id, Id) != 0;
}

bool MdoCancelSubmission(const MdoSubmissionTarget* Target, cstr Id,
    bool PauseQueue, MdoOperationFailure* Failure)
{
    if (Target->Status != MDO_SESSION_ACTIVE)
        return MdoOperationFail(Failure, 409u, "session_state_conflict", "The session must be active");
    cstr Project = Target->Project, Session = Target->Session, Path = Target->Path;
    MdoRunInfo Active = {.Size = sizeof(Active)};
    bool Busy = MdoRunGetActive(Project, Session, &Active);
    bool Fenced = false;
    MdoQueue Queue = {0};
    char Run[MDO_RUN_ID_CAPACITY] = {0}, Reserved[MDO_RUN_ID_CAPACITY] = {0};
    bool Exists = false;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoQueueRead(Path, Project, Session, &Queue) &&
        MdoQueueReceiptReadEx(Project, Session, Id, &Exists, Run, Reserved, NULL) &&
        MdoQueueCancelled(Project, Session, Id, &Fenced);
    cstr Identity = Run[0] ? Run : Reserved;
    size_t Index = Ok ? MdoQueueFind(&Queue, Id) : SIZE_MAX;
    bool Current = Busy && Identity[0] && !strcmp(Active.Id, Identity);
    /* A delayed stop for a previously accepted input must not fence its
     * successful receipt or change the next turn's pause/priority state.
     * A pre-admission stop still fences an as-yet unseen message ID. */
    if (Busy && Exists && MdoServiceReservedRun(Id) && !strcmp(Id,Active.Turn.Id)) {
        Current = true;
        Identity = Active.Id;
    }
    bool Stale = Exists && Run[0] && Index == SIZE_MAX && !Current;
    if (Ok && !Stale && !Fenced) {
        Ok = MdoQueueCancelFence(Project, Session, Id);
        Failure->MayHaveExecuted = true;
    }
    if (Ok && !Stale && !Fenced && (Index != SIZE_MAX || Current)) {
        if ( Index != SIZE_MAX ) {
            MdoQueueItem* Item = &Queue.Items[Index];
            /* Never steal a pending atomic draft extraction. Its old ID is
             * already fenced by that operation and cannot execute. */
            if ( Item->State != MDO_QUEUE_EDITING ) Item->State = MDO_QUEUE_CANCELLED;
            Item->HoldForEdit = false;
            Item->Priority = false; Item->StartClaimed = false; Item->RunId[0] = '\0';
            (void)MdoQueueMove(&Queue, Id, "");
        }
        if (PauseQueue) {
            Queue.Managed = true;
            Queue.Paused = true;
            snprintf(Queue.Error, sizeof(Queue.Error), "queue_stopped");
            Queue.CancelRunId[0] = '\0';
        }
        Ok = MdoQueueWrite(Path, &Queue);
    }
    MdoQueueRelease(&Queue);
    xrtMutexUnlock(g_MdoQueueLock);
    if (!Ok) return MdoOperationFail(Failure, 503u, "queue_unavailable",
        "The message cancellation could not be saved");
    /* A run may have bound after the initial active lookup. In that race
     * stop only that exact live identity, never a newer session occupant. */
    if (Identity[0]) {
        MdoRunInfo Info = {.Size = sizeof(Info)};
        xwork_error Error = {0};
        if (MdoRunGetInfo(Identity, &Info) && !Info.Terminal && !strcmp(Info.ProjectId, Project) &&
            !strcmp(Info.SessionId, Session)) {
            Failure->MayHaveExecuted = true;
            if (!MdoRunCancel(Identity, NULL, &Error) && MdoRunGetInfo(Identity, &Info) && !Info.Terminal)
                return MdoOperationFail(Failure, 503u, "queue_unavailable",
                    "The message was fenced but its active run could not be stopped");
        }
    }
    return true;
}

/* Consent is the durable authorization boundary. This queue marker also
 * prevents repeated dispatch attempts and never clears an independent stop. */
bool MdoSubmissionServiceHold(cstr Project, cstr Session, bool Hold)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoQueue Q={0};
    if (!MdoQueueRunPath(Path,Project,Session)) return false;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok=MdoQueueRead(Path,Project,Session,&Q);
    if (Ok && ((Hold && !Q.Paused && Q.Count && MdoServiceReservedRun(Q.Items[0].Id)) ||
        (!Hold && Q.Paused && !strcmp(Q.Error,"session_taken_over")))) {
        Q.Paused=Hold;
        snprintf(Q.Error,sizeof(Q.Error),"%s",Hold ? "session_taken_over" : "");
        Ok=MdoQueueWrite(Path,&Q);
    }
    MdoQueueRelease(&Q);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ok) MdoApiQueueSchedule(Project,Session,true);
    return Ok;
}

/* Release only the service dispatch barrier on this exact pending head.
 * A user stop, an unknown outcome and a takeover are independent fences. */
bool MdoSubmissionServiceResume(const MdoSubmissionTarget* Target, cstr Id)
{
    MdoQueue Q={0};
    xrtMutexLock(g_MdoQueueLock);
    bool Ok=MdoQueueRead(Target->Path,Target->Project,Target->Session,&Q);
    size_t At=Ok ? MdoQueueFind(&Q,Id) : SIZE_MAX;
    Ok=At!=SIZE_MAX && Q.Items[At].State==MDO_QUEUE_PENDING;
    if (Ok && Q.Paused && !At) {
        Ok=!strcmp(Q.Error,"service_dispatch_denied") || !strcmp(Q.Error,"service_suspended");
        if (Ok) {
            Q.Paused=false;
            Q.Error[0]=0;
            Ok=MdoQueueWrite(Target->Path,&Q);
        }
    }
    MdoQueueRelease(&Q);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ok) MdoApiQueueSchedule(Target->Project,Target->Session,true);
    return Ok;
}

/* The session dispatcher's lock serializes goal admission with user queue
 * mutations. A reserved run is persisted before the Agent can do any work. */
#include "../../include/mdo/account.h"
#include "../sessions/sidecars/goal.h"

typedef struct MdoGoalRun {
    const char* Project;
    const char* Session;
    const char* QueueWaitRun;
    const char* RestartRun;
    uint64 Generation;
    uint64 Anchor;
    bool Recover, ManualResume, PreviousRecoveryChecked;
    MdoGoalStatus PreviousStatus;
    char PreviousReason[48];
    char Epoch[65];
    char Run[MDO_RUN_ID_CAPACITY];
} MdoGoalRun;

static bool MdoGoalPath(char Path[MDO_SESSION_PATH_CAPACITY], const char* Project, const char* Session)
{
    int Length = snprintf(Path, MDO_SESSION_PATH_CAPACITY, "sessions/%s/%s/goal.json", Project, Session);
    return Length > 0 && (size_t)Length < MDO_SESSION_PATH_CAPACITY;
}

static xvalue* MdoGoalValue(const MdoGoal* Goal, const char* Activity)
{
    bool Storage = !Activity;
    bool Running = !Storage && !strcmp(Activity, "running");
    bool Resuming = !Storage && Goal->Status == MDO_GOAL_ACTIVE && !strcmp(Activity, "waiting_recovery");
    bool HideRequest = !Storage && !Resuming && !strcmp(Goal->Reason, "resume_requested");
    xvalue* Value = xrtValueObject();
    bool Ok = Value && MdoApiValueSetString(Value, "status", MdoGoalStatuses[Goal->Status]) &&
        MdoApiValueSetString(Value, "objective", Goal->Objective) &&
        MdoApiValueSetString(Value, "criteria", Goal->Criteria) &&
        MdoApiValueSetString(Value, "evidence", Goal->Evidence) &&
        MdoApiValueSetString(Value, "next_step", Goal->Next) &&
        MdoApiValueSetString(Value, "reason", HideRequest ? "" : Goal->Reason) &&
        MdoApiValueSetUInt(Value, "generation", Goal->Generation) &&
        MdoApiValueSetUInt(Value, "revision", Goal->Revision) &&
        MdoApiValueSetUInt(Value, "rounds", Goal->Rounds) &&
        MdoApiValueSetUInt(Value, "idle_rounds", Goal->IdleRounds) &&
        MdoApiValueSetUInt(Value, "tokens", Goal->Tokens) &&
        MdoApiValueSetUInt(Value, "token_budget", Goal->Budget) &&
        MdoApiValueSetBool(Value, "running", Storage ? Goal->Run[0] != 0 : Running) &&
        (Storage || (MdoApiValueSetString(Value, "execution_state", Activity) &&
            MdoApiValueSetBool(Value, "resume_pending", Resuming) &&
            MdoApiValueSetBool(Value, "round_pending", Goal->Run[0] != 0)));
    if (Ok && Storage) Ok = MdoApiValueSetUInt(Value, "schema_version", 1u) &&
        MdoApiValueSetString(Value, "run", Goal->Run) &&
        MdoApiValueSetString(Value, "interrupted_run", Goal->InterruptedRun) &&
        MdoApiValueSetString(Value, "epoch", Goal->Epoch) &&
        MdoApiValueSetUInt(Value, "anchor", Goal->EventAnchor) &&
        MdoApiValueSetUInt(Value, "agent_run", Goal->AgentRun) &&
        MdoApiValueSetUInt(Value, "member", Goal->Member) &&
        MdoApiValueSetBool(Value, "new_evidence", Goal->NewEvidence) &&
        MdoApiValueSetBool(Value, "finish_requested", Goal->FinishRequested) &&
        MdoApiValueSetBool(Value, "block_requested", Goal->BlockRequested) &&
        MdoApiValueSetBool(Value, "recovery_checked", Goal->RecoveryChecked);
    if (!Ok) { xrtValueRelease(Value); return NULL; }
    return Value;
}

static bool MdoGoalRead(const char* Project, const char* Session, MdoGoal* Goal)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    xfileinfo Info;
    bool Exists;
    memset(Goal, 0, sizeof(*Goal));
    Goal->Revision = 1u;
    if (!MdoGoalPath(Path, Project, Session) || !MdoHomeExternalStat(Path, &Exists, &Info)) return false;
    if (!Exists) return true;
    if (Info.Type != XFILE_TYPE_FILE || !Info.Size || Info.Size > MDO_GOAL_FILE_LIMIT) return false;
    char* Bytes = (char*)xrtMalloc((size_t)Info.Size);
    xfile File = Bytes ? MdoHomeOpenRead(Path) : NULL;
    bool Ok = File && xrtReadFull(File, Bytes, (size_t)Info.Size, NULL);
    if (File && !xrtClose(File)) Ok = false;
    xvalue* Value = Ok ? xrtJsonParse(xrtStrViewN(Bytes, (size_t)Info.Size)) : NULL;
    xrtFree(Bytes);
    Ok = Value && MdoGoalDecode(Value, Goal);
    xrtValueRelease(Value);
    return Ok;
}

static bool MdoGoalWrite(const char* Project, const char* Session, MdoGoal* Goal)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    if (Goal->Revision >= UINT64_C(9007199254740991) || !MdoGoalPath(Path, Project, Session)) return false;
    ++Goal->Revision;
    xvalue* Value = MdoGoalValue(Goal, NULL);
    size_t Length = 0u;
    str Json = Value ? xrtJsonStringify(Value, false, &Length) : NULL;
    bool Ok = Json && Length <= MDO_GOAL_FILE_LIMIT && MdoHomeAtomicWrite(Path, Json, Length, false);
    if (Ok) MdoApiQueueSchedule(Project, Session, true);
    xrtFree(Json);
    xrtValueRelease(Value);
    return Ok;
}

static void MdoGoalChanged(void)
{
    MdoApiQueueWake();
    MdoApiLiveChanged(NULL);
}

static void MdoGoalStatusSet(MdoGoal* Goal, MdoGoalStatus Status, const char* Reason)
{
    Goal->Status = Status;
    snprintf(Goal->Reason, sizeof(Goal->Reason), "%s", Reason);
}

static bool MdoGoalResumeRequested(const MdoGoal* Goal)
{
    return Goal->Status == MDO_GOAL_ACTIVE && !strcmp(Goal->Reason, "resume_requested");
}

static void MdoGoalReleaseRound(MdoGoal* Goal)
{
    Goal->Run[0] = 0;
    Goal->AgentRun = Goal->EventAnchor = 0u;
    Goal->Epoch[0] = 0;
    Goal->FinishRequested = Goal->BlockRequested = Goal->NewEvidence = false;
}

static bool MdoGoalAnchor(MdoGoalRun* Run)
{
    MdoSessionEventSnapshot* Events = MdoSessionEventReplay(Run->Project, Run->Session, UINT64_MAX, 1u, NULL);
    if (!Events) return false;
    Run->Anchor = MdoSessionEventSnapshotLatestId(Events);
    snprintf(Run->Epoch, sizeof(Run->Epoch), "%s", MdoSessionEventSnapshotEpoch(Events));
    MdoSessionEventSnapshotRelease(Events);
    return true;
}

static void MdoGoalBind(MdoGoal* Goal, const MdoGoalRun* Run, uint64 AgentRun)
{
    snprintf(Goal->Run, sizeof(Goal->Run), "%s", Run->Run);
    snprintf(Goal->Epoch, sizeof(Goal->Epoch), "%s", Run->Epoch);
    Goal->AgentRun = AgentRun;
    Goal->EventAnchor = Run->Anchor;
}

/* Formatting-only edits cannot prove progress. Keep punctuation, case
 * and the distinction between a word boundary and no boundary. */
static bool MdoGoalEvidenceChanged(cstr Previous, cstr Current)
{
    bool First = true;
    for (;;) {
        size_t A = strspn(Previous, " \t\r\n"), B = strspn(Current, " \t\r\n");
        Previous += A;
        Current += B;
        if (*Previous != *Current) return true;
        if (!*Previous) return false;
        if (!First && (!!A != !!B)) return true;
        First = false;
        ++Previous; ++Current;
    }
}

static uint64 MdoGoalTokenSum(uint64 Left, uint64 Right)
{
    return Left > UINT64_MAX - Right ? UINT64_MAX : Left + Right;
}

static bool MdoGoalToolConflict(cstr Reason)
{
    return Reason && (!strcmp(Reason, "goal_tool_disallowed_by_role") ||
        !strcmp(Reason, "goal_tool_choice_conflict") || !strcmp(Reason, "goal_requires_tool_capable_model") ||
        !strcmp(Reason, "goal_schema_changed") || !strcmp(Reason, "goal_missing_from_model_request") ||
        !strcmp(Reason, "goal_native_binding_missing") || !strcmp(Reason, "duplicate_goal_tool"));
}

static bool MdoGoalRoundEvents(const char* Project, const char* Session,
    const MdoGoal* Goal, bool* Done, bool* Success, uint64* Tokens, bool* ToolConflict)
{
    uint64 Cursor = Goal->EventAnchor;
    bool Start = false;
    *Done = false;
    *Success = false;
    *Tokens = 0u;
    for (;;) {
        MdoSessionEventSnapshot* Events = MdoSessionEventReplay(Project, Session,
            Cursor, 256u, NULL);
        if (!Events) return false;
        bool Valid = (!Goal->EventAnchor || !strcmp(Goal->Epoch, MdoSessionEventSnapshotEpoch(Events))) &&
            !MdoSessionEventSnapshotHistoryLost(Events);
        for (size_t i = 0u; Valid && i < MdoSessionEventSnapshotCount(Events); ++i) {
            MdoSessionEventInfo Event = {0}; Event.Size = sizeof(Event);
            Valid = MdoSessionEventSnapshotAt(Events, i, &Event);
            if (!Valid || Event.Source.Member[0] ||
                (!Event.AgentDepth && Event.RunId != Goal->AgentRun)) continue;
            if (!Event.AgentDepth && Event.Kind == XWORK_EVENT_AGENT_START)
                Start = !strcmp(Goal->Run, Event.GoalHostRunId);
            if (!Start) continue;
            if (!Event.AgentDepth && Event.Kind == XWORK_EVENT_ERROR && MdoGoalToolConflict(Event.Text))
                *ToolConflict = true;
            if (Event.Kind == XWORK_EVENT_MODEL_DONE && Event.Success) {
                if (!Event.AgentDepth) *ToolConflict = false;
                uint64 Usage = Event.TotalTokens ? Event.TotalTokens :
                    MdoGoalTokenSum(Event.InputTokens, Event.OutputTokens);
                *Tokens = MdoGoalTokenSum(*Tokens, Usage);
            }
            if (!Event.AgentDepth && Event.Kind == XWORK_EVENT_AGENT_DONE && !strcmp(Goal->Run, Event.GoalHostRunId)) {
                *Done = true;
                *Success = Event.Success;
                break;
            }
        }
        uint64 Next = MdoSessionEventSnapshotNextCursor(Events);
        MdoSessionEventSnapshotRelease(Events);
        if (!Valid) return false;
        if (*Done || Next <= Cursor) return Start;
        Cursor = Next;
    }
}

static bool MdoGoalSettle(const char* Project, const char* Session, MdoGoal* Goal,
    bool Interrupted, bool Steered, bool Failed, MdoDispatchRetry* Retry)
{
    if (!Goal->AgentRun) {
        if (Interrupted && Goal->Status == MDO_GOAL_ACTIVE && !MdoGoalResumeRequested(Goal))
            MdoGoalStatusSet(Goal, MDO_GOAL_WAITING, "review_run");
        MdoGoalReleaseRound(Goal);
        return true;
    }
    if (strcmp(Retry->Settling, Goal->Run)) {
        snprintf(Retry->Settling, sizeof(Retry->Settling), "%s", Goal->Run);
        Retry->SettlementReads = 0u;
    } else if (Retry->SettlementReads && !MdoDeadlineExpired(Retry->ReadAfter)) return false;
    bool Done, Success = false, ToolConflict = false;
    uint64 Tokens;
    bool Read = MdoGoalRoundEvents(Project, Session, Goal, &Done, &Success, &Tokens, &ToolConflict);
    /* A terminal run may be visible before its final event. Leave the
     * original binding intact while re-reading; never start another model
     * turn or charge the round twice to repair a missing snapshot. */
    /* An empty, lagging snapshot after restart must not erase usage from
     * the interrupted round. A genuine interruption can lack a done event. */
    bool Incomplete = Read && !Done && ((!Interrupted && !Failed) ||
        (!Tokens && Retry->SettlementReads < 2u));
    if ((!Read || Incomplete) && Retry->SettlementReads < 5u) {
        Retry->ReadAfter = MdoDeadlineAfterUs(250000u << Retry->SettlementReads++);
        return false;
    }
    if (!Read) {
        Done = false;
        Tokens = 0u;
    }
    if (Failed) Success = false;
    /* Continue can be requested while the stopped run is still unwinding. */
    bool StoppedRound = !strcmp(Goal->InterruptedRun, Goal->Run) &&
        (Goal->Status == MDO_GOAL_PAUSED || MdoGoalResumeRequested(Goal)) && !Success;
    /* A steering cancellation belongs to an arriving user instruction. */
    if (Goal->Status == MDO_GOAL_ACTIVE && !Steered && !StoppedRound) {
        if (Goal->Budget && MdoGoalTokenSum(Goal->Tokens, Tokens) >= Goal->Budget)
            MdoGoalStatusSet(Goal, MDO_GOAL_BUDGET, "budget");
        else if (!Done || !Success)
            MdoGoalStatusSet(Goal, MDO_GOAL_WAITING, ToolConflict ? "tool_conflict" :
                Interrupted ? "interrupted" : "review_run");
        else if (Goal->FinishRequested)
            MdoGoalStatusSet(Goal, MDO_GOAL_COMPLETE, "");
        else if (Goal->BlockRequested)
            MdoGoalStatusSet(Goal, MDO_GOAL_BLOCKED, "reported_blocker");
        else {
            Goal->IdleRounds = Goal->NewEvidence ? 0u : Goal->IdleRounds + 1u;
            if (Goal->IdleRounds >= 3u) MdoGoalStatusSet(Goal, MDO_GOAL_BLOCKED, "no_progress");
        }
    }
    if (Done) ++Goal->Rounds;
    Goal->Tokens = MdoGoalTokenSum(Goal->Tokens, Tokens);
    if (Done && Success) Goal->RecoveryChecked = false;
    bool Recover = Read && !ToolConflict && Goal->Status == MDO_GOAL_WAITING && Interrupted && !Done;
    if (!ToolConflict && Goal->Status == MDO_GOAL_WAITING && Interrupted && Done && !Success) {
        char Saved[MDO_RUN_ID_CAPACITY];
        bool Stopped, Shutdown;
        Recover = MdoRunRestartRead(Project, Session, Saved, &Stopped, &Shutdown) &&
            Shutdown && !Stopped && !strcmp(Saved, Goal->Run);
    }
    /* Retain the owner even when a failed round requires a manual continue.
     * This must not opt that round into automatic restart. */
    if (Recover || (Goal->Status == MDO_GOAL_WAITING && !Success)) {
        snprintf(Goal->InterruptedRun, sizeof(Goal->InterruptedRun), "%s", Goal->Run);
        Goal->RecoveryChecked = !Recover;
    } else if (!StoppedRound) Goal->InterruptedRun[0] = 0;
    if (Goal->Status == MDO_GOAL_ACTIVE && Goal->Budget && Goal->Tokens >= Goal->Budget)
        MdoGoalStatusSet(Goal, MDO_GOAL_BUDGET, "budget");
    MdoGoalReleaseRound(Goal);
    return true;
}

static cstr MdoGoalQueueBlock(const MdoGoalRun* Run)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    if (!MdoQueueRunPath(Path, Run->Project, Run->Session)) return "waiting_storage";
    MdoQueue Queue;
    if (!MdoQueueRead(Path, Run->Project, Run->Session, &Queue)) return "waiting_storage";
    bool Ok = MdoQueueIdleForGoal(&Queue) ||
         ((Run->Recover || Run->ManualResume) && Run->QueueWaitRun && Queue.Managed && Queue.Count &&
          Queue.Items[0].State == MDO_QUEUE_PENDING && Queue.Paused &&
          !Queue.CancelRunId[0] && (!strcmp(Queue.Error, "queue_previous_run_unknown") ||
             (Run->ManualResume && !strcmp(Queue.Error, "queue_stopped"))) &&
          (!Queue.LastRunId[0] || !strcmp(Queue.LastRunId, Run->QueueWaitRun)));
    MdoQueueRelease(&Queue);
    return Ok ? NULL : "waiting_queue";
}

static bool MdoGoalCanStart(const MdoGoal* Goal, const MdoGoalRun* Run)
{
    bool Ready = (!Goal->Budget || Goal->Tokens < Goal->Budget) &&
        (Goal->Status == MDO_GOAL_ACTIVE ||
        (Run->Recover && Goal->Status == MDO_GOAL_WAITING && !Goal->RecoveryChecked &&
            !strcmp(Goal->Reason, "interrupted")));
    return Ready && Goal->Generation == Run->Generation &&
        (!Goal->Member || Goal->Member == MdoAccountMemberIdentity()) &&
        !MdoGoalQueueBlock(Run);
}

static bool MdoGoalReserve(void* Value, const char* RunId, xwork_error* Error)
{
    MdoGoalRun* Run = (MdoGoalRun*)Value;
    if (!MdoGoalAnchor(Run)) return false;
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoGoalRead(Run->Project, Run->Session, &Goal) && !Goal.Run[0] &&
        MdoGoalCanStart(&Goal, Run);
    if (Ok) {
        Run->PreviousStatus = Goal.Status;
        Run->PreviousRecoveryChecked = Goal.RecoveryChecked;
        snprintf(Run->PreviousReason, sizeof(Run->PreviousReason), "%s", Goal.Reason);
        if (Run->Recover && !Run->ManualResume) {
            MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, "");
            Goal.RecoveryChecked = true;
        }
        if (!Goal.Member) Goal.Member = MdoAccountMemberIdentity();
        snprintf(Run->Run, sizeof(Run->Run), "%s", RunId);
        MdoGoalBind(&Goal, Run, 0u);
        Ok = MdoGoalWrite(Run->Project, Run->Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (!Ok && Error) {
        Error->eCode = XWORK_ERROR_CONTEXT;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", "goal_admission_changed");
    }
    return Ok;
}

static bool MdoGoalPrepare(void* Value, const char* RunId, uint64 AgentRun)
{
    MdoGoalRun* Run = (MdoGoalRun*)Value;
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoGoalRead(Run->Project, Run->Session, &Goal) &&
        !strcmp(Goal.Run, RunId) && MdoGoalCanStart(&Goal, Run);
    if (Ok) {
        if (Run->ManualResume) {
            MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, "");
            Goal.RecoveryChecked = Run->Recover;
        }
        Goal.AgentRun = AgentRun;
        Ok = MdoGoalWrite(Run->Project, Run->Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    return Ok;
}

static void MdoGoalRecoveryNeedsReview(const MdoGoalRun* Run, const char* Reason)
{
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Changed = MdoGoalRead(Run->Project, Run->Session, &Goal) &&
        !Goal.Run[0] && Goal.Generation == Run->Generation &&
        (Run->ManualResume ? MdoGoalResumeRequested(&Goal) :
         Goal.Status == MDO_GOAL_WAITING || (Run->RestartRun && Goal.Status == MDO_GOAL_ACTIVE));
    if (Changed) {
        MdoGoalStatusSet(&Goal, MDO_GOAL_WAITING, Reason);
        Goal.RecoveryChecked = true;
        Changed = MdoGoalWrite(Run->Project, Run->Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Changed) MdoGoalChanged();
}

static bool MdoGoalRecoverable(const MdoGoal* Goal)
{
    return Goal->Status == MDO_GOAL_WAITING && !Goal->RecoveryChecked &&
        Goal->InterruptedRun[0] && !strcmp(Goal->Reason, "interrupted");
}

/* A user turn can own this session while the goal has no bound round. Its
 * wait takes precedence over a saved resume request, without charging that
 * turn to the goal or submitting the user's input again. Never persist this
 * projection, or resolve the queue while a live turn owns the session. */
static xvalue* MdoGoalPublicValue(const MdoGoal* Goal, cstr Project, cstr Session)
{
    if (Goal->Status != MDO_GOAL_ACTIVE)
        return MdoGoalValue(Goal, Goal->Status == MDO_GOAL_WAITING ?
            "waiting_recovery" : MdoGoalStatuses[Goal->Status]);
    MdoRunInfo Run = {.Size = sizeof(Run)};
    if (MdoRunGetActive(Project, Session, &Run)) {
        cstr Activity = MdoRunActivity(&Run);
        if (!strcmp(Activity, "running") && strcmp(Goal->Run, Run.Id)) Activity = "waiting_turn";
        if (!strcmp(Activity, "starting") && Run.Resume) Activity = "waiting_recovery";
        return MdoGoalValue(Goal, Activity);
    }
    if (Goal->Run[0]) return MdoGoalValue(Goal, "finishing");
    MdoGoalRun Pending = {.Project = Project, .Session = Session,
        .ManualResume = MdoGoalResumeRequested(Goal),
        .QueueWaitRun = Goal->InterruptedRun[0] ? Goal->InterruptedRun : NULL};
    xrtMutexLock(g_MdoQueueLock);
    cstr Block = MdoGoalQueueBlock(&Pending);
    xrtMutexUnlock(g_MdoQueueLock);
    return MdoGoalValue(Goal, Block ? Block :
        Pending.ManualResume ? "waiting_recovery" : "active");
}

static bool MdoGoalOwnsQueueRecovery(const MdoSessionInfo* Session, const char* InterruptedRun)
{
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Owns = MdoGoalRead(Session->ProjectId, Session->Id, &Goal) &&
        ((Goal.Status == MDO_GOAL_ACTIVE && !strcmp(Goal.Run, InterruptedRun)) ||
         (Goal.Status == MDO_GOAL_WAITING && !strcmp(Goal.InterruptedRun, InterruptedRun)));
    xrtMutexUnlock(g_MdoQueueLock);
    return Owns;
}

static void MdoGoalDispatch(const MdoSessionInfo* Session, bool AllowStart,
    const char* SteeringRun, const char* QueueWaitRun, cstr RestartRun, bool* RetryRestart,
    MdoDispatchRetry* Retry)
{
    MdoGoal Goal;
    MdoGoalRun Run = {0};
    Run.Project = Session->ProjectId;
    Run.Session = Session->Id;
    Run.QueueWaitRun = QueueWaitRun;
    bool Changed = false, Start = false, VerifyPredecessor = false;
    bool Idle = AllowStart && !MdoSessionRuntimeOpen(Run.Project, Run.Session);
    xrtMutexLock(g_MdoQueueLock);
    if (MdoGoalRead(Run.Project, Run.Session, &Goal)) {
        if (Goal.Run[0]) {
            MdoRunInfo Info = {0}; Info.Size = sizeof(Info);
            bool Found = MdoRunGetInfo(Goal.Run, &Info);
            if (!Found || Info.Terminal) {
                uint64 Revision = Goal.Revision;
                xrtMutexUnlock(g_MdoQueueLock);
                if (!MdoGoalSettle(Run.Project, Run.Session, &Goal, !Found || Info.CancelRequested,
                    SteeringRun[0] && !strcmp(SteeringRun, Goal.Run),
                    Found && Info.State != XWORK_RUN_SUCCEEDED, Retry)) return;
                xrtMutexLock(g_MdoQueueLock);
                MdoGoal Current;
                Changed = MdoGoalRead(Run.Project, Run.Session, &Current) &&
                    Current.Revision == Revision && MdoGoalWrite(Run.Project, Run.Session, &Goal);
            }
        } else if (Idle) {
            bool Recoverable = MdoGoalRecoverable(&Goal);
            if ((Goal.Status == MDO_GOAL_ACTIVE || Recoverable) && Goal.Budget && Goal.Tokens >= Goal.Budget) {
                MdoGoalStatusSet(&Goal, MDO_GOAL_BUDGET, "budget");
                Changed = MdoGoalWrite(Run.Project, Run.Session, &Goal);
            } else if ((Goal.Status == MDO_GOAL_ACTIVE || Recoverable) && Goal.Member &&
                Goal.Member != MdoAccountMemberIdentity()) {
                MdoGoalStatusSet(&Goal, MDO_GOAL_WAITING, "account_changed");
                Changed = MdoGoalWrite(Run.Project, Run.Session, &Goal);
            }
            Run.Recover = MdoGoalRecoverable(&Goal);
            Run.ManualResume = MdoGoalResumeRequested(&Goal);
            if (Goal.Status == MDO_GOAL_ACTIVE && !Run.ManualResume && !Goal.InterruptedRun[0])
                Run.RestartRun = RestartRun;
            Run.Generation = Goal.Generation;
            // Older goals lack the stopped run id. Only a manual request may
            // reconstruct it, and only after matching the held queue to history.
            VerifyPredecessor = Run.ManualResume && QueueWaitRun && !Goal.InterruptedRun[0];
            Start = VerifyPredecessor || (Goal.Status == MDO_GOAL_ACTIVE && !QueueWaitRun) ||
                ((Run.Recover || Run.ManualResume) &&
                 (!QueueWaitRun || !strcmp(Goal.InterruptedRun, QueueWaitRun)));
        }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Changed) MdoGoalChanged();
    if (!Start) return;

    char Prompt[MDO_GOAL_TEXT + 3u * MDO_GOAL_NOTE + 1280u];
    cstr Reminder = Goal.IdleRounds >= 2u ?
        "Two rounds recorded no new evidence. This is the last round before automatic pause. "
        "Try a different concrete step or report the verified blocker with goal(update). " :
        Goal.IdleRounds ?
        "The previous round recorded no new evidence. Check what changed and adjust the approach. " : "";
    snprintf(Prompt, sizeof(Prompt),
        "Continue the active goal in this conversation. Use goal(get) for the current record. "
        "Make concrete progress and record evidence with goal(update). Request completion only after "
        "checking each acceptance criterion. Record what you verified and how. A plan alone is not "
        "evidence. Include a specific next_step for unfinished work. %s\n\n"
        "Objective:\n%s\n\nAcceptance criteria:\n%s\n\nEvidence so far:\n%s\n\nSuggested next step:\n%s",
        Reminder, Goal.Objective, Goal.Criteria, Goal.Evidence, Goal.Next);
    MdoRunStartOptions Options;
    MdoRunStartOptionsInit(&Options);
    Options.ProjectId = Run.Project;
    Options.SessionId = Run.Session;
    Options.Prompt = Prompt;
    Options.Origin = MDO_ORIGIN_UNKNOWN;
    Options.GoalContinuation = true;
    Options.OnReserved = MdoGoalReserve;
    Options.OnPrepared = MdoGoalPrepare;
    Options.PreparedUserData = &Run;
    MdoRecoveryView View = {0};
    xwork_recovery_decision Decisions[MDO_API_RECOVERY_CALL_MAX];
    xwork_resume_options Resume;
    xwork_error Error = {0};
    if (Run.Recover || Run.ManualResume || Run.RestartRun) {
        if (!MdoApiRecoveryInspect(Run.Project, Run.Session, &View, &Error)) {
            if (MdoApiRecoveryRetryable(&Error)) {
                if (Run.RestartRun) *RetryRestart = true;
            } else
                MdoGoalRecoveryNeedsReview(&Run, "start_unavailable");
            return;
        }
        if (VerifyPredecessor && (!View.Required || strcmp(View.GoalRun, QueueWaitRun))) {
            MdoApiRecoveryUnit(&View);
            MdoGoalRecoveryNeedsReview(&Run, "review_run");
            return;
        }
        if (View.Required) {
            if (!View.StableHistory || View.CheckpointUnavailable) {
                if (Run.RestartRun) *RetryRestart = true;
                MdoApiRecoveryUnit(&View);
                return;
            }
            cstr Previous = Run.RestartRun ? Run.RestartRun : Goal.InterruptedRun;
            bool Owned = View.GoalRun[0] && (!Previous[0] || !strcmp(View.GoalRun, Previous));
            if (!Owned || (!Run.ManualResume && !View.Interrupted) ||
                !MdoApiRecoveryPlan(&View, Decisions, MDO_API_RECOVERY_CALL_MAX, &Resume)) {
                MdoApiRecoveryUnit(&View);
                MdoGoalRecoveryNeedsReview(&Run, "review_run");
                return;
            }
            Run.Recover = true;
            Options.Prompt = NULL;
            Options.Resume = true;
            Options.AutomaticRecovery = !Run.ManualResume;
            Options.RecoveryToken = View.Token;
            Options.ResumeOptions = &Resume;
        } else if (Run.Recover && !Run.ManualResume) {
            MdoApiRecoveryUnit(&View);
            MdoGoalRecoveryNeedsReview(&Run, "review_run");
            return;
        }
    }

    bool Attempted = false;
    bool Started = MdoRunStartWithOutcome(&Options, NULL, &Error, &Attempted);
    MdoApiRecoveryUnit(&View);
    if (Started) {
        if (QueueWaitRun) MdoApiQueueFollowRecovery(Run.Project, Run.Session, Run.Run, QueueWaitRun);
        return;
    }
    if (Run.RestartRun && !Attempted && MdoApiRecoveryRetryable(&Error)) *RetryRestart = true;
    if (Attempted || !Run.Run[0]) return;

    xrtMutexLock(g_MdoQueueLock);
    Changed = MdoGoalRead(Run.Project, Run.Session, &Goal) && !strcmp(Goal.Run, Run.Run);
    if (Changed) {
        MdoGoalReleaseRound(&Goal);
        if (Goal.Status == MDO_GOAL_ACTIVE && Goal.Generation == Run.Generation) {
            /* Admission may have consumed the one automatic recovery attempt.
             * With no worker started, a transient failure must restore it. */
            if (MdoApiRecoveryRetryable(&Error) || MdoGoalQueueBlock(&Run)) {
                MdoGoalStatusSet(&Goal, Run.PreviousStatus, Run.PreviousReason);
                Goal.RecoveryChecked = Run.PreviousRecoveryChecked;
            } else if (!Goal.Member || Goal.Member == MdoAccountMemberIdentity()) {
                MdoGoalStatusSet(&Goal, MDO_GOAL_WAITING,
                    MdoGoalToolConflict(Error.sMessage) ? "tool_conflict" :
                    Run.Recover || !strcmp(Error.sMessage, "goal_recovery_required") ? "interrupted" : "start_unavailable");
                Goal.RecoveryChecked = true;
            }
        }
        Changed = MdoGoalWrite(Run.Project, Run.Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Changed) MdoGoalChanged();
}

/* A prompt can create or update a goal during an ordinary run. Merely
 * having the goal tool available does not make that run a goal round. */
bool MdoGoalOwnsTurn(const char* Project, const char* Session, const char* RunId)
{
    if (!g_MdoQueueLock || !RunId || !RunId[0]) return false;
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Owns = MdoGoalRead(Project, Session, &Goal) &&
        (!strcmp(Goal.Run, RunId) || !strcmp(Goal.InterruptedRun, RunId));
    xrtMutexUnlock(g_MdoQueueLock);
    return Owns;
}

bool MdoGoalPauseForStop(const char* Project, const char* Session, const char* RunId)
{
    MdoGoal Goal;
    if (!g_MdoQueueLock) return true;
    xrtMutexLock(g_MdoQueueLock);
    MdoRunInfo Target = {.Size = sizeof(Target)};
    if (!MdoRunGetActive(Project, Session, &Target) || strcmp(Target.Id, RunId) || Target.Finishing) {
        xrtMutexUnlock(g_MdoQueueLock);
        return true;
    }
    bool Ok = MdoGoalRead(Project, Session, &Goal);
    bool Changed = Ok && (Goal.Status == MDO_GOAL_ACTIVE || Goal.Status == MDO_GOAL_WAITING ||
        (Goal.Status == MDO_GOAL_PAUSED && strcmp(Goal.Reason, "stopped")));
    if (Changed) {
        if (Goal.Run[0]) snprintf(Goal.InterruptedRun, sizeof(Goal.InterruptedRun), "%s", Goal.Run);
        MdoGoalStatusSet(&Goal, MDO_GOAL_PAUSED, "stopped");
        ++Goal.Generation;
        Ok = MdoGoalWrite(Project, Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Changed && Ok) MdoGoalChanged();
    return Ok;
}

bool MdoApiGoalRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY];
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoSessionStatus Status;
    if (!MdoQueuePath(Context, Path, &Status, Project, Session))
        return MdoApiReplyError(Context, 404u, "session_not_found", "The requested session does not exist", NULL);
    bool Write = Context->Request->head->MethodCode == XHTTP_METHOD_PUT;
    MdoApiJsonBody Body = {0};
    uint64 Expected = 0u;
    if (Write) {
        if (Context->ApplicationContext && mdoCallOrigin(Context->ApplicationContext) != MDO_ORIGIN_USER)
            return MdoApiReplyError(Context, 403u, "goal_user_required", "Only the user can control goal scheduling", NULL);
        if (Status != MDO_SESSION_ACTIVE)
            return MdoApiReplyError(Context, 409u, "goal_session_inactive", "Activate the session before changing its goal", NULL);
        if (MdoApiExpectedRevision(Context, &Expected) != MDO_API_PRECONDITION_OK)
            return MdoApiReplyError(Context, 428u, "precondition_required", "Read the goal before changing it", NULL);
        MdoApiBodyStatus Read = MdoApiJsonBodyReadBounded(Context, &Body, MDO_GOAL_FILE_LIMIT);
        if (Read != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Read);
    }
    MdoGoal Goal;
    uint16 Failure = 0u;
    xrtMutexLock(g_MdoQueueLock);
    if (!MdoGoalRead(Project, Session, &Goal)) Failure = 503u;
    else if (Write && Goal.Revision != Expected) Failure = 412u;
    else if (Write) {
        char Action[16];
        size_t Fields = xrtValueCount(Body.Value);
        bool Valid = xrtValueType(Body.Value) == XVALUE_OBJECT &&
            MdoGoalText(Body.Value, "action", Action, sizeof(Action), true);
        if (Valid && (!strcmp(Action, "create") || !strcmp(Action, "edit"))) {
            bool Create = !strcmp(Action, "create");
            uint64 Budget = Create ? 0u : Goal.Budget;
            const xvalue* BudgetValue = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("token_budget"));
            const xvalue* Criteria = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("criteria"));
            if ((Create && ((Goal.Status != MDO_GOAL_NONE && Goal.Status != MDO_GOAL_COMPLETE) || Goal.Run[0])) ||
                (!Create && (Goal.Status == MDO_GOAL_NONE || Goal.Status == MDO_GOAL_COMPLETE))) Failure = 409u;
            else if (Fields != 2u + (BudgetValue != NULL) + (Criteria != NULL) ||
                !MdoGoalText(Body.Value, "objective", Goal.Objective, sizeof(Goal.Objective), true) ||
                !MdoGoalNonblank(Goal.Objective) ||
                (Criteria && !MdoGoalText(Body.Value, "criteria", Goal.Criteria, sizeof(Goal.Criteria), false)) ||
                (BudgetValue && (!MdoQueueUInt(Body.Value, "token_budget", &Budget) ||
                    Budget > UINT64_C(9007199254740991)))) Failure = 422u;
            else {
                if (Create) {
                    Goal.Tokens = Goal.Rounds = 0u;
                    Goal.Member = MdoAccountMemberIdentity();
                    Goal.InterruptedRun[0] = 0;
                    if (!Criteria) Goal.Criteria[0] = 0;
                    MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, "");
                }
                Goal.Budget = Budget;
                Goal.IdleRounds = 0u;
                Goal.RecoveryChecked = false;
                Goal.Evidence[0] = Goal.Next[0] = 0;
                Goal.NewEvidence = Goal.FinishRequested = Goal.BlockRequested = false;
            }
        } else if (!Valid || Fields != 1u || Goal.Status == MDO_GOAL_NONE) Failure = 422u;
        else if (!strcmp(Action, "pause") && Goal.Status == MDO_GOAL_ACTIVE)
            MdoGoalStatusSet(&Goal, MDO_GOAL_PAUSED, "");
        else if (!strcmp(Action, "resume") && Goal.Status != MDO_GOAL_COMPLETE) {
            if ((Goal.Budget && Goal.Tokens >= Goal.Budget) ||
                (Goal.Member && Goal.Member != MdoAccountMemberIdentity())) Failure = 409u;
            else {
                bool Resume = Goal.Status == MDO_GOAL_PAUSED || Goal.InterruptedRun[0] ||
                    MdoGoalResumeRequested(&Goal) || !strcmp(Goal.Reason, "interrupted") ||
                    !strcmp(Goal.Reason, "review_run");
                if (Resume && !Goal.InterruptedRun[0] && Goal.Run[0])
                    snprintf(Goal.InterruptedRun, sizeof(Goal.InterruptedRun), "%s", Goal.Run);
                Goal.IdleRounds = 0u;
                Goal.RecoveryChecked = false;
                MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, Resume ? "resume_requested" : "");
            }
        } else if (!strcmp(Action, "clear")) {
            uint64 Revision = Goal.Revision, Generation = Goal.Generation;
            memset(&Goal, 0, sizeof(Goal));
            Goal.Revision = Revision;
            Goal.Generation = Generation;
        } else Failure = 422u;
        if (!Failure) {
            ++Goal.Generation;
            if (!MdoGoalWrite(Project, Session, &Goal)) Failure = 503u;
        }
    }
    xrtMutexUnlock(g_MdoQueueLock);
    MdoApiJsonBodyUnit(&Body);
    if (Failure == 412u)
        return MdoApiReplyError(Context, Failure, "goal_changed", "The goal changed. Read it again before saving.", NULL);
    if (Failure == 409u)
        return MdoApiReplyError(Context, Failure, "goal_state_conflict", "The goal state or budget prevents this operation", NULL);
    if (Failure == 422u)
        return MdoApiReplyError(Context, Failure, "goal_invalid", "Check the goal action, objective and budget", NULL);
    if (Failure)
        return MdoApiReplyError(Context, Failure, "goal_unavailable", "The goal could not be read or saved", NULL);
    if (Write) MdoGoalChanged();
    return MdoApiReplySuccessTakeRevision(Context, 200u, MdoGoalPublicValue(&Goal, Project, Session), Goal.Revision);
}

typedef struct MdoGoalToolBinding {
    MdoGoalRun Run;
    xwork_agent* Owner;
    MdoAgentSession* SessionOwner; /* The session owns this binding. */
    bool UserCreate;
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY];
} MdoGoalToolBinding;

static bool MdoGoalExplicitPrompt(const char* Prompt)
{
    static const char* const Starts[] = {
        "开启一项长期任务", "开启一个长期任务", "开启长期任务",
        "启动一项长期任务", "启动长期任务", "创建长期任务", "创建一个长期目标",
        "设置一个长期目标", "开一个长期任务", "start a long-running task",
        "start a long running task", "start a goal", "set a goal", "create a goal"
    };
    if (!Prompt) return false;
    Prompt += strspn(Prompt, " \t\r\n");
    if (!strncmp(Prompt, "请", sizeof("请") - 1u)) {
        Prompt += sizeof("请") - 1u;
        Prompt += strspn(Prompt, " \t");
    }
    for (size_t i = 0; i < sizeof(Starts) / sizeof(Starts[0]); ++i) {
        const unsigned char* Prefix = (const unsigned char*)Starts[i];
        size_t n = 0u;
        while (Prefix[n] && Prompt[n]) {
            unsigned char Byte = (unsigned char)Prompt[n];
            if (Byte >= 'A' && Byte <= 'Z') Byte += 'a' - 'A';
            if (Byte != Prefix[n]) break;
            ++n;
        }
        if (!Prefix[n] && MdoGoalNonblank(Prompt + n) && (Prefix[0] >= 0x80u ||
            strchr(" \r\n\t:,", Prompt[n]))) return true;
    }
    return false;
}

static xwork_result MdoGoalToolPermissions(void* Data, const xwork_tool_context* Context,
    const char* Arguments, xwork_permission_resource_writer* Writer, xwork_error* Error)
{
    (void)Context;
    (void)Arguments;
    (void)Error;
    const MdoGoalToolBinding* Binding = Data;
    return xworkPermissionResourceWriterAdd(Writer, XWORK_RESOURCE_SCHEDULE,
        XWORK_RESOURCE_ACCESS_CONTROL, Binding->Session) ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static const char* MdoGoalUnexpectedField(const xvalue* Input, const char* Action,
    const char* const* Fields, size_t Count, char Detail[160])
{
    for (size_t i = 0; i < xrtValueCount(Input); ++i) {
        xstrview Key = {0};
        xrtValueObjectAt(Input, i, &Key);
        if (xrtStrEqual(Key, XRT_STR_LITERAL("action"))) continue;
        size_t Field = 0;
        while (Field < Count && !xrtStrEqual(Key, xrtStrView(Fields[Field]))) ++Field;
        if (Field == Count) {
            if (!Key.Size || Key.Size > 64u)
                return "Remove unrecognized fields and retry the goal action";
            for (size_t j = 0; j < Key.Size; ++j) {
                char Byte = Key.Data[j];
                if ((Byte < 'a' || Byte > 'z') && (Byte < 'A' || Byte > 'Z') &&
                    (Byte < '0' || Byte > '9') && Byte != '_' && Byte != '-')
                    return "Remove unrecognized fields and retry the goal action";
            }
            snprintf(Detail, 160u, "goal.%s does not accept field '%.*s'. Remove it and retry.",
                Action, (int)Key.Size, Key.Data);
            return Detail;
        }
    }
    return NULL;
}

static xwork_result MdoGoalToolExecute(void* Data, const xwork_tool_context* Context,
    const char* Arguments, xwork_tool_output* Output, xwork_error* Error)
{
    (void)Error;
    MdoGoalToolBinding* Binding = (MdoGoalToolBinding*)Data;
    MdoGoalRun* Run = &Binding->Run;
    if (!Context || Context->pAgent != Binding->Owner || !Context->uRunId ||
        (Context->pCancel && xrtCancelRequested(Context->pCancel)))
        return xworkToolOutputSet(Output, false, "Goal tools belong to the current main conversation run") ?
            XWORK_RESULT_OK : XWORK_RESULT_ERROR;
    xvalue* Input = xrtJsonParse(xrtStrView(Arguments));
    char Action[16];
    char Detail[160];
    MdoGoal Goal;
    bool Changed = false;
    const char* Failure = NULL;
    xrtMutexLock(g_MdoQueueLock);
    if (!MdoGoalRead(Run->Project, Run->Session, &Goal)) Failure = "The goal could not be read";
    else if (Goal.Member && Goal.Member != MdoAccountMemberIdentity())
        Failure = "The goal belongs to another account";
    else if (xrtValueType(Input) != XVALUE_OBJECT ||
        !MdoGoalText(Input, "action", Action, sizeof(Action), true))
        Failure = "Send a JSON object with action set to get, create, or update";
    else if (!strcmp(Action, "get")) {
        Failure = MdoGoalUnexpectedField(Input, Action, NULL, 0u, Detail);
    } else if (!strcmp(Action, "create")) {
        static const char* const Fields[] = {"objective", "criteria", "next_step", "result"};
        const char* Unexpected = MdoGoalUnexpectedField(Input, Action, Fields, sizeof(Fields) / sizeof(*Fields), Detail);
        char Result[16];
        if (!Binding->UserCreate || Goal.Generation != Run->Generation || Goal.Run[0] ||
            (Goal.Status != MDO_GOAL_NONE && Goal.Status != MDO_GOAL_COMPLETE))
            Failure = "Creating a goal requires the current user's explicit long-task request and an available goal slot";
        else if (Unexpected) Failure = Unexpected;
        else if (!MdoGoalText(Input, "objective", Goal.Objective, sizeof(Goal.Objective), true) ||
            !MdoGoalNonblank(Goal.Objective))
            Failure = "goal.create requires a nonblank objective of at most 8192 UTF-8 bytes";
        else if (!MdoGoalText(Input, "criteria", Goal.Criteria, sizeof(Goal.Criteria), false))
            Failure = "goal.create criteria must be text of at most 4096 UTF-8 bytes";
        else if (!MdoGoalText(Input, "next_step", Goal.Next, sizeof(Goal.Next), false))
            Failure = "goal.create next_step must be text of at most 4096 UTF-8 bytes";
        else if (xrtValueObjectHas(Input, XRT_STR_LITERAL("result")) &&
            (!MdoGoalText(Input, "result", Result, sizeof(Result), true) || strcmp(Result, "progress")))
            Failure = "Omit result when creating a goal, or use progress. Use goal.update with evidence to report complete or blocked.";
        else {
            Goal.Evidence[0] = 0;
            Goal.Tokens = Goal.Budget = Goal.Rounds = Goal.IdleRounds = 0u;
            Goal.Member = MdoAccountMemberIdentity();
            Goal.InterruptedRun[0] = 0;
            Goal.RecoveryChecked = false;
            Goal.NewEvidence = Goal.FinishRequested = Goal.BlockRequested = false;
            ++Goal.Generation;
            MdoGoalBind(&Goal, Run, Context->uRunId);
            MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, "");
            Changed = MdoGoalWrite(Run->Project, Run->Session, &Goal);
            if (Changed) Run->Generation = Goal.Generation;
            else Failure = "The goal could not be saved";
        }
    } else if (!strcmp(Action, "update")) {
        static const char* const Fields[] = {"generation", "evidence", "next_step", "result"};
        const char* Unexpected = MdoGoalUnexpectedField(Input, Action, Fields, sizeof(Fields) / sizeof(*Fields), Detail);
        char Evidence[MDO_GOAL_NOTE + 1u], Next[MDO_GOAL_NOTE + 1u], Result[16];
        uint64 Generation;
        if (Goal.Status != MDO_GOAL_ACTIVE || (Goal.Budget && Goal.Tokens >= Goal.Budget) ||
            Goal.Generation != Run->Generation ||
            (Goal.Run[0] && strcmp(Goal.Run, Run->Run)))
            Failure = "The goal changed or is paused. Use get to inspect its current state.";
        else if (Unexpected) Failure = Unexpected;
        else if (!MdoQueueUInt(Input, "generation", &Generation) || Generation != Goal.Generation)
            Failure = "goal.update requires the current generation. Use goal.get to read it.";
        else if (!MdoGoalText(Input, "evidence", Evidence, sizeof(Evidence), true) || !MdoGoalNonblank(Evidence))
            Failure = "goal.update requires nonblank evidence of at most 4096 UTF-8 bytes";
        else if (!MdoGoalText(Input, "next_step", Next, sizeof(Next), false))
            Failure = "goal.update next_step must be text of at most 4096 UTF-8 bytes";
        else if (!MdoGoalText(Input, "result", Result, sizeof(Result), false) ||
            (Result[0] && strcmp(Result, "progress") && strcmp(Result, "complete") && strcmp(Result, "blocked")))
            Failure = "goal.update result must be omitted or set to progress, complete, or blocked";
        else {
            if (!Goal.Run[0]) MdoGoalBind(&Goal, Run, Context->uRunId);
            if (MdoGoalEvidenceChanged(Goal.Evidence, Evidence)) Goal.NewEvidence = true;
            snprintf(Goal.Evidence, sizeof(Goal.Evidence), "%s", Evidence);
            snprintf(Goal.Next, sizeof(Goal.Next), "%s", Next);
            Goal.FinishRequested = !strcmp(Result, "complete");
            Goal.BlockRequested = !strcmp(Result, "blocked");
            Changed = MdoGoalWrite(Run->Project, Run->Session, &Goal);
            if (!Changed) Failure = "The goal could not be saved";
        }
    } else Failure = "Choose get, create, or update";
    xrtMutexUnlock(g_MdoQueueLock);
    xrtValueRelease(Input);
    if (Changed) {
        MdoAgentSessionBindGoal(Binding->SessionOwner,Goal.Budget,Goal.Tokens);
        MdoGoalChanged();
    }
    xvalue* View = Failure ? NULL : MdoGoalPublicValue(&Goal, Run->Project, Run->Session);
    char* Json = View ? xrtJsonStringify(View, false, NULL) : NULL;
    bool Ok = xworkToolOutputSet(Output, Json != NULL, Json ? Json : Failure ? Failure : "The goal result could not be encoded");
    xrtFree(Json);
    xrtValueRelease(View);
    return Ok ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

#define MDO_GOAL_UPDATE_PROPERTIES \
    "\"generation\":{\"type\":\"integer\",\"description\":\"Required for update. Use the generation returned by get or create.\"}," \
    "\"evidence\":{\"type\":\"string\",\"description\":\"Required for update. Concrete evidence of work, up to 4096 UTF-8 bytes.\"}," \
    "\"next_step\":{\"type\":\"string\",\"description\":\"Optional step for create or update, up to 4096 UTF-8 bytes.\"}," \
    "\"result\":{\"enum\":[\"progress\",\"complete\",\"blocked\"],\"description\":\"Optional for update. Omit on create.\"}"

/* Generic /resume and queue recovery still use their original decisions and
 * idempotency token. Bind only at the execution boundary, after validation. */
bool MdoGoalPrepareRecovery(const MdoGoalRecovery* Recovery, const char* Project,
    const char* Session, const char* Run, uint64 AgentRun)
{
    MdoGoalRun Admission = {.Project = Project, .Session = Session,
        .QueueWaitRun = Recovery->Previous, .Recover = true, .ManualResume = !Recovery->Automatic};
    if (!MdoGoalAnchor(&Admission)) return false;
    snprintf(Admission.Run, sizeof(Admission.Run), "%s", Run);
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoGoalRead(Project, Session, &Goal) && Goal.Revision == Recovery->Revision &&
        !Goal.Run[0] && !strcmp(Goal.InterruptedRun, Recovery->Previous) &&
        (MdoGoalRecoverable(&Goal) || MdoGoalResumeRequested(&Goal) ||
            (!Recovery->Automatic && (Goal.Status == MDO_GOAL_PAUSED || Goal.Status == MDO_GOAL_WAITING)));
    if (Ok) {
        Admission.Generation = Goal.Generation;
        MdoGoalStatusSet(&Goal, MDO_GOAL_ACTIVE, "");
        Goal.RecoveryChecked = true;
        if (!Recovery->Automatic) Goal.IdleRounds = 0u;
        if (!Goal.Member) Goal.Member = MdoAccountMemberIdentity();
        MdoGoalBind(&Goal, &Admission, AgentRun);
        Ok = MdoGoalCanStart(&Goal, &Admission) && MdoGoalWrite(Project, Session, &Goal);
    }
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ok) MdoGoalChanged();
    return Ok;
}

bool MdoGoalInstallTool(MdoAgentSession* Agent, const char* Project, const char* Session,
    const char* Run, const char* UserPrompt, bool UserOrigin, bool Continuation,
    MdoGoalRecovery* Recovery, bool* MarkRound, xwork_error* Error)
{
    *MarkRound = false;
    if (!g_MdoQueueLock) {
        /* The standalone run-manager SDK can be initialized without the
         * product dispatcher. It cannot own or create a product goal. */
        if (!Continuation && !Recovery->Required && !Recovery->Previous[0] &&
            !(UserOrigin && MdoGoalExplicitPrompt(UserPrompt))) return true;
        goto unavailable;
    }
    MdoGoal Goal;
    xrtMutexLock(g_MdoQueueLock);
    bool Read = MdoGoalRead(Project, Session, &Goal);
    xrtMutexUnlock(g_MdoQueueLock);
    bool Create = !Continuation && UserOrigin && MdoGoalExplicitPrompt(UserPrompt);
    if (!Read) goto unavailable;
    bool Owned = Recovery->Previous[0] && (!strcmp(Recovery->Previous, Goal.InterruptedRun) ||
        !strcmp(Recovery->Previous, Goal.Run));
    if (Recovery->Required || Owned) {
        if (!Owned || Goal.Run[0]) {
            if (Error) {
                Error->eCode = XWORK_ERROR_CONTEXT;
                snprintf(Error->sMessage, sizeof(Error->sMessage), "%s",
                    Owned && !strcmp(Recovery->Previous, Goal.Run) ?
                        "goal_settlement_pending" : "goal_recovery_owner_changed");
            }
            return false;
        }
        Recovery->Bind = true;
        Recovery->Revision = Goal.Revision;
        Continuation = true;
    }
    if (!MdoAgentSessionAllowsGoal(Agent)) {
        if (!Continuation && !Create) return true;
        if (Error) {
            Error->eCode = XWORK_ERROR_POLICY;
            snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", "goal_tool_disallowed_by_role");
        }
        return false;
    }
    /* A stable catalog does not imply permission to create or a chargeable
     * round. Only a goal-capable turn can acquire ownership later via update. */
    bool Candidate = Continuation || Create || Goal.Status == MDO_GOAL_ACTIVE;
    MdoGoalToolBinding* Binding = (MdoGoalToolBinding*)xrtCalloc(1u, sizeof(*Binding));
    if (!Binding) {
        if (Error) {
            Error->eCode = XWORK_ERROR_OUT_OF_MEMORY;
            snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", "goal_tool_allocation_failed");
        }
        return false;
    }
    Binding->UserCreate = Create;
    Binding->SessionOwner = Agent;
    Binding->Run.Generation = Goal.Generation;
    Binding->Run.Project = Binding->Project;
    Binding->Run.Session = Binding->Session;
    snprintf(Binding->Project, sizeof(Binding->Project), "%s", Project);
    snprintf(Binding->Session, sizeof(Binding->Session), "%s", Session);
    snprintf(Binding->Run.Run, sizeof(Binding->Run.Run), "%s", Run);
    xwork_tool_definition Tool = {0};
    Tool.sName = "goal";
    Tool.sDescription =
        "Built-in main conversation goal, separate from MCP. Use get for current status and generation. "
        "Create only on an explicit long-task request from the user and confirm success before reporting it. "
        "Update active goals with concrete evidence. Complete only after checking acceptance criteria. "
        "Report blocked only for genuine external blockers. The host schedules continuations.";
    Tool.sParametersJson =
        "{\"type\":\"object\",\"properties\":{\"action\":{\"enum\":[\"get\",\"create\",\"update\"],"
        "\"description\":\"get: action only. create: objective, optional criteria and next_step. "
        "update: generation and evidence, optional next_step and result.\"},"
        "\"objective\":{\"type\":\"string\",\"description\":\"Required for create, up to 8192 UTF-8 bytes.\"},"
        "\"criteria\":{\"type\":\"string\",\"description\":\"Optional for create, up to 4096 UTF-8 bytes.\"},"
        MDO_GOAL_UPDATE_PROPERTIES "},\"required\":[\"action\"],\"additionalProperties\":false}";
    Tool.uEffects = XWORK_TOOL_EFFECT_SCHEDULE;
    Tool.sSource = "mdo-goals";
    Tool.sSerialGroup = "mdo.goal";
    Tool.iMaxResultBytes = 32768u;
    Tool.pUserData = Binding;
    Tool.OnDescribePermissions = MdoGoalToolPermissions;
    Tool.OnExecute = MdoGoalToolExecute;
    uint64 Remaining = !Continuation || !Goal.Budget ? UINT64_MAX :
        Goal.Tokens < Goal.Budget ? Goal.Budget - Goal.Tokens : 0u;
    if (Candidate && !MdoGoalAnchor(&Binding->Run)) {
        xrtFree(Binding);
        goto unavailable;
    }
    if (!MdoAgentSessionInstallInteractiveTool(Agent, &Tool, &Binding->Owner, Continuation || Create, Remaining, Error)) {
        xrtFree(Binding);
        return false;
    }
    if (Continuation) MdoAgentSessionBindGoal(Agent,Goal.Budget,Goal.Tokens);
    *MarkRound = Candidate;
    return true;
unavailable:
    if (Error) {
        Error->eCode = XWORK_ERROR_IO;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "%s", "goal_state_unavailable");
    }
    return false;
}

#undef MDO_GOAL_UPDATE_PROPERTIES

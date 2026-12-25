#include <string.h>
#include <stdio.h>
#include "recovery.h"
#include "../../include/mdo/tool_catalog.h"
#include "../../include/mdo/models.h"
#include "../../include/mdo/goals.h"

/* Queue ownership ports. These never require an HTTP connection. */
bool MdoApiQueueContinuationPending(cstr ProjectId, cstr SessionId);
void MdoApiQueueFollowRecovery(cstr Project, cstr Session, cstr Run, cstr Previous);

static bool MdoRecoveryInspectHistory(MdoRecoveryView* View)
{
    const MdoSessionInfo* Session = &View->Info;
    MdoConversationPageInfo Page;
    MdoSessionEventSnapshot* Events;
    xwork_error Error;
    uint64 Run = 0u;
    bool Started = false, Done = false, Succeeded = false, Failed = false, PersistenceFailed = false;
    size_t Index;
    memset(&Page, 0, sizeof(Page)); xworkErrorInit(&Error);
    Events = MdoSessionConversationPage(Session->ProjectId, Session->Id,
        0u, 0u, NULL, 1u, &Page, &Error);
    if (!Events) { xrtClearError(); return false; }
    for (Index = 0u; Index < MdoSessionEventSnapshotCount(Events); ++Index) {
        MdoSessionEventInfo Event;
        memset(&Event, 0, sizeof(Event)); Event.Size = sizeof(Event);
        if (!MdoSessionEventSnapshotAt(Events, Index, &Event) || Event.AgentDepth != 0u || Event.Source.Member[0]) continue;
        if (Event.Kind == XWORK_EVENT_AGENT_START) {
            Run = Event.RunId; Started = true; Done = Succeeded = Failed = PersistenceFailed = false;
            View->GoalContinuation = Event.GoalContinuation;
            snprintf(View->GoalRun, sizeof(View->GoalRun), "%s", Event.GoalHostRunId);
        } else if (Started && Event.RunId == Run) {
            if (Event.Kind == XWORK_EVENT_AGENT_DONE) {
                Done = true;
                Succeeded = Event.Success;
            }
            if (Event.Kind == XWORK_EVENT_ERROR) {
                Failed = true;
                PersistenceFailed = Event.Text && strstr(Event.Text, "session event persistence failed") != NULL;
            }
        }
    }
    MdoSessionEventSnapshotRelease(Events);
    /* Include the history identity in recovery tokens. History edits can
     * replace the journal and reuse the old turn numbers. */
    memcpy(View->Epoch, Page.Epoch, sizeof(View->Epoch));
    View->StableHistory = Page.StableEpoch;
    if (!Page.StableEpoch) return false;
    char Saved[MDO_RUN_ID_CAPACITY];
    bool Stopped, Shutdown;
    if (!MdoRunRestartRead(Session->ProjectId, Session->Id, Saved, &Stopped, &Shutdown)) {
        View->CheckpointUnavailable = true;
        xrtClearError();
        return false;
    }
    View->UserStopped = Stopped;
    if (Stopped) return false;
    /* A saved execution survives clean shutdown, whose cancellation also
     * writes AGENT_DONE. An explicit Stop persists a separate disposition. */
    if (Saved[0]) return (!Done || (Shutdown && !Succeeded)) && (!Failed || PersistenceFailed);
    return Started && ((!Done && !Failed) || PersistenceFailed);
}

bool MdoRecoveryReadDecision(const xvalue* Value, xwork_recovery_decision* Decision)
{
    xstrview Id, Execution, Action;
    if (!Value || !Decision || xrtValueType(Value)!=XVALUE_OBJECT || xrtValueCount(Value)!=3u ||
        !xrtValueGetString(xrtValueObjectGet(Value,XRT_STR_LITERAL("tool_call_id")),&Id) ||
        !Id.Size || Id.Size>256u || memchr(Id.Data,0,Id.Size) || !xrtUtf8Valid(Id,NULL) ||
        !xrtValueGetString(xrtValueObjectGet(Value,XRT_STR_LITERAL("execution_id")),&Execution) ||
        Execution.Size!=sizeof(Decision->sExecutionId)-1u ||
        !xrtValueGetString(xrtValueObjectGet(Value,XRT_STR_LITERAL("action")),&Action)) return false;
    for (size_t i=0;i<Execution.Size;i++) {
        char C=Execution.Data[i];
        if (!((C>='0' && C<='9') || (C>='a' && C<='f'))) return false;
    }
    xworkRecoveryDecisionInit(Decision);
    Decision->sToolCallId=Id.Data;
    memcpy(Decision->sExecutionId,Execution.Data,Execution.Size);
    if (xrtStrEqual(Action,XRT_STR_LITERAL("retry"))) Decision->eAction=XWORK_RECOVERY_RETRY;
    else if (xrtStrEqual(Action,XRT_STR_LITERAL("restore"))) Decision->eAction=XWORK_RECOVERY_RESTORE;
    else if (xrtStrEqual(Action,XRT_STR_LITERAL("record_uncertain"))) Decision->eAction=XWORK_RECOVERY_RECORD_UNCERTAIN;
    else return false;
    return true;
}

bool MdoRecoveryCall(const MdoRecoveryView* View, size_t Index, xwork_recovery_call_info* Info)
{
    memset(Info, 0, sizeof(*Info));
    Info->uSize = sizeof(*Info);
    Info->uAbiVersion = XWORK_ABI_VERSION;
    if (!xworkRecoverySnapshotAt(View->Snapshot, Index, Info) ||
        !Info->sToolCallId || !Info->sToolCallId[0] || !Info->sToolName || !Info->sArgumentsJson) return false;
    const char* Tool = MdoBuiltinToolCanonicalId(Info->sToolName);
    /* Asking or searching again can affect the user or billing. */
    if (!strcmp(Tool, "ask") || !strcmp(Tool, "search")) Info->bAutomaticRetrySafe = false;
    return true;
}

void MdoRecoveryUnit(MdoRecoveryView* View)
{
    xworkRecoverySnapshotRelease(View->Snapshot);
    View->Snapshot = NULL;
}

bool MdoRecoveryRetryable(const xwork_error* Error)
{
    return Error->eCode == XWORK_ERROR_NONE || Error->eCode == XWORK_ERROR_IO ||
        Error->eCode == XWORK_ERROR_OUT_OF_MEMORY || Error->eCode == XWORK_ERROR_LIMIT ||
        (Error->eCode == XWORK_ERROR_CONTEXT &&
         (!strcmp(Error->sMessage, MDO_SESSION_RUNTIME_BUSY_ERROR) ||
          !strcmp(Error->sMessage, MDO_SESSION_RUNTIME_CLAIMED_ERROR) ||
          !strcmp(Error->sMessage, "goal_settlement_pending") ||
          !strcmp(Error->sMessage, "recovery state changed after it was inspected"))) ||
        (Error->eCode == XWORK_ERROR_MODEL &&
         (!strcmp(MdoModelErrorKind(&Error->tModelError), "profile_login_pending") ||
          !strcmp(MdoModelErrorKind(&Error->tModelError), "profile_login_unavailable")));
}

bool MdoRecoveryPlan(const MdoRecoveryView* View, xwork_recovery_decision* Decisions,
    size_t Capacity, xwork_resume_options* Resume)
{
    size_t Count = xworkRecoverySnapshotCount(View->Snapshot);
    if (!View->Required || !View->Token[0] || Count > Capacity) return false;
    for (size_t i = 0u; i < Count; ++i) {
        xwork_recovery_call_info Info;
        if (!MdoRecoveryCall(View, i, &Info)) return false;
        xworkRecoveryDecisionInit(&Decisions[i]);
        Decisions[i].sToolCallId = Info.sToolCallId;
        memcpy(Decisions[i].sExecutionId,Info.sExecutionId,sizeof(Info.sExecutionId));
        Decisions[i].eAction = Info.bResultSaved ? XWORK_RECOVERY_RESTORE :
            Info.bToolAvailable && Info.bAutomaticRetrySafe ?
            XWORK_RECOVERY_RETRY : XWORK_RECOVERY_RECORD_UNCERTAIN;
    }
    xworkResumeOptionsInit(Resume);
    Resume->pDecisions = Decisions;
    Resume->iDecisionCount = Count;
    return true;
}

bool MdoRecoveryInspect(cstr Project, cstr SessionId, MdoRecoveryView* View, xwork_error* Error)
{
    memset(View, 0, sizeof(*View));
    xworkErrorInit(Error);
    xrtClearError();
    MdoSession* Session = MdoSessionOpen(Project, SessionId, NULL, Error);
    if (!Session) return false;
    View->Info.Size = sizeof(View->Info);
    MdoAgentSession* Agent = MdoSessionAgentRef(Session);
    bool Ok = Agent && MdoSessionGetInfo(Session, &View->Info) &&
        (View->Snapshot = MdoAgentSessionRecoverySnapshot(Agent, Error)) &&
        MdoAgentSessionRecoveryRequired(Agent, &View->Required, Error) &&
        MdoAgentSessionLastSequence(Agent, &View->LastSequence, Error);
    if (Ok && View->Required) {
        View->Interrupted = MdoRecoveryInspectHistory(View);
        Ok = View->Epoch[0] != '\0';
        if (View->CheckpointUnavailable || !MdoTurnRead(Project, SessionId, &View->Turn)) {
            /* A bad auxiliary checkpoint must not hide journal inspection. */
            xrtClearError();
            View->Interrupted = false;
            View->CheckpointUnavailable = true;
        } else if (View->Turn.Sequence && View->Turn.Sequence != View->LastSequence) {
            View->Interrupted = false;
            memset(&View->Turn, 0, sizeof(View->Turn));
        } else if (View->Turn.Id[0] && !strcmp(View->Turn.Reason, "automatic_paused")) {
            /* An incomplete UI log cannot override a paused timer. Clean
             * shutdown cancellation retains its separate restart marker. */
            View->Interrupted = false;
        } else if (View->Turn.Id[0] && !strcmp(View->Turn.State, "running")) {
            snprintf(View->Turn.State, sizeof(View->Turn.State), "%s", View->UserStopped ? "paused" : "review");
            snprintf(View->Turn.Action, sizeof(View->Turn.Action), "continue");
            snprintf(View->Turn.Reason, sizeof(View->Turn.Reason), "%s", View->UserStopped ? "user_stopped" : "interrupted");
        }
    }
    if (Ok) Ok = MdoAgentRecoverySnapshotToken(View->Snapshot, View->Required,
        View->LastSequence, View->Epoch, View->Token);
    MdoAgentSessionRelease(Agent);
    MdoSessionRelease(Session);
    if (!Ok) MdoRecoveryUnit(View);
    return Ok;
}

bool MdoStartContinuation(const MdoRunStartOptions* Options, MdoContinuationKind Kind,
    cstr Previous, MdoRunInfo* Info, xwork_error* Error, bool* MayHaveExecuted)
{
    *MayHaveExecuted = false;
    xworkErrorInit(Error);
    if (!Options || !Info || !Options->ProjectId || !Options->SessionId ||
        Kind < MDO_CONTINUE_EXPLICIT || Kind > MDO_CONTINUE_MEMBER ||
        Options->GoalContinuation != (Kind == MDO_CONTINUE_GOAL) ||
        (Options->MemberRoute != NULL) != (Kind == MDO_CONTINUE_MEMBER) ||
        (!Options->Resume && Kind != MDO_CONTINUE_GOAL) || Options->QueueItemId) {
        Error->eCode = XWORK_ERROR_INVALID_ARGUMENT;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "invalid continuation owner");
        return false;
    }
    if (Kind == MDO_CONTINUE_EXPLICIT &&
        MdoApiQueueContinuationPending(Options->ProjectId, Options->SessionId)) {
        Error->eCode = XWORK_ERROR_CONTEXT;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "queue_continuation_pending");
        return false;
    }
    memset(Info, 0, sizeof(*Info));
    Info->Size = sizeof(*Info);
    xrtClearError();
    if (!MdoRunStartWithOutcome(Options, Info, Error, MayHaveExecuted)) return false;
    if (Kind != MDO_CONTINUE_MEMBER && (Kind != MDO_CONTINUE_GOAL || Previous))
        MdoApiQueueFollowRecovery(Options->ProjectId, Options->SessionId, Info->Id, Previous);
    return true;
}

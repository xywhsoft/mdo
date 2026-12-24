/* Capture each synchronous model call's actual event sink and identity.
 * Descendants can overlap; never guess a target from the selected UI session.
 * All pointers borrowed by a captured sink are pinned by its owning Agent run. */
struct MdoAgentModelProgress {
    uint64 Thread;
    xwork_event Identity;
    xwork_event_fn Emit;
    void* UserData;
    struct MdoAgentModelProgress* Next;
};

typedef struct MdoAgentRouteRecovery {
    MdoAgentModelProgress Progress;
    MdoAgentOwner* Owner;
    bool Replace;
    bool TrackWait, Waiting, Delegate;
    bool Dispatched;
    uint64 Input, Reserved;
} MdoAgentRouteRecovery;

/* Model completion supplies static product codes only. Never retain the
 * provider's message or a pointer into the per-attempt error. */
static void MdoAgentsSetModelWait(MdoAgentRouteRecovery* Recovery, const char* Kind)
{
    if (!Recovery->TrackWait) return;
    xrtMutexLock(Recovery->Owner->InstanceLock);
    if (Recovery->Delegate) {
        if (!Recovery->Waiting && Kind) ++Recovery->Owner->DelegateWaits;
        if (Recovery->Waiting && !Kind) --Recovery->Owner->DelegateWaits;
    } else Recovery->Owner->ModelWait = Kind;
    Recovery->Waiting = Kind != NULL;
    xrtMutexUnlock(Recovery->Owner->InstanceLock);
}

static bool MdoAgentsReplaceRequest(void* User)
{
    MdoAgentRouteRecovery* Recovery = User;
    MdoAgentOwner* Owner = Recovery->Owner;
    xrtMutexLock(Owner->InstanceLock);
    Recovery->Replace = Owner->ModelChangePending;
    xrtMutexUnlock(Owner->InstanceLock);
    return Recovery->Replace;
}

static void MdoAgentsProgressTrack(MdoAgentOwner* Owner, const xwork_event* Event,
    xwork_event_fn Emit, void* UserData)
{
    /* Count native results before forwarding: retrying a display write must
     * never count the same tool twice, and child work has its own identity. */
    if (!Event->uAgentDepth && Event->uRunId && Owner->InstanceLock &&
        (Event->eKind == XWORK_EVENT_AGENT_START || Event->eKind == XWORK_EVENT_TOOL_DONE ||
         Event->eKind == XWORK_EVENT_COMPACTION_DONE)) {
        xrtMutexLock(Owner->InstanceLock);
        if (Event->eKind == XWORK_EVENT_AGENT_START) {
            Owner->ProgressRunId = Event->uRunId;
            Owner->LiveTurns = Owner->LiveModels = Owner->LiveTools = Owner->LiveCompactions = 0u;
        } else if (Owner->ProgressRunId == Event->uRunId) {
            if (Event->eKind == XWORK_EVENT_TOOL_DONE) ++Owner->LiveTools;
            else ++Owner->LiveCompactions;
        }
        xrtMutexUnlock(Owner->InstanceLock);
    }
    if (!Owner->RouteLock || (Event->eKind != XWORK_EVENT_MODEL_START && Event->eKind != XWORK_EVENT_COMPACTION_START &&
        Event->eKind != XWORK_EVENT_COMPACTION_DONE &&
        Event->eKind != XWORK_EVENT_MODEL_DONE && Event->eKind != XWORK_EVENT_ERROR &&
        Event->eKind != XWORK_EVENT_AGENT_DONE)) return;
    uint64 Thread = xrtThreadCurrentId();
    xrtMutexLock(Owner->RouteLock);
    MdoAgentModelProgress** Link = &Owner->ModelProgress;
    while (*Link) {
        MdoAgentModelProgress* Item = *Link;
        if (Item->Identity.uAgentId == Event->uAgentId &&
            Item->Identity.uRunId == Event->uRunId &&
            (Event->eKind != XWORK_EVENT_MODEL_DONE ||
             Item->Identity.uAgentTurn == Event->uAgentTurn)) {
            *Link = Item->Next;
            xrtFree(Item);
        } else Link = &Item->Next;
    }
    if (Event->eKind == XWORK_EVENT_MODEL_START || Event->eKind == XWORK_EVENT_COMPACTION_START) {
        MdoAgentModelProgress* Item = xrtCalloc(1u, sizeof(*Item));
        if (Item) {
            Item->Thread = Thread;
            Item->Identity.eKind = Event->eKind;
            Item->Identity.tSessionStats = Event->tSessionStats;
            Item->Emit = Emit;
            Item->UserData = UserData;
            Item->Identity.uSchemaVersion = Event->uSchemaVersion;
            Item->Identity.uAgentTurn = Event->uAgentTurn;
            Item->Identity.uAgentDepth = Event->uAgentDepth;
            Item->Identity.uAgentId = Event->uAgentId;
            Item->Identity.uRunId = Event->uRunId;
            Item->Identity.uParentRunId = Event->uParentRunId;
            Item->Identity.uTaskId = Event->uTaskId;
            Item->Next = Owner->ModelProgress;
            Owner->ModelProgress = Item;
        }
    }
    xrtMutexUnlock(Owner->RouteLock);
}

static void MdoAgentsProgressSnapshot(MdoAgentOwner* Owner, MdoAgentModelProgress* Out)
{
    if (!Owner->RouteLock) return;
    uint64 Thread = xrtThreadCurrentId();
    xrtMutexLock(Owner->RouteLock);
    for (MdoAgentModelProgress* Item = Owner->ModelProgress; Item; Item = Item->Next)
        if (Item->Thread == Thread) { *Out = *Item; Out->Next = NULL; break; }
    xrtMutexUnlock(Owner->RouteLock);
}

static bool MdoAgentsRetryProgress(void* User, const xllm_error* Error, const char* WaitKind,
    uint32 NextAttempt, uint32 DelayMs)
{
    MdoAgentRouteRecovery* Recovery = User;
    MdoAgentModelProgress* Progress = &Recovery->Progress;
    MdoAgentsSetModelWait(Recovery, DelayMs ? (WaitKind ? WaitKind : "retrying") : NULL);
    if (!Progress->Emit) return true;
    xwork_event Event = Progress->Identity;
    Event.eKind = MDO_AGENT_EVENT_MODEL_RETRY;
    Event.iOccurredAtUs = MdoUtcUs();
    /* Retry events carry a stable product classification, never provider prose. */
    Event.sProviderCode = MdoModelErrorKind(Error);
    Event.sFinishReason = WaitKind;
    Event.sProviderRequestId = Error->sRequestId;
    Event.uHttpStatus = Error->iHttpStatus > 0 ? (uint32)Error->iHttpStatus : 0u;
    Event.tDiagnostics.uAttemptCount = NextAttempt ? NextAttempt - 1u : 0u;
    Event.tDiagnostics.uRetryAfterMs = DelayMs;
    if (Event.uHttpStatus == 403u) Event.tDiagnostics.uRequestBytes = Error->tDiagnostics.uRequestBytes;
    Event.sText = Progress->Identity.eKind == XWORK_EVENT_COMPACTION_START ?
        "Context summary recovery is in progress" : "Model request recovery is in progress";
    Event.iTextLength = strlen(Event.sText);
    return Progress->Emit(Progress->UserData, &Event);
}

static bool MdoAgentsProgressOwnerEvent(void* User, const xwork_event* Event)
{
    MdoAgentOwner* Owner = User;
    MdoAgentsProgressTrack(Owner, Event, MdoAgentsOwnerEvent, User);
    return MdoAgentsOwnerEvent(User, Event);
}

static bool MdoAgentsProgressRunEvent(void* User, const xwork_event* Event)
{
    MdoAgentRun* Run = User;
    MdoAgentsProgressTrack(Run->Session->Owner, Event, MdoAgentsRunEvent, User);
    return MdoAgentsRunEvent(User, Event);
}

static void MdoAgentsProgressUnit(MdoAgentOwner* Owner)
{
    while (Owner->ModelProgress) {
        MdoAgentModelProgress* Item = Owner->ModelProgress;
        Owner->ModelProgress = Item->Next;
        xrtFree(Item);
    }
}

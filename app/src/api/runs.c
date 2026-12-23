#include <string.h>

#include "internal.h"
#include "profile.h"
#include "../../include/mdo/goals.h"
#include "../../include/mdo/runs.h"

static cstr MdoApiRunStateName(xwork_run_state State)
{
    switch ( State ) {
    case XWORK_RUN_CREATED: return "created";
    case XWORK_RUN_RUNNING: return "running";
    case XWORK_RUN_SUCCEEDED: return "succeeded";
    case XWORK_RUN_FAILED: return "failed";
    case XWORK_RUN_CANCELLED: return "cancelled";
    case XWORK_RUN_TIMED_OUT: return "timed_out";
    default: return "unknown";
    }
}

static cstr MdoApiRunResultName(xwork_result Result)
{
    switch ( Result ) {
    case XWORK_RESULT_OK: return "ok";
    case XWORK_RESULT_ERROR: return "error";
    case XWORK_RESULT_CANCELLED: return "cancelled";
    case XWORK_RESULT_LIMIT: return "limit";
    case XWORK_RESULT_TIMEOUT: return "timeout";
    default: return "unknown";
    }
}

static bool MdoApiRunValue(const MdoRunInfo* Info, const char* FinalText,
    size_t FinalTextSize, bool IncludeResult, xvalue** Value)
{
    xvalue* Item = xrtValueObject();
    bool Ok = Item != NULL &&
        MdoApiValueSetString(Item, "id", Info->Id) &&
        MdoApiTurnFields(Item, &Info->Turn) &&
        MdoApiValueSetString(Item, "project_id", Info->ProjectId) &&
        MdoApiValueSetString(Item, "session_id", Info->SessionId) &&
        MdoApiValueSetUInt(Item, "agent_run_id", Info->AgentRunId) &&
        MdoApiValueSetString(Item, "agent_id", Info->AgentId) &&
        MdoApiValueSetString(Item, "model_id", Info->ModelId) &&
        MdoApiValueSetString(Item, "protocol",
            Info->Protocol != 0 ? MdoModelProtocolName(Info->Protocol) : "") &&
        MdoApiValueSetString(Item, "reasoning_effort",
            Info->ReasoningEffort) &&
        MdoApiValueSetString(Item, "state", MdoApiRunStateName(Info->State)) &&
        MdoApiValueSetString(Item, "execution_state", Info->Terminal ?
            MdoApiRunStateName(Info->State) : MdoRunActivity(Info)) &&
        MdoApiValueSetString(Item, "result",
            Info->Terminal ? MdoApiRunResultName(Info->Result) : "pending") &&
        MdoApiValueSetString(Item, "error_code",
            xworkErrorCodeName(Info->ErrorCode)) &&
        (Info->StorageWait == MDO_AGENT_STORAGE_READY ||
            MdoApiValueSetString(Item, "storage_wait",
                Info->StorageWait == MDO_AGENT_STORAGE_FULL ? "disk_full" : "io")) &&
        MdoApiValueSetBool(Item, "terminal", Info->Terminal) &&
        MdoApiValueSetBool(Item, "finishing", Info->Finishing) &&
        MdoApiValueSetBool(Item, "user_stopped", Info->UserStopped) &&
        (!Info->UserStopped || Info->Terminal || MdoApiValueSetBool(Item, "goal_owned",
            Info->GoalContinuation || MdoGoalOwnsTurn(Info->ProjectId, Info->SessionId, Info->Id))) &&
        MdoApiValueSetBool(Item, "continue_pending", Info->ContinuePending) &&
        MdoApiValueSetBool(Item, "continue_blocked", Info->ContinueBlocked) &&
        MdoApiValueSetUInt(Item, "continue_revision", Info->ContinueRevision) &&
        (!Info->RecoveryKnown || MdoApiValueSetBool(Item, "resume_required", Info->RecoveryRequired)) &&
        MdoApiValueSetBool(Item, "cancel_requested", Info->CancelRequested) &&
        MdoApiValueSetBool(Item, "resume", Info->Resume) &&
        MdoApiValueSetBool(Item, "goal_continuation", Info->GoalContinuation) &&
        MdoApiValueSetString(Item, "client_resume_id", Info->ClientResumeId) &&
        MdoApiValueSetInt(Item, "created_at", Info->CreatedAt) &&
        MdoApiValueSetInt(Item, "started_at", Info->StartedAt) &&
        MdoApiValueSetInt(Item, "ended_at", Info->EndedAt) &&
        MdoApiValueSetUInt(Item, "config_revision", Info->ConfigRevision) &&
        MdoApiValueSetUInt(Item, "model_generation", Info->ModelGeneration) &&
        MdoApiValueSetUInt(Item, "module_generation", Info->ModuleGeneration) &&
        MdoApiValueSetUInt(Item, "skill_generation", Info->SkillGeneration) &&
        MdoApiValueSetUInt(Item, "memory_generation", Info->MemoryGeneration) &&
        MdoApiValueSetUInt(Item, "agent_turns", Info->AgentTurns) &&
        MdoApiValueSetUInt(Item, "model_calls", Info->ModelCalls) &&
        MdoApiValueSetUInt(Item, "tool_calls", Info->ToolCalls) &&
        MdoApiValueSetUInt(Item, "compactions", Info->Compactions) &&
        MdoApiValueSetBool(Item, "final_text_available",
            Info->FinalTextAvailable) &&
        MdoApiValueSetBool(Item, "final_text_truncated",
            Info->FinalTextTruncated) &&
        MdoApiValueSetUInt(Item, "final_text_bytes", Info->FinalTextBytes);
    if ( Ok && IncludeResult ) {
        xvalue* Text = FinalText != NULL ?
            xrtValueString(xrtStrViewN(FinalText, FinalTextSize)) :
            xrtValueNull();
        Ok = Text != NULL && xrtValueObjectSetNew(Item,
            XRT_STR_LITERAL("final_text"), Text);
    }
    if ( !Ok ) {
        xrtValueRelease(Item);
        return false;
    }
    *Value = Item;
    return true;
}

static bool MdoApiRunPath(const MdoApiContext* Context,
    char RunId[MDO_RUN_ID_CAPACITY])
{
    size_t i;
    if ( Context->ParamCount != 1u || Context->Params[0].Size == 0u ||
         Context->Params[0].Size >= MDO_RUN_ID_CAPACITY ) return false;
    for ( i = 0u; i < Context->Params[0].Size; ++i ) {
        unsigned char Byte = (unsigned char)Context->Params[0].Data[i];
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && i != 0u) ) continue;
        return false;
    }
    memcpy(RunId, Context->Params[0].Data, Context->Params[0].Size);
    RunId[Context->Params[0].Size] = '\0';
    return true;
}

static bool MdoApiRunSessionPath(const MdoApiContext* Context,
    char Project[MDO_PROJECT_ID_CAPACITY],
    char SessionId[MDO_SESSION_ID_CAPACITY])
{
    size_t i;
    if ( Context->ParamCount != 2u || Context->Params[0].Size == 0u ||
         Context->Params[0].Size >= MDO_PROJECT_ID_CAPACITY ||
         Context->Params[1].Size == 0u ||
         Context->Params[1].Size >= MDO_SESSION_ID_CAPACITY ) return false;
    for ( i = 0u; i < Context->Params[0].Size; ++i ) {
        unsigned char Byte = (unsigned char)Context->Params[0].Data[i];
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && i != 0u) ) continue;
        return false;
    }
    for ( i = 0u; i < Context->Params[1].Size; ++i ) {
        unsigned char Byte = (unsigned char)Context->Params[1].Data[i];
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && i != 0u) ) continue;
        return false;
    }
    memcpy(Project, Context->Params[0].Data, Context->Params[0].Size);
    Project[Context->Params[0].Size] = '\0';
    memcpy(SessionId, Context->Params[1].Data, Context->Params[1].Size);
    SessionId[Context->Params[1].Size] = '\0';
    return true;
}

static bool MdoApiRunNoBody(const MdoApiContext* Context)
{
    const xhttp1head* Head = Context->Request->head;
    return !(((Head->Flags & (uint32)XHTTP1_CONTENT_LENGTH) != 0u &&
              Head->ContentLength != 0u) ||
             (Head->Flags & (uint32)XHTTP1_TRANSFER_ENCODING) != 0u);
}

bool MdoApiRunContinueRoute(MdoApiContext* Context)
{
    char Id[MDO_RUN_ID_CAPACITY];
    if (Context->ApplicationContext && mdoCallOrigin(Context->ApplicationContext) != MDO_ORIGIN_USER)
        return MdoApiReplyError(Context, 403u, "continue_user_required", "Only the user can continue the stopped turn", NULL);
    if (!MdoApiRunPath(Context, Id) || !MdoApiRunNoBody(Context))
        return MdoApiReplyError(Context, 400u, "continue_invalid", "Expected a stopped run ID and an empty body", NULL);
    MdoRunInfo Info = {.Size = sizeof(Info)};
    xwork_error Error;
    if (!MdoRunRequestContinue(Id, &Info, &Error)) {
        if (Error.eCode == XWORK_ERROR_INVALID_ARGUMENT)
            return MdoApiReplyError(Context, 404u, "run_not_found", Error.sMessage, NULL);
        if (Error.eCode == XWORK_ERROR_CONTEXT)
            return MdoApiReplyError(Context, 409u, "recovery_state_conflict", Error.sMessage, NULL);
        return MdoApiReplyError(Context, 503u, "recovery_service_unavailable", "The continuation request could not be saved", NULL);
    }
    MdoApiQueueSchedule(Info.ProjectId, Info.SessionId, true);
    xvalue* Data;
    if (!MdoApiRunValue(&Info, NULL, 0u, false, &Data))
        return MdoApiReplyError(Context, 503u, "run_result_unavailable", "The continuation request was saved", NULL);
    return MdoApiReplySuccessTake(Context, 202u, Data, NULL);
}

static bool MdoApiRunReadUInt32(const xvalue* Object, cstr Name,
    uint32* Output, size_t* Present)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Name));
    uint64 Number;
    int64 Signed;
    if ( Value == NULL ) return true;
    (*Present)++;
    if ( xrtValueType(Value) == XVALUE_UINT ) {
        if ( !xrtValueGetUInt(Value, &Number) ) return false;
    } else if ( xrtValueType(Value) == XVALUE_INT ) {
        if ( !xrtValueGetInt(Value, &Signed) || Signed < 0 ) return false;
        Number = (uint64)Signed;
    } else return false;
    if ( Number > UINT32_MAX ) return false;
    *Output = (uint32)Number;
    return true;
}

static bool MdoApiRunAttachmentIds(const xvalue* Object,
    char Ids[4][33], size_t* Count, size_t* Present)
{
    const xvalue* Array = xrtValueObjectGet(Object,
        XRT_STR_LITERAL("attachments"));
    if ( Array == NULL ) { *Count = 0u; return true; }
    (*Present)++;
    return MdoAttachmentIdsRead(Array, Ids, Count) && *Count != 0u;
}

static bool MdoApiRunQueueId(const xvalue* Object, char Id[33],
    size_t* Present)
{
    const xvalue* Value = xrtValueObjectGet(Object,
        XRT_STR_LITERAL("queue_item_id"));
    xstrview Text;
    size_t i;
    if ( Value == NULL ) return true;
    (*Present)++;
    if ( xrtValueType(Value) != XVALUE_STRING ||
         !xrtValueGetString(Value, &Text) || Text.Size != 32u ) return false;
    for ( i = 0u; i < Text.Size; ++i ) {
        unsigned char Byte = (unsigned char)Text.Data[i];
        if ( !((Byte >= '0' && Byte <= '9') ||
               (Byte >= 'a' && Byte <= 'f')) ) return false;
    }
    memcpy(Id, Text.Data, Text.Size);
    Id[Text.Size] = '\0';
    return true;
}

bool MdoApiRunsRoute(MdoApiContext* Context)
{
    MdoRunManagerStatus Status;
    MdoRunSnapshot* Snapshot;
    xwork_error Error;
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    size_t Index;
    bool Ok;
    memset(&Error, 0, sizeof(Error));
    if ( !MdoRunManagerPump(NULL, &Error) ) {
        xrtValueRelease(Data);
        xrtValueRelease(Items);
        return MdoApiReplyError(Context, 503u, "run_service_unavailable",
            "The interactive run service is unavailable", NULL);
    }
    Snapshot = MdoRunSnapshotCreate(&Error);
    memset(&Status, 0, sizeof(Status)); Status.Size = sizeof(Status);
    Ok = Snapshot != NULL && MdoRunManagerGetStatus(&Status) &&
        Data != NULL && Items != NULL;
    Index = MdoRunSnapshotCount(Snapshot);
    while ( Ok && Index != 0u ) {
        MdoRunInfo Info;
        xvalue* Item = NULL;
        --Index;
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        Ok = MdoRunSnapshotAt(Snapshot, Index, &Info) &&
            MdoApiRunValue(&Info, NULL, 0u, false, &Item) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetBool(Data, "automatic", Status.Automatic) &&
        MdoApiValueSetUInt(Data, "active_runs", Status.ActiveRuns) &&
        MdoApiValueSetUInt(Data, "starting_runs", Status.StartingRuns) &&
        MdoApiValueSetUInt(Data, "retained_runs", Status.RetainedRuns) &&
        MdoApiValueSetUInt(Data, "max_active", Status.MaxActive) &&
        MdoApiValueSetUInt(Data, "max_retained", Status.MaxRetained) &&
        MdoApiValueSetUInt(Data, "runs_started", Status.RunsStarted) &&
        MdoApiValueSetUInt(Data, "runs_completed", Status.RunsCompleted) &&
        MdoApiValueSetUInt(Data, "runs_failed", Status.RunsFailed) &&
        MdoApiValueSetTake(Data, "items", &Items);
    xrtValueRelease(Items);
    MdoRunSnapshotRelease(Snapshot);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    if ( Data == NULL ) return MdoApiReplyError(Context, 500u,
        "runs_unavailable", "Interactive runs could not be created", NULL);
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

/* Product UI and native SDK accept the same bounded input document. The
 * resulting turn borrows the xvalue string only through synchronous start. */
static bool MdoApiDecodeTurn(const xvalue* Body, MdoAcceptedTurn* Turn)
{
    if (xrtValueType(Body) != XVALUE_OBJECT) return false;
    const xvalue* Value = xrtValueObjectGet(Body, XRT_STR_LITERAL("prompt"));
    xstrview Prompt;
    size_t Present = 1u;
    if (!xrtValueGetString(Value, &Prompt) || memchr(Prompt.Data, 0, Prompt.Size) ||
        !xrtUtf8Valid(Prompt, NULL) ||
        !MdoApiRunAttachmentIds(Body, Turn->AttachmentIds, &Turn->AttachmentCount, &Present) ||
        !MdoApiRunQueueId(Body, Turn->QueueItemId, &Present) ||
        (!Prompt.Size && !Turn->AttachmentCount) ||
        !MdoApiRunReadUInt32(Body, "timeout_ms", &Turn->TimeoutMilliseconds, &Present) ||
        Present != xrtValueCount(Body)) return false;
    Turn->Prompt = Prompt.Size ? Prompt.Data : "";
    return true;
}

bool MdoApiRunStartRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    if (!MdoApiRunSessionPath(Context, Project, SessionId))
        return MdoApiReplyError(Context, 400u, "invalid_run_path",
            "The project or session ID is invalid", NULL);
    MdoApiJsonBody Body;
    MdoApiBodyStatus Status = MdoApiJsonBodyReadBounded(Context, &Body, MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES);
    if (Status != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Status);
    MdoAcceptedTurn Turn = {0};
    Turn.ProjectId = Project;
    Turn.SessionId = SessionId;
    Turn.Origin = Context->ApplicationContext ? mdoCallOrigin(Context->ApplicationContext) : MDO_ORIGIN_USER;
    if (!MdoApiDecodeTurn(Body.Value, &Turn)) {
        MdoApiJsonBodyUnit(&Body);
        return MdoApiReplyError(Context, 422u, "run_start_invalid",
            "The interactive run document is invalid", NULL);
    }
    MdoOperationFailure Failure;
    MdoRunInfo Info;
    bool Started = MdoStartAcceptedTurn(&Turn, &Info, &Failure);
    MdoApiJsonBodyUnit(&Body);
    if (!Started)
        return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    xvalue* Data = NULL;
    if (!MdoApiRunValue(&Info, NULL, 0u, false, &Data))
        return MdoApiReplyError(Context, 500u, "run_result_unavailable",
            "The run started but its result could not be created", NULL);
    return MdoApiReplySuccessTake(Context, 202u, Data, NULL);
}

bool MdoApiRunModelRoute(MdoApiContext* Context)
{
    char RunId[MDO_RUN_ID_CAPACITY];
    if (!MdoApiRunPath(Context, RunId))
        return MdoApiReplyError(Context, 400u, "invalid_run_path", "The interactive run ID is invalid", NULL);
    MdoApiJsonBody Body = {0};
    MdoApiBodyStatus Status = MdoApiJsonBodyReadBounded(Context, &Body, 4096u);
    if (Status != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Status);
    MdoApiProfile Profile = {0};
    bool Read = MdoApiProfileRead(Body.Value, &Profile) && Profile.Present;
    MdoApiJsonBodyUnit(&Body);
    if (!Read) return MdoApiReplyError(Context, 422u, "session_profile_invalid", "Invalid model selection", NULL);
    xwork_error Error;
    if (!MdoRunSetNextModel(RunId, Profile.ModelId, Profile.ReasoningEffort, &Error)) {
        if (Error.eCode == XWORK_ERROR_MODEL)
            return MdoApiReplyModelProfileFailure(Context, &Error.tModelError, "session_service_unavailable");
        return MdoApiReplyError(Context, 409u, "session_profile_conflict",
            "The running session could not accept the model change", NULL);
    }
    MdoApiLiveChanged(NULL);
    xvalue* Data = xrtValueObject();
    if (!Data || !MdoApiValueSetBool(Data, "accepted", true)) {
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable", "The model change result could not be encoded", NULL);
    }
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

bool MdoApiRunRoute(MdoApiContext* Context)
{
    char RunId[MDO_RUN_ID_CAPACITY];
    MdoRunSnapshot* Snapshot;
    MdoRunInfo Info;
    const char* FinalText = NULL;
    size_t FinalTextSize = 0u;
    xwork_error Error;
    xvalue* Data = NULL;
    bool Found;
    if ( !MdoApiRunPath(Context, RunId) )
        return MdoApiReplyError(Context, 400u, "invalid_run_path",
            "The interactive run ID is invalid", NULL);
    if ( Context->Request->head->MethodCode == XHTTP_METHOD_DELETE &&
         !MdoApiRunNoBody(Context) )
        return MdoApiReplyError(Context, 400u, "body_not_allowed",
            "This operation does not accept a request body", NULL);
    if ( Context->Request->head->MethodCode == XHTTP_METHOD_DELETE ) {
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        if ( !MdoRunGetInfo(RunId, &Info) )
            return MdoApiReplyError(Context, 404u, "run_not_found",
                "The requested interactive run does not exist", NULL);
        if ( !Info.Terminal && !Info.CancelRequested && !Info.Finishing &&
             !MdoGoalPauseForStop(Info.ProjectId, Info.SessionId, RunId) )
            xrtClearError(); /* Goal persistence must not block cancellation. */
        if ( !MdoRunStop(RunId, &Info, &Error) )
            return MdoApiReplyError(Context, 404u, "run_not_found",
                "The requested interactive run does not exist", NULL);
        if ( !MdoApiRunValue(&Info, NULL, 0u, false, &Data) )
            return MdoApiReplyError(Context, 500u, "run_result_unavailable",
                "The cancellation result could not be created", NULL);
        return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
    }
    memset(&Error, 0, sizeof(Error));
    if ( !MdoRunManagerPump(NULL, &Error) )
        return MdoApiReplyError(Context, 503u, "run_service_unavailable",
            "The interactive run service is unavailable", NULL);
    Snapshot = MdoRunSnapshotCreate(&Error);
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    Found = Snapshot != NULL && MdoRunSnapshotFind(Snapshot, RunId, &Info);
    if ( !Found ) {
        bool Unavailable = Snapshot == NULL;
        MdoRunSnapshotRelease(Snapshot);
        return MdoApiReplyError(Context, Unavailable ? 503u : 404u,
            Unavailable ? "run_service_unavailable" : "run_not_found",
            Unavailable ? "The interactive run service is unavailable" :
            "The requested interactive run does not exist", NULL);
    }
    if ( !MdoRunSnapshotResult(Snapshot, RunId, &FinalText, &FinalTextSize) ||
         !MdoApiRunValue(&Info, FinalText, FinalTextSize, true, &Data) ) {
        MdoRunSnapshotRelease(Snapshot);
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u, "run_result_unavailable",
            "The interactive run result could not be created", NULL);
    }
    MdoRunSnapshotRelease(Snapshot);
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

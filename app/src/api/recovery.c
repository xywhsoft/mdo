#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "profile.h"
#include "../../include/mdo/tool_catalog.h"
#include "../../include/mdo/agents.h"
#include "../../include/mdo/goals.h"
#include "../../include/mdo/runs.h"
#include "../../include/mdo/sessions.h"

#define MDO_API_RECOVERY_CALL_ID_CAPACITY 257u
#define MDO_API_RECOVERY_TOOL_CAPACITY 129u
#define MDO_API_RECOVERY_ARGUMENT_MAX (16u * 1024u)
#define MDO_API_RECOVERY_ARGUMENT_TOTAL_MAX (128u * 1024u)

static bool MdoApiRecoveryPath(const MdoApiContext* Context,
    char Project[MDO_PROJECT_ID_CAPACITY],
    char SessionId[MDO_SESSION_ID_CAPACITY])
{
    size_t Part;
    if ( Context->ParamCount != 2u || Context->Params[0].Size == 0u ||
         Context->Params[0].Size >= MDO_PROJECT_ID_CAPACITY ||
         Context->Params[1].Size == 0u ||
         Context->Params[1].Size >= MDO_SESSION_ID_CAPACITY ) return false;
    for ( Part = 0u; Part < 2u; ++Part ) {
        size_t Index;
        xstrview Value = Context->Params[Part];
        for ( Index = 0u; Index < Value.Size; ++Index ) {
            unsigned char Byte = (unsigned char)Value.Data[Index];
            if ( (Byte >= 'a' && Byte <= 'z') ||
                 (Byte >= 'A' && Byte <= 'Z') ||
                 (Byte >= '0' && Byte <= '9') || Byte == '-' ||
                 Byte == '_' || (Byte == '.' && Index != 0u) ) continue;
            return false;
        }
    }
    memcpy(Project, Context->Params[0].Data, Context->Params[0].Size);
    Project[Context->Params[0].Size] = '\0';
    memcpy(SessionId, Context->Params[1].Data, Context->Params[1].Size);
    SessionId[Context->Params[1].Size] = '\0';
    return true;
}

static bool MdoApiRecoveryFailure(MdoApiContext* Context,
    const xwork_error* Error, const char* ConflictCode)
{
    if (Error && Error->eCode == XWORK_ERROR_CONTEXT &&
        (!strcmp(Error->sMessage, MDO_SESSION_RUNTIME_BUSY_ERROR) ||
         !strcmp(Error->sMessage, MDO_SESSION_RUNTIME_CLAIMED_ERROR)))
        return MdoApiReplyError(Context, 409u, "session_runtime_busy",
            "The session runtime is temporarily busy; wait and retry", NULL);
    bool Reply=false;if(MdoApiReplyAgentFailure(Context,Error,&Reply))return Reply;
    const xerror* Cause = xrtGetError();
    xerrkind Kind = Cause != NULL ? xrtErrorKind(Cause) : XERR_NONE;
    xrtClearError();
    if ( Kind == XERR_NOT_FOUND )
        return MdoApiReplyError(Context, 404u, "session_not_found",
            "The requested session does not exist", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_MODEL )
        return MdoApiReplyModelProfileFailure(Context, &Error->tModelError,
            "recovery_service_unavailable");
    if ( Error != NULL &&
         (Error->eCode == XWORK_ERROR_CONTEXT ||
          Error->eCode == XWORK_ERROR_POLICY ||
          Error->eCode == XWORK_ERROR_RECOVERY_REQUIRED) )
        return MdoApiReplyError(Context, 409u, ConflictCode,
            "The recovery state changed or the session is not idle", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_INVALID_ARGUMENT )
        return MdoApiReplyError(Context, 422u, "recovery_resume_invalid",
            "The recovery decision document is invalid", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_LIMIT )
        return MdoApiReplyError(Context, 429u, "run_limit_reached",
            "The interactive run limit was reached", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_IO )
        return MdoApiReplyError(Context, 500u, "session_read_failed",
            "The session could not be opened", NULL);
    return MdoApiReplyError(Context, 503u, "recovery_service_unavailable",
        "The recovery service is unavailable", NULL);
}

static bool MdoApiRecoveryEffectNames(xwork_tool_effects Effects,
    xvalue** Value)
{
    static const struct {
        xwork_tool_effects Flag;
        const char* Name;
    } Names[] = {
        { XWORK_TOOL_EFFECT_READ, "read" },
        { XWORK_TOOL_EFFECT_WORKSPACE_WRITE, "workspace_write" },
        { XWORK_TOOL_EFFECT_PROCESS, "process" },
        { XWORK_TOOL_EFFECT_NETWORK, "network" },
        { XWORK_TOOL_EFFECT_EXTERNAL_SERVICE, "external_service" },
        { XWORK_TOOL_EFFECT_SECRETS, "secrets" },
        { XWORK_TOOL_EFFECT_SCHEDULE, "schedule" },
        { XWORK_TOOL_EFFECT_AGENT_DELEGATION, "agent_delegation" }
    };
    xvalue* Result = xrtValueArray();
    size_t Index;
    if ( Result == NULL ) return false;
    for ( Index = 0u; Index < sizeof(Names) / sizeof(Names[0]); ++Index ) {
        if ( (Effects & Names[Index].Flag) != 0u &&
             !MdoApiValueAppendString(Result, Names[Index].Name) ) {
            xrtValueRelease(Result);
            return false;
        }
    }
    *Value = Result;
    return true;
}

static bool MdoApiRecoveryItemValue(const xwork_recovery_call_info* Info,
    xvalue** Value)
{
    xvalue* Item = xrtValueObject();
    xvalue* Effects = NULL;
    bool Ok = Item != NULL && MdoApiRecoveryEffectNames(Info->uEffects,
        &Effects) &&
        MdoApiValueSetUInt(Item, "turn", Info->uTurn) &&
        MdoApiValueSetUInt(Item, "catalog_generation",
            Info->uCatalogGeneration) &&
        MdoApiValueSetString(Item, "tool_call_id", Info->sToolCallId) &&
        MdoApiValueSetString(Item, "tool", Info->sToolName) &&
        MdoApiValueSetString(Item, "arguments_json", Info->sArgumentsJson) &&
        MdoApiValueSetUInt(Item, "effect_mask", Info->uEffects) &&
        MdoApiValueSetTake(Item, "effects", &Effects) &&
        MdoApiValueSetBool(Item, "tool_available", Info->bToolAvailable) &&
        MdoApiValueSetBool(Item, "automatic_retry_safe",
            Info->bAutomaticRetrySafe);
    xrtValueRelease(Effects);
    if ( !Ok ) {
        xrtValueRelease(Item);
        return false;
    }
    *Value = Item;
    return true;
}

static bool MdoApiRecoveryReply(MdoApiContext* Context, const MdoRecoveryView* View)
{
    const MdoSessionInfo* SessionInfo = &View->Info;
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    size_t Count = xworkRecoverySnapshotCount(View->Snapshot);
    size_t ArgumentTotal = 0u;
    uint64 CatalogGeneration = 0u;
    size_t Index;
    bool AllRead = true;
    char Requested[MDO_RUN_ID_CAPACITY];
    bool ContinuePending = MdoRunContinuePending(SessionInfo->ProjectId, SessionInfo->Id, Requested);
    bool Ok = Data != NULL && Items != NULL &&
        Count <= MDO_API_RECOVERY_CALL_MAX;

    for ( Index = 0u; Ok && Index < Count; ++Index ) {
        xwork_recovery_call_info Info;
        xvalue* Item = NULL;
        size_t CallIdSize;
        size_t ToolSize;
        size_t ArgumentSize;
        Ok = MdoRecoveryCall(View, Index, &Info);
        if ( !Ok ) break;
        AllRead = AllRead && Info.bToolAvailable && Info.bAutomaticRetrySafe;
        CallIdSize = strlen(Info.sToolCallId);
        ToolSize = strlen(Info.sToolName);
        ArgumentSize = strlen(Info.sArgumentsJson);
        Ok = CallIdSize != 0u &&
            CallIdSize < MDO_API_RECOVERY_CALL_ID_CAPACITY &&
            ToolSize != 0u && ToolSize < MDO_API_RECOVERY_TOOL_CAPACITY &&
            ArgumentSize <= MDO_API_RECOVERY_ARGUMENT_MAX &&
            ArgumentTotal <= MDO_API_RECOVERY_ARGUMENT_TOTAL_MAX -
                ArgumentSize &&
            xrtUtf8Valid(xrtStrViewN(Info.sToolCallId, CallIdSize), NULL) &&
            xrtUtf8Valid(xrtStrViewN(Info.sToolName, ToolSize), NULL) &&
            xrtUtf8Valid(xrtStrViewN(Info.sArgumentsJson, ArgumentSize), NULL);
        if ( !Ok ) break;
        ArgumentTotal += ArgumentSize;
        if ( Index == 0u ) CatalogGeneration = Info.uCatalogGeneration;
        else if ( CatalogGeneration != Info.uCatalogGeneration ) Ok = false;
        if ( Ok ) Ok = MdoApiRecoveryItemValue(&Info, &Item) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetString(Data, "project_id", SessionInfo->ProjectId) &&
        (View->CheckpointUnavailable ?
            (MdoApiValueSetString(Data, "turn_state", "review") &&
             MdoApiValueSetString(Data, "recovery_action", "check_storage") &&
             MdoApiValueSetString(Data, "recovery_reason", "checkpoint_unavailable")) :
            MdoApiTurnFields(Data, &View->Turn)) &&
        MdoApiValueSetString(Data, "session_id", SessionInfo->Id) &&
        MdoApiValueSetUInt(Data, "revision", SessionInfo->Revision) &&
        MdoApiValueSetUInt(Data, "last_sequence", View->LastSequence) &&
        MdoApiValueSetUInt(Data, "catalog_generation", CatalogGeneration) &&
        MdoApiValueSetString(Data, "recovery_token", View->Token) &&
        MdoApiValueSetBool(Data, "resume_required", View->Required) &&
        MdoApiValueSetBool(Data, "continue_pending", ContinuePending) &&
        MdoApiValueSetBool(Data, "service_interrupted", View->Interrupted) &&
        MdoApiValueSetBool(Data, "user_stopped", View->UserStopped) &&
        MdoApiValueSetBool(Data, "goal_owned", View->GoalContinuation ||
            MdoGoalOwnsTurn(SessionInfo->ProjectId, SessionInfo->Id, View->GoalRun)) &&
        MdoApiValueSetBool(Data, "automatic_resume", AllRead && (View->Interrupted || MdoTurnScheduled(&View->Turn))) &&
        MdoApiValueSetString(Data, "history_epoch", View->Epoch) &&
        MdoApiValueSetUInt(Data, "total", Count) &&
        MdoApiValueSetTake(Data, "items", &Items);
    xrtValueRelease(Items);
    if ( !Ok ) {
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 409u,
            "recovery_view_too_large",
            "The pending recovery state cannot be represented safely", NULL);
    }
    {
        char EntityTag[96];
        int Written = snprintf(EntityTag, sizeof(EntityTag),
            "\"mdo-session-%s-%llu\"", SessionInfo->Id,
            (unsigned long long)SessionInfo->Revision);
        if ( Written <= 0 || (size_t)Written >= sizeof(EntityTag) ) {
            xrtValueRelease(Data);
            return MdoApiReplyError(Context, 500u,
                "recovery_result_unavailable",
                "The recovery result could not be created", NULL);
        }
        return MdoApiReplySuccessTakeEntityTag(Context, 200u, Data,
            EntityTag);
    }
}

static bool MdoApiAttemptId(const xvalue* Value, char Id[MDO_RUN_ID_CAPACITY])
{
    xstrview Text;
    if (!Value || !xrtValueGetString(Value, &Text) || Text.Size <= 4u ||
        Text.Size >= MDO_RUN_ID_CAPACITY || memcmp(Text.Data, "run-", 4u) ||
        memchr(Text.Data, 0, Text.Size)) return false;
    memcpy(Id, Text.Data, Text.Size);
    Id[Text.Size] = 0;
    return true;
}

bool MdoApiSessionPauseRecoveryRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY], Attempt[MDO_RUN_ID_CAPACITY];
    MdoApiJsonBody Body;
    if (!MdoApiRecoveryPath(Context, Project, Session))
        return MdoApiReplyError(Context, 400u, "invalid_session_path", "Invalid session path", NULL);
    MdoApiBodyStatus Status = MdoApiJsonBodyRead(Context, &Body);
    if (Status != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Status);
    bool Valid = xrtValueType(Body.Value) == XVALUE_OBJECT && xrtValueCount(Body.Value) == 1u &&
        MdoApiAttemptId(xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("turn_run_id")), Attempt);
    MdoApiJsonBodyUnit(&Body);
    if (!Valid) return MdoApiReplyError(Context, 422u, "recovery_resume_invalid", "Invalid turn run ID", NULL);
    if (!MdoTurnPause(Project, Session, Attempt))
        return MdoApiReplyError(Context, 409u, "recovery_state_conflict", "The pending retry changed", NULL);
    MdoApiQueueSchedule(Project, Session, true);
    return MdoApiReplySuccessTake(Context, 200u, xrtValueBool(true), NULL);
}

bool MdoApiSessionRecoveryRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], SessionId[MDO_SESSION_ID_CAPACITY];
    if (!MdoApiRecoveryPath(Context, Project, SessionId))
        return MdoApiReplyError(Context, 400u, "invalid_session_path", "The project or session ID is invalid", NULL);
    if (MdoApiQueueContinuationPending(Project, SessionId))
        return MdoApiReplyError(Context, 409u, "session_busy", "A saved message is continuing this conversation", NULL);
    MdoRecoveryView View;
    xwork_error Error;
    if (!MdoRecoveryInspect(Project, SessionId, &View, &Error))
        return Error.eCode == XWORK_ERROR_NONE ?
            MdoApiReplyError(Context, 503u, "recovery_result_unavailable", "The recovery state could not be inspected", NULL) :
            MdoApiRecoveryFailure(Context, &Error, "recovery_state_conflict");
    /* Do not publish a recovery decision made before the queue acquired ownership. */
    bool Result = MdoApiQueueContinuationPending(Project, SessionId) ?
        MdoApiReplyError(Context, 409u, "session_busy", "A saved message is continuing this conversation", NULL) :
        MdoApiRecoveryReply(Context, &View);
    MdoRecoveryUnit(&View);
    return Result;
}

static bool MdoApiRecoveryDecision(const xvalue* Value,
    xwork_recovery_decision* Decision,
    char CallId[MDO_API_RECOVERY_CALL_ID_CAPACITY])
{
    const xvalue* IdValue;
    const xvalue* ActionValue;
    xstrview Id;
    xstrview Action;
    if ( Value == NULL || xrtValueType(Value) != XVALUE_OBJECT ||
         xrtValueCount(Value) != 2u ) return false;
    IdValue = xrtValueObjectGet(Value, XRT_STR_LITERAL("tool_call_id"));
    ActionValue = xrtValueObjectGet(Value, XRT_STR_LITERAL("action"));
    if ( IdValue == NULL || ActionValue == NULL ||
         xrtValueType(IdValue) != XVALUE_STRING ||
         xrtValueType(ActionValue) != XVALUE_STRING ||
         !xrtValueGetString(IdValue, &Id) ||
         !xrtValueGetString(ActionValue, &Action) || Id.Size == 0u ||
         Id.Size >= MDO_API_RECOVERY_CALL_ID_CAPACITY ||
         memchr(Id.Data, 0, Id.Size) != NULL ||
         !xrtUtf8Valid(Id, NULL) ) return false;
    memcpy(CallId, Id.Data, Id.Size);
    CallId[Id.Size] = '\0';
    xworkRecoveryDecisionInit(Decision);
    Decision->sToolCallId = CallId;
    if ( Action.Size == sizeof("retry") - 1u &&
         memcmp(Action.Data, "retry", Action.Size) == 0 )
        Decision->eAction = XWORK_RECOVERY_RETRY;
    else if ( Action.Size == sizeof("record_uncertain") - 1u &&
              memcmp(Action.Data, "record_uncertain", Action.Size) == 0 )
        Decision->eAction = XWORK_RECOVERY_RECORD_UNCERTAIN;
    else return false;
    return true;
}

static bool MdoApiRecoveryToken(const xvalue* Object,
    char Token[MDO_AGENT_RECOVERY_TOKEN_CAPACITY])
{
    const xvalue* Value = xrtValueObjectGet(Object,
        XRT_STR_LITERAL("recovery_token"));
    xstrview Text;
    size_t Index;
    if ( Value == NULL || xrtValueType(Value) != XVALUE_STRING ||
         !xrtValueGetString(Value, &Text) ||
         Text.Size != MDO_AGENT_RECOVERY_TOKEN_CAPACITY - 1u ) return false;
    for ( Index = 0u; Index < Text.Size; ++Index ) {
        unsigned char Byte = (unsigned char)Text.Data[Index];
        if ( !((Byte >= '0' && Byte <= '9') ||
               (Byte >= 'a' && Byte <= 'f')) ) return false;
    }
    memcpy(Token, Text.Data, Text.Size);
    Token[Text.Size] = '\0';
    return true;
}

static bool MdoApiRecoveryUnsigned(const xvalue* Value, uint64* Output)
{
    int64 Signed;
    if ( Value == NULL || Output == NULL ) return false;
    if ( xrtValueType(Value) == XVALUE_UINT )
        return xrtValueGetUInt(Value, Output);
    if ( xrtValueType(Value) != XVALUE_INT ||
         !xrtValueGetInt(Value, &Signed) || Signed < 0 ) return false;
    *Output = (uint64)Signed;
    return true;
}

bool MdoApiSessionResumeRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char CallIds[MDO_API_RECOVERY_CALL_MAX]
        [MDO_API_RECOVERY_CALL_ID_CAPACITY];
    xwork_recovery_decision Decisions[MDO_API_RECOVERY_CALL_MAX];
    xwork_resume_options ResumeOptions;
    MdoRunStartOptions Options;
    MdoRunInfo Info;
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    const xvalue* DecisionValues;
    char RecoveryToken[MDO_AGENT_RECOVERY_TOKEN_CAPACITY];
    size_t Count;
    size_t Index;
    bool Valid;
    xwork_error Error;
    char ClientResumeId[33] = {0};
    const xvalue* ClientIdValue;
    const xvalue* ProfileValue;
    MdoApiProfile ExpectedProfile = {0};
    xstrview ClientId;

    if ( !MdoApiRecoveryPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if ( BodyStatus != MDO_API_BODY_OK )
        return MdoApiReplyBodyError(Context, BodyStatus);
    DecisionValues = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("decisions")) : NULL;
    ClientIdValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("client_resume_id")) : NULL;
    ProfileValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("expected_profile")) : NULL;
    char ExpectedAttempt[MDO_RUN_ID_CAPACITY];
    const xvalue* Attempt = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("turn_run_id"));
    Valid = xrtValueType(Body.Value) == XVALUE_OBJECT &&
        xrtValueCount(Body.Value) == 2u + (ClientIdValue != NULL ? 1u : 0u) +
            (ProfileValue != NULL ? 1u : 0u) + (Attempt != NULL ? 1u : 0u) &&
        (!Attempt || MdoApiAttemptId(Attempt, ExpectedAttempt)) &&
        MdoApiRecoveryToken(Body.Value, RecoveryToken) &&
        DecisionValues != NULL &&
        xrtValueType(DecisionValues) == XVALUE_ARRAY &&
        (ProfileValue == NULL ||
         (MdoApiProfileRead(ProfileValue, &ExpectedProfile) && ExpectedProfile.Present));
    if ( Valid && ClientIdValue != NULL ) {
        Valid = xrtValueType(ClientIdValue) == XVALUE_STRING &&
            xrtValueGetString(ClientIdValue, &ClientId) && ClientId.Size == 32u;
        for ( Index = 0u; Valid && Index < ClientId.Size; ++Index )
            if ( !((ClientId.Data[Index] >= '0' && ClientId.Data[Index] <= '9') ||
                   (ClientId.Data[Index] >= 'a' && ClientId.Data[Index] <= 'f')) ) Valid = false;
        if ( Valid ) memcpy(ClientResumeId, ClientId.Data, 32u);
    }
    Count = Valid ? xrtValueCount(DecisionValues) : 0u;
    Valid = Valid && Count <= MDO_API_RECOVERY_CALL_MAX;
    for ( Index = 0u; Valid && Index < Count; ++Index ) {
        size_t Previous;
        Valid = MdoApiRecoveryDecision(xrtValueArrayGet(DecisionValues,
            Index), &Decisions[Index], CallIds[Index]);
        for ( Previous = 0u; Valid && Previous < Index; ++Previous ) {
            if ( strcmp(CallIds[Index], CallIds[Previous]) == 0 )
                Valid = false;
        }
    }
    if ( !Valid ) {
        MdoApiJsonBodyUnit(&Body);
        return MdoApiReplyError(Context, 422u,
            "recovery_resume_invalid",
            "Resume requires a recovery token and unique retry or uncertainty decisions",
            NULL);
    }
    xworkResumeOptionsInit(&ResumeOptions);
    ResumeOptions.pDecisions = Decisions;
    ResumeOptions.iDecisionCount = Count;
    MdoRunStartOptionsInit(&Options);
    Options.Origin = Context->ApplicationContext ? mdoCallOrigin(Context->ApplicationContext) : MDO_ORIGIN_USER;
    Options.ProjectId = Project;
    Options.SessionId = SessionId;
    Options.Resume = true;
    Options.RecoveryToken = RecoveryToken;
    Options.ExpectedAttempt = Attempt ? ExpectedAttempt : NULL;
    Options.ClientResumeId = ClientIdValue != NULL ? ClientResumeId : NULL;
    Options.ResumeOptions = &ResumeOptions;
    if ( ExpectedProfile.Present ) {
        Options.ProfileModelId = ExpectedProfile.ModelId;
        Options.ProfileReasoningEffort = ExpectedProfile.ReasoningEffort;
        Options.ProfilePermissionProfile = ExpectedProfile.PermissionProfile;
    }
    bool Attempted = false;
    Valid = MdoStartContinuation(&Options, MDO_CONTINUE_EXPLICIT, NULL, &Info, &Error, &Attempted);
    MdoApiJsonBodyUnit(&Body);
    if (Context->ApplicationResponse)
        Context->ApplicationResponse->MayHaveCompleted = Valid || Attempted;
    if (!Valid && Error.eCode == XWORK_ERROR_CONTEXT && !strcmp(Error.sMessage, "queue_continuation_pending"))
        return MdoApiReplyError(Context, 409u, "recovery_state_conflict",
            "A saved message is continuing this conversation", NULL);
    if (!Valid) return MdoApiRecoveryFailure(Context, &Error, "recovery_state_conflict");
    {
        xvalue* Data = NULL;
        /* Run JSON is shared with the regular run endpoints. Keep the small
         * response explicit here to avoid a public serializer dependency. */
        Data = xrtValueObject();
        if ( Data == NULL ||
             !MdoApiValueSetString(Data, "id", Info.Id) ||
             !MdoApiTurnFields(Data, &Info.Turn) ||
             !MdoApiValueSetString(Data, "project_id", Info.ProjectId) ||
             !MdoApiValueSetString(Data, "session_id", Info.SessionId) ||
             !MdoApiValueSetString(Data, "state", "running") ||
             !MdoApiValueSetString(Data, "result", "pending") ||
             !MdoApiValueSetBool(Data, "terminal", false) ||
             !MdoApiValueSetBool(Data, "cancel_requested", false) ||
             !MdoApiValueSetBool(Data, "resume", true) ||
             !MdoApiValueSetString(Data, "model_id", Info.ModelId) ||
             !MdoApiValueSetString(Data, "reasoning_effort", Info.ReasoningEffort) ||
             !MdoApiValueSetString(Data, "client_resume_id", Info.ClientResumeId) ) {
            xrtValueRelease(Data);
            return MdoApiReplyError(Context, 500u,
                "run_result_unavailable",
                "The recovery run started but its result could not be created",
                NULL);
        }
        return MdoApiReplySuccessTake(Context, 202u, Data, NULL);
    }
}

bool MdoApiSessionAbandonRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    const xvalue* RevisionValue;
    const xvalue* SequenceValue;
    MdoSession* Session;
    MdoSessionInfo Info;
    xwork_error Error;
    uint64 Revision;
    uint64 Sequence;
    uint64 FinishedSequence = 0u;
    xvalue* Data;
    bool Ok;
    if ( !MdoApiRecoveryPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if ( BodyStatus != MDO_API_BODY_OK )
        return MdoApiReplyBodyError(Context, BodyStatus);
    RevisionValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("revision")) : NULL;
    SequenceValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("last_sequence")) : NULL;
    Ok = xrtValueType(Body.Value) == XVALUE_OBJECT &&
        xrtValueCount(Body.Value) == 2u && RevisionValue != NULL &&
        SequenceValue != NULL &&
        MdoApiRecoveryUnsigned(RevisionValue, &Revision) &&
        MdoApiRecoveryUnsigned(SequenceValue, &Sequence) &&
        Revision != 0u && Sequence != 0u;
    MdoApiJsonBodyUnit(&Body);
    if ( !Ok ) return MdoApiReplyError(Context, 422u,
        "recovery_abandon_invalid",
        "Abandon requires the exact session revision and ledger sequence",
        NULL);
    if ( MdoApiQueueContinuationPending(Project, SessionId) )
        return MdoApiReplyError(Context, 409u, "recovery_state_conflict",
            "A saved message is continuing this conversation", NULL);
    memset(&Error, 0, sizeof(Error));
    xrtClearError();
    Session = MdoSessionOpen(Project, SessionId, NULL, &Error);
    if ( Session == NULL ) return MdoApiRecoveryFailure(Context, &Error,
        "recovery_state_conflict");
    Ok = MdoSessionFinishInterrupted(Session, Revision, Sequence,
        &FinishedSequence, &Error);
    if (Ok) MdoTurnAbandoned(Project, SessionId, Sequence);
    memset(&Info, 0, sizeof(Info));
    Info.Size = sizeof(Info);
    if ( Ok ) Ok = MdoSessionGetInfo(Session, &Info);
    MdoSessionRelease(Session);
    if ( !Ok ) return MdoApiRecoveryFailure(Context, &Error,
        "recovery_state_conflict");
    Data = xrtValueObject();
    if ( Data == NULL ||
         !MdoApiValueSetBool(Data, "resume_required", false) ||
         !MdoApiValueSetUInt(Data, "revision", Info.Revision) ||
         !MdoApiValueSetUInt(Data, "last_sequence", FinishedSequence) ) {
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u,
            "recovery_result_unavailable",
            "The interrupted turn was closed but its result is unavailable",
            NULL);
    }
    return MdoApiReplySuccessTakeRevision(Context, 200u, Data, Info.Revision);
}

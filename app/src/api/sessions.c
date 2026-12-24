#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/projects.h"
#include "../../include/mdo/sessions.h"
#include "../../include/mdo/runs.h"
#include "../../include/mdo/session_external.h"
#include "../../include/mdo/models.h"
#include "../sessions/internal.h"
#include "project_references.h"

static xmutex* g_MdoApiSessionCreateLock;

/* Short-lived replies for one exact history edit, within the current write
 * epoch. Restart/purge fences and the original event/revision guards remain
 * authoritative. No receipt files or general mutation retry API are needed. */
#define MDO_API_EDIT_REPLIES 64u
#define MDO_API_EDIT_REPLY_TTL_US 180000000u
typedef struct MdoApiEditReply {
    uint8 ReplacementHash[32];
    char HistoryToken[65], ResultHistoryToken[65];
    char Project[MDO_PROJECT_ID_CAPACITY];
    char Session[MDO_SESSION_ID_CAPACITY];
    char Id[33];
    char WriteToken[MDO_API_WRITE_TOKEN_CAPACITY];
    uint64 BaseRevision;
    uint64 Revision;
    uint64 ThroughSequence;
    uint64 SourceEventId;
    uint64 ExpiresAt;
    int64 CreatedAt;
} MdoApiEditReply;
static MdoApiEditReply g_MdoApiEditReplies[MDO_API_EDIT_REPLIES];

bool MdoApiSessionsInit(void)
{
    if ( g_MdoApiSessionCreateLock != NULL ) return true;
    g_MdoApiSessionCreateLock = xrtMutexCreate();
    return g_MdoApiSessionCreateLock != NULL;
}

void MdoApiSessionsUnit(void)
{
    if ( g_MdoApiSessionCreateLock != NULL )
        xrtMutexDestroy(g_MdoApiSessionCreateLock);
    g_MdoApiSessionCreateLock = NULL;
    memset(g_MdoApiEditReplies, 0, sizeof(g_MdoApiEditReplies));
}

static bool MdoApiClientSessionIdValid(const char* Id)
{
    size_t i;
    if ( strlen(Id) != 32u ) return false;
    for ( i = 0u; i < 32u; ++i )
        if ( !((Id[i] >= '0' && Id[i] <= '9') ||
               (Id[i] >= 'a' && Id[i] <= 'f')) ) return false;
    return true;
}

#include "../application/session_create.inc.c"

typedef enum MdoApiSessionPreconditionStatus {
    MDO_API_SESSION_PRECONDITION_OK = 0,
    MDO_API_SESSION_PRECONDITION_MISSING,
    MDO_API_SESSION_PRECONDITION_INVALID
} MdoApiSessionPreconditionStatus;

typedef enum MdoApiSessionPatchKind {
    MDO_API_SESSION_PATCH_NONE = 0,
    MDO_API_SESSION_PATCH_TITLE,
    MDO_API_SESSION_PATCH_PINNED,
    MDO_API_SESSION_PATCH_ARCHIVED
} MdoApiSessionPatchKind;

static bool MdoApiSessionText(const xvalue* Object, cstr Name,
    char* Output, size_t Capacity, bool Required, bool EmptyAllowed,
    size_t* Present)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Name));
    xstrview Text;
    if ( Value == NULL ) return !Required;
    (*Present)++;
    if ( xrtValueType(Value) != XVALUE_STRING ||
         !xrtValueGetString(Value, &Text) || (!EmptyAllowed && Text.Size == 0u) ||
         Text.Size >= Capacity ||
         (Text.Size != 0u && memchr(Text.Data, 0, Text.Size) != NULL) )
        return false;
    if ( Text.Size != 0u ) memcpy(Output, Text.Data, Text.Size);
    Output[Text.Size] = '\0';
    return true;
}

static bool MdoApiSessionString(const xvalue* Object, cstr Name,
    char* Output, size_t Capacity, bool Required, size_t* Present)
{
    return MdoApiSessionText(Object, Name, Output, Capacity, Required,
        false, Present);
}

static bool MdoApiSessionUnsigned(const xvalue* Object, cstr Name,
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
    if ( Number == 0u || Number > UINT32_MAX ) return false;
    *Output = (uint32)Number;
    return true;
}

static bool MdoApiSessionUInt64(const xvalue* Object, cstr Name,
    uint64* Output, size_t* Present)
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
    *Output = Number;
    return true;
}

static bool MdoApiSessionProtocol(cstr Text, MdoModelProtocol* Protocol)
{
    if ( Text[0] == '\0' || strcmp(Text, "default") == 0 ) {
        *Protocol = 0;
        return true;
    }
    if ( strcmp(Text, "openai-chat-completions") == 0 )
        *Protocol = MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    else if ( strcmp(Text, "openai-responses") == 0 )
        *Protocol = MDO_MODEL_PROTOCOL_OPENAI_RESPONSES;
    else if ( strcmp(Text, "anthropic-messages") == 0 )
        *Protocol = MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES;
    else return false;
    return true;
}

static bool MdoApiSessionPath(const MdoApiContext* Context,
    char Project[MDO_PROJECT_ID_CAPACITY],
    char SessionId[MDO_SESSION_ID_CAPACITY])
{
    if ( Context->ParamCount != 2u || Context->Params[0].Size == 0u ||
         Context->Params[0].Size >= MDO_PROJECT_ID_CAPACITY ||
         Context->Params[1].Size == 0u ||
         Context->Params[1].Size >= MDO_SESSION_ID_CAPACITY ) return false;
    memcpy(Project, Context->Params[0].Data, Context->Params[0].Size);
    Project[Context->Params[0].Size] = '\0';
    memcpy(SessionId, Context->Params[1].Data, Context->Params[1].Size);
    SessionId[Context->Params[1].Size] = '\0';
    return true;
}

static bool MdoApiSessionNoBody(const MdoApiContext* Context)
{
    const xhttp1head* Head = Context->Request->head;
    return !(((Head->Flags & (uint32)XHTTP1_CONTENT_LENGTH) != 0u &&
              Head->ContentLength != 0u) ||
             (Head->Flags & (uint32)XHTTP1_TRANSFER_ENCODING) != 0u);
}

static MdoApiSessionPreconditionStatus MdoApiSessionExpectedRevision(
    const MdoApiContext* Context, const char* SessionId, uint64* Revision,
    bool* MatchesSession)
{
    static const char Prefix[] = "\"mdo-session-";
    const xhttpfield* Field = NULL;
    xhttpnext Next;
    xstrview Value;
    uint64 Number = 0u;
    size_t PrefixSize = sizeof(Prefix) - 1u;
    size_t Dash;
    size_t Index;
    size_t SessionSize = strlen(SessionId);

    *MatchesSession = false;
    Next = xrtHttpFieldGetUnique(Context->Request->head->Fields,
        Context->Request->head->FieldCount, XRT_STR_LITERAL("If-Match"),
        &Field);
    if ( Next == XHTTP_NEXT_END )
        return MDO_API_SESSION_PRECONDITION_MISSING;
    if ( Next != XHTTP_NEXT_ITEM || Field == NULL )
        return MDO_API_SESSION_PRECONDITION_INVALID;
    Value = xrtStrTrim(Field->Value);
    if ( Value.Size < PrefixSize + 4u ||
         memcmp(Value.Data, Prefix, PrefixSize) != 0 ||
         Value.Data[Value.Size - 1u] != '"' )
        return MDO_API_SESSION_PRECONDITION_INVALID;
    Dash = Value.Size - 2u;
    while ( Dash > PrefixSize && Value.Data[Dash] != '-' ) Dash--;
    if ( Dash == PrefixSize || Value.Data[Dash] != '-' )
        return MDO_API_SESSION_PRECONDITION_INVALID;
    for ( Index = PrefixSize; Index < Dash; Index++ ) {
        unsigned char Byte = (unsigned char)Value.Data[Index];
        size_t IdIndex = Index - PrefixSize;
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && IdIndex != 0u) ) continue;
        return MDO_API_SESSION_PRECONDITION_INVALID;
    }
    if ( Dash + 1u >= Value.Size - 1u )
        return MDO_API_SESSION_PRECONDITION_INVALID;
    for ( Index = Dash + 1u; Index + 1u < Value.Size; Index++ ) {
        uint64 Digit;
        if ( Value.Data[Index] < '0' || Value.Data[Index] > '9' )
            return MDO_API_SESSION_PRECONDITION_INVALID;
        Digit = (uint64)(Value.Data[Index] - '0');
        if ( Number > (UINT64_MAX - Digit) / 10u )
            return MDO_API_SESSION_PRECONDITION_INVALID;
        Number = Number * 10u + Digit;
    }
    if ( Number == 0u ) return MDO_API_SESSION_PRECONDITION_INVALID;
    *MatchesSession = Dash - PrefixSize == SessionSize &&
        memcmp(Value.Data + PrefixSize, SessionId, SessionSize) == 0;
    *Revision = Number;
    return MDO_API_SESSION_PRECONDITION_OK;
}

static bool MdoApiSessionInfoValue(const MdoSessionInfo* Info,
    xvalue** Value)
{
    xvalue* Data = xrtValueObject();
    bool Ok = Data != NULL &&
        MdoApiValueSetString(Data, "id", Info->Id) &&
        MdoApiValueSetString(Data, "project_id", Info->ProjectId) &&
        MdoApiValueSetString(Data, "parent_session_id",
            Info->ParentSessionId) &&
        MdoApiValueSetString(Data, "title", Info->Title) &&
        MdoApiValueSetString(Data, "agent_id", Info->AgentId) &&
        MdoApiValueSetString(Data, "model_id", Info->ModelId) &&
        MdoApiValueSetString(Data, "protocol",
            MdoModelProtocolName(Info->Protocol)) &&
        MdoApiValueSetString(Data, "reasoning_effort",
            Info->ReasoningEffort) &&
        MdoApiValueSetString(Data, "permission_profile",
            Info->PermissionProfile) &&
        MdoApiValueSetString(Data, "workspace_root", Info->WorkspaceRoot) &&
        MdoApiValueSetString(Data, "status",
            Info->Status == MDO_SESSION_ACTIVE ? "active" :
            (Info->Status == MDO_SESSION_ARCHIVED ? "archived" : "trash")) &&
        MdoApiValueSetUInt(Data, "revision", Info->Revision) &&
        MdoApiValueSetInt(Data, "created_at", Info->CreatedAt) &&
        MdoApiValueSetInt(Data, "updated_at", Info->UpdatedAt) &&
        MdoApiValueSetInt(Data, "last_activated_at", Info->LastActivatedAt) &&
        MdoApiValueSetInt(Data, "last_message_at", Info->LastMessageAt) &&
        MdoApiValueSetInt(Data, "last_run_at", Info->LastRunAt) &&
        MdoApiValueSetString(Data, "last_run_outcome", MdoSessionOutcomeName(Info->LastRunOutcome)) &&
        MdoApiValueSetBool(Data, "pinned", Info->Pinned) &&
        MdoApiValueSetBool(Data, "runtime_open", Info->RuntimeOpen) &&
        MdoApiValueSetUInt(Data, "config_revision", Info->ConfigRevision) &&
        MdoApiValueSetUInt(Data, "model_generation", Info->ModelGeneration) &&
        MdoApiValueSetUInt(Data, "module_generation",
            Info->ModuleGeneration) &&
        MdoApiValueSetUInt(Data, "skill_generation", Info->SkillGeneration) &&
        MdoApiValueSetUInt(Data, "max_output_tokens",
            Info->MaxOutputTokens) &&
        MdoApiValueSetUInt(Data, "forked_through_sequence",
            Info->ForkedThroughSequence);
    if ( !Ok ) {
        xrtValueRelease(Data);
        return false;
    }
    *Value = Data;
    return true;
}

static xvalue* MdoProductSessionView(const MdoSessionInfo* Info, char EntityTag[96])
{
    xvalue* Data = NULL;
    int Count = snprintf(EntityTag, 96u,
        "\"mdo-session-%s-%llu\"", Info->Id,
        (unsigned long long)Info->Revision);
    if ( Count <= 0 || (size_t)Count >= 96u ||
         !MdoApiSessionInfoValue(Info, &Data) ) {
        xrtValueRelease(Data);
        return NULL;
    }
    mdo_sdk_context_v1 Scope;MdoApplicationInvocation Invocation={0};mdo_error_v1 Failure={0};xvalue* Execution=NULL;
    MdoApplicationContext(&Scope,&Invocation,"product","session-view",Info->ProjectId,Info->Id,"",Info->WorkspaceRoot,0);Scope.Origin=MDO_ORIGIN_USER;
    if(!MdoApplicationSessionExecution(&Scope,Info,&Execution,&Failure)){
        Execution=xrtValueObject();xrtValueObjectSetNew(Execution,XRT_STR_LITERAL("available"),xrtValueBool(false));
        SdkPut(Execution,"error",Failure.Code);SdkPut(Execution,"message",Failure.Message);
    }
    if (!MdoApiValueSetTake(Data, "execution", &Execution)) {
        xrtValueRelease(Execution);
        xrtValueRelease(Data);
        return NULL;
    }
    return Data;
}

static bool MdoApiSessionReply(MdoApiContext* Context, uint16 Status,
    const MdoSessionInfo* Info)
{
    char EntityTag[96];
    xvalue* Data = MdoProductSessionView(Info, EntityTag);
    if (!Data) return MdoApiReplyError(Context, 500u, "session_result_unavailable",
        "The session result could not be created", NULL);
    return MdoApiReplySuccessTakeEntityTag(Context, Status, Data, EntityTag);
}

static bool MdoApiSessionActiveFailure(MdoApiContext* Context,
    const xwork_error* Error)
{
    if ( Error && Error->eCode == XWORK_ERROR_CONTEXT &&
         (!strcmp(Error->sMessage, MDO_SESSION_RUNTIME_BUSY_ERROR) ||
          !strcmp(Error->sMessage, MDO_SESSION_RUNTIME_CLAIMED_ERROR)) )
        return MdoApiReplyError(Context, 409u, "session_runtime_busy",
            "The session runtime is temporarily busy; wait and retry", NULL);
    bool Reply=false;if(MdoApiReplyAgentFailure(Context,Error,&Reply))return Reply;
    if (Error && !strcmp(Error->sMessage,MDO_SESSION_EXTERNAL_STATE_ERROR))
        return MdoApiReplyError(Context,409u,"session_external_state",MDO_SESSION_EXTERNAL_STATE_ERROR,NULL);
    const xerror* Cause = xrtGetError();
    xerrkind Kind = Cause != NULL ? xrtErrorKind(Cause) : XERR_NONE;
    xrtClearError();
    if ( Error != NULL && Error->eCode == XWORK_ERROR_INVALID_ARGUMENT )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    if ( Kind == XERR_NOT_FOUND )
        return MdoApiReplyError(Context, 404u, "session_not_found",
            "The requested session does not exist", NULL);
    if ( Error != NULL &&
         (Error->eCode == XWORK_ERROR_CONTEXT ||
          Error->eCode == XWORK_ERROR_POLICY ||
          Error->eCode == XWORK_ERROR_LIMIT) )
        return MdoApiReplyError(Context, 409u, "session_state_conflict",
            "The session must be active and idle for this operation", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_MODEL )
        return MdoApiReplyModelProfileFailure(Context, &Error->tModelError,
            "session_service_unavailable");
    if ( Error != NULL &&
         Error->eCode == XWORK_ERROR_OUT_OF_MEMORY )
        return MdoApiReplyError(Context, 503u,
            "session_service_unavailable",
            "The session service is not ready for this operation", NULL);
    return MdoApiReplyError(Context, 500u, "session_operation_failed",
        "The session operation could not be completed", NULL);
}

/* Report a durable boundary before opening the root Agent. Its defining
 * plugin may already be disabled. The actual capture checks again under its
 * exclusive data lease; this early read never authorizes a capture. */
static bool MdoApiSessionExternalCaptureFailure(MdoApiContext* Context,bool* Reply)
{
    char Project[MDO_PROJECT_ID_CAPACITY],Session[MDO_SESSION_ID_CAPACITY];xwork_error Error;
    if (MdoApiSessionPath(Context,Project,Session) &&
        !MdoSessionExternalStatePortable(Project,Session,&Error) &&
        !strcmp(Error.sMessage,MDO_SESSION_EXTERNAL_STATE_ERROR)) {
        *Reply=MdoApiReplyError(Context,409u,"session_external_state",MDO_SESSION_EXTERNAL_STATE_ERROR,NULL);return true;
    }
    return false;
}

static MdoSession* MdoApiSessionOpenSource(MdoApiContext* Context,
    bool RequireRevision, MdoSessionInfo* Info, uint64* ExpectedRevision,
    bool* ReplyResult, uint64* ForkLimit)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    MdoApiSessionPreconditionStatus Precondition;
    MdoSession* Session;
    xwork_error Error;
    bool MatchesSession = false;

    *ReplyResult = false;
    *ExpectedRevision = 0u;
    if ( !MdoApiSessionPath(Context, Project, SessionId) ) {
        *ReplyResult = MdoApiReplyError(Context, 400u,
            "invalid_session_path", "The project or session ID is invalid",
            NULL);
        return NULL;
    }
    if ( RequireRevision ) {
        Precondition = MdoApiSessionExpectedRevision(Context, SessionId,
            ExpectedRevision, &MatchesSession);
        if ( Precondition == MDO_API_SESSION_PRECONDITION_MISSING ) {
            *ReplyResult = MdoApiReplyError(Context, 428u,
                "precondition_required",
                "If-Match must contain the current session ETag", NULL);
            return NULL;
        }
        if ( Precondition != MDO_API_SESSION_PRECONDITION_OK ) {
            *ReplyResult = MdoApiReplyError(Context, 400u,
                "invalid_precondition",
                "If-Match must use the form \"mdo-session-ID-N\"", NULL);
            return NULL;
        }
    }
    memset(&Error, 0, sizeof(Error));
    xrtClearError();
    if ( ForkLimit ) *ForkLimit = UINT64_MAX;
    Session = MdoSessionOpen(Project, SessionId, NULL, &Error);
    if ( !Session && ForkLimit && Error.eCode == XWORK_ERROR_CONTEXT &&
         !strcmp(Error.sMessage, MDO_SESSION_RUNTIME_BUSY_ERROR) )
        Session = MdoRunForkSource(Project, SessionId, ForkLimit);
    if ( Session == NULL ) {
        *ReplyResult = MdoApiSessionActiveFailure(Context, &Error);
        return NULL;
    }
    memset(Info, 0, sizeof(*Info)); Info->Size = sizeof(*Info);
    /* The running handle may predate background naming. Use the same durable
     * revision as the session details endpoint for the fork precondition. */
    bool Live = ForkLimit && *ForkLimit != UINT64_MAX;
    MdoSession* Metadata = Live ? MdoSessionLoad(Project, SessionId, &Error) : Session;
    bool Inspected = Metadata && MdoSessionGetInfo(Metadata, Info);
    if ( Live ) MdoSessionRelease(Metadata);
    if ( !Inspected ) {
        MdoSessionRelease(Session);
        *ReplyResult = MdoApiReplyError(Context, 500u,
            "session_result_unavailable",
            "The session metadata is unavailable", NULL);
        return NULL;
    }
    if ( RequireRevision &&
         (!MatchesSession || Info->Revision != *ExpectedRevision) ) {
        MdoSessionRelease(Session);
        *ReplyResult = MdoApiReplyError(Context, 412u,
            "revision_conflict",
            "The session changed; reload it before updating", NULL);
        return NULL;
    }
    return Session;
}

static MdoSession* MdoApiSessionOpenActive(MdoApiContext* Context,
    bool RequireRevision, MdoSessionInfo* Info, uint64* ExpectedRevision,
    bool* ReplyResult)
{
    return MdoApiSessionOpenSource(Context, RequireRevision, Info,
        ExpectedRevision, ReplyResult, NULL);
}

static bool MdoApiSessionReplyData(MdoApiContext* Context, xvalue* Data,
    const MdoSessionInfo* Info)
{
    char EntityTag[96];
    int Count = snprintf(EntityTag, sizeof(EntityTag),
        "\"mdo-session-%s-%llu\"", Info->Id,
        (unsigned long long)Info->Revision);
    if ( Count <= 0 || (size_t)Count >= sizeof(EntityTag) ) {
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u,
            "session_result_unavailable",
            "The session result could not be created", NULL);
    }
    return MdoApiReplySuccessTakeEntityTag(Context, 200u, Data, EntityTag);
}

static bool MdoApiSessionLoadFailure(MdoApiContext* Context,
    const xwork_error* Error)
{
    bool Reply=false;if(MdoApiReplyAgentFailure(Context,Error,&Reply))return Reply;
    const xerror* Cause = xrtGetError();
    xerrkind Kind = Cause != NULL ? xrtErrorKind(Cause) : XERR_NONE;
    xrtClearError();
    if ( Error != NULL && Error->eCode == XWORK_ERROR_INVALID_ARGUMENT )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    if ( Kind == XERR_NOT_FOUND )
        return MdoApiReplyError(Context, 404u, "session_not_found",
            "The requested session does not exist", NULL);
    return MdoApiReplyError(Context, 500u, "session_read_failed",
        "The session metadata could not be read", NULL);
}

static bool MdoApiSessionMutationFailure(MdoApiContext* Context,
    const char* Project, const char* SessionId, uint64 ExpectedRevision,
    const xwork_error* Error)
{
    MdoSession* Fresh;
    MdoSessionInfo Info;
    xwork_error LoadError;
    bool Stale = false;

    memset(&LoadError, 0, sizeof(LoadError));
    xrtClearError();
    Fresh = MdoSessionLoad(Project, SessionId, &LoadError);
    if ( Fresh != NULL ) {
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        Stale = MdoSessionGetInfo(Fresh, &Info) &&
            Info.Revision != ExpectedRevision;
        MdoSessionRelease(Fresh);
    }
    xrtClearError();
    if ( Stale )
        return MdoApiReplyError(Context, 412u, "revision_conflict",
            "The session changed; reload it before updating", NULL);
    if (Error && Error->eCode == XWORK_ERROR_CONTEXT && !strcmp(Error->sMessage, MDO_SESSION_MEMBER_HISTORY_ERROR))
        return MdoApiReplyError(Context, 409u, "session_member_history", MDO_SESSION_MEMBER_HISTORY_ERROR, NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_INVALID_ARGUMENT )
        return MdoApiReplyError(Context, 422u, "session_update_invalid",
            "The session update is invalid", NULL);
    if ( Error != NULL &&
         (Error->eCode == XWORK_ERROR_CONTEXT ||
          Error->eCode == XWORK_ERROR_POLICY ||
          Error->eCode == XWORK_ERROR_LIMIT) )
        return MdoApiReplyError(Context, 409u, "session_state_conflict",
            "The session state does not allow this update", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_OUT_OF_MEMORY )
        return MdoApiReplyError(Context, 503u, "session_service_unavailable",
            "The session service could not complete this update", NULL);
    if ( Error != NULL && Error->eCode == XWORK_ERROR_IO )
        return MdoApiReplyError(Context, 500u,
            "session_persistence_failed",
            "The session update could not be persisted", NULL);
    return MdoApiReplyError(Context, 500u, "session_update_failed",
        "The session could not be updated", NULL);
}

static bool MdoApiSessionProfileUpdate(MdoApiContext* Context, bool PermissionOnly)
{
    char Agent[MDO_SESSION_IDENTITY_CAPACITY] = { 0 };
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char Model[MDO_SESSION_IDENTITY_CAPACITY] = { 0 };
    char Reasoning[MDO_SESSION_REASONING_CAPACITY] = { 0 };
    char Permission[MDO_SESSION_REASONING_CAPACITY] = { 0 };
    MdoApiSessionPreconditionStatus Precondition;
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    MdoSession* Session;
    MdoSessionInfo Info;
    xwork_error Error;
    uint64 ExpectedRevision = 0u;
    size_t Present = 0u;
    bool MatchesSession = false;
    bool Valid;

    if ( !MdoApiSessionPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    Precondition = MdoApiSessionExpectedRevision(Context, SessionId,
        &ExpectedRevision, &MatchesSession);
    if ( Precondition == MDO_API_SESSION_PRECONDITION_MISSING )
        return MdoApiReplyError(Context, 428u, "precondition_required",
            "If-Match must contain the current session ETag", NULL);
    if ( Precondition != MDO_API_SESSION_PRECONDITION_OK )
        return MdoApiReplyError(Context, 400u, "invalid_precondition",
            "If-Match must use the form \"mdo-session-ID-N\"", NULL);
    BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if ( BodyStatus != MDO_API_BODY_OK )
        return MdoApiReplyBodyError(Context, BodyStatus);
    Valid = xrtValueType(Body.Value) == XVALUE_OBJECT &&
        (PermissionOnly || (MdoApiSessionString(Body.Value, "agent_id", Agent,
            sizeof(Agent), false, &Present) && MdoApiSessionString(Body.Value, "model_id", Model,
            sizeof(Model), true, &Present) &&
        MdoApiSessionText(Body.Value, "reasoning_effort", Reasoning,
            sizeof(Reasoning), true, true, &Present))) &&
        MdoApiSessionString(Body.Value, "permission_profile", Permission,
            sizeof(Permission), true, &Present) &&
        Present == xrtValueCount(Body.Value);
    MdoApiJsonBodyUnit(&Body);
    if ( !Valid )
        return MdoApiReplyError(Context, 422u, "session_profile_invalid",
            "The session profile document is invalid", NULL);
    memset(&Error, 0, sizeof(Error));
    xrtClearError();
    Session = MdoSessionLoad(Project, SessionId, &Error);
    if ( Session == NULL ) return MdoApiSessionLoadFailure(Context, &Error);
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable",
            "The session metadata is unavailable", NULL);
    }
    if ( !MatchesSession || Info.Revision != ExpectedRevision ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 412u, "revision_conflict",
            "The session changed; reload it before updating", NULL);
    }
    if ( !PermissionOnly && (!Agent[0] || strcmp(Info.AgentId, Agent) == 0) && strcmp(Info.ModelId, Model) == 0 &&
         strcmp(Info.ReasoningEffort, Reasoning) == 0 &&
         strcmp(Info.PermissionProfile, Permission) == 0 ) {
        MdoSessionRelease(Session);
        return MdoApiSessionReply(Context, 200u, &Info);
    }
    if ( !(PermissionOnly ? MdoSessionSetPermission(Session, Permission, &Error) :
            MdoSessionSetAgentProfile(Session, Agent[0] ? Agent : NULL, Model, Reasoning, Permission, NULL, &Error)) ) {
        MdoSessionRelease(Session);
        if ( Error.eCode == XWORK_ERROR_MODEL )
            return MdoApiReplyModelProfileFailure(Context, &Error.tModelError,
                "session_service_unavailable");
        if ( Error.eCode == XWORK_ERROR_INVALID_ARGUMENT )
            return MdoApiReplyError(Context, 422u,
                "session_profile_invalid",
                "The requested session profile is invalid", NULL);
        return MdoApiSessionMutationFailure(Context, Project, SessionId,
            ExpectedRevision, &Error);
    }
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    Valid = MdoSessionGetInfo(Session, &Info);
    MdoSessionRelease(Session);
    if ( !Valid )
        return MdoApiReplyError(Context, 500u, "session_result_unavailable",
            "The session was updated but its metadata is unavailable", NULL);
    return MdoApiSessionReply(Context, 200u, &Info);
}

bool MdoApiSessionProfileRoute(MdoApiContext* Context)
{
    return MdoApiSessionProfileUpdate(Context, false);
}
bool MdoApiSessionPermissionRoute(MdoApiContext* Context)
{
    return MdoApiSessionProfileUpdate(Context, true);
}

static bool MdoProductCreateSession(const xvalue* Doc, MdoSessionInfo* Info, bool* Replayed,
    MdoOperationFailure* Failure)
{
    MdoSessionCreateOptions Options;
    char Project[MDO_PROJECT_ID_CAPACITY] = { 0 };
    char Title[MDO_SESSION_TITLE_CAPACITY] = { 0 };
    char Agent[MDO_SESSION_IDENTITY_CAPACITY] = { 0 };
    char Model[MDO_SESSION_IDENTITY_CAPACITY] = { 0 };
    char Protocol[40] = { 0 };
    char Reasoning[MDO_SESSION_REASONING_CAPACITY] = { 0 };
    char Permission[MDO_SESSION_REASONING_CAPACITY] = { 0 };
    char Workspace[MDO_SESSION_WORKSPACE_CAPACITY] = { 0 };
    char ClientSessionId[MDO_SESSION_ID_CAPACITY] = { 0 };
    size_t Present = 0u;
    bool Valid;
    MdoSessionCreateOptionsInit(&Options);
    const xvalue* AutoTitle=xrtValueObjectGet(Doc,XRT_STR_LITERAL("auto_title"));
    bool AutoTitleValid=!AutoTitle || xrtValueGetBool(AutoTitle,&Options.AutoTitle);
    if(AutoTitle)Present++;
    Valid = AutoTitleValid && xrtValueType(Doc) == XVALUE_OBJECT &&
        MdoApiSessionString(Doc, "project_id", Project,
            sizeof(Project), true, &Present) &&
        MdoApiSessionString(Doc, "title", Title,
            sizeof(Title), false, &Present) &&
        MdoApiSessionString(Doc, "agent_id", Agent,
            sizeof(Agent), false, &Present) &&
        MdoApiSessionString(Doc, "model_id", Model,
            sizeof(Model), false, &Present) &&
        MdoApiSessionString(Doc, "protocol", Protocol,
            sizeof(Protocol), false, &Present) &&
        MdoApiSessionText(Doc, "reasoning_effort", Reasoning,
            sizeof(Reasoning), false, true, &Present) &&
        MdoApiSessionString(Doc, "permission_profile", Permission,
            sizeof(Permission), false, &Present) &&
        MdoApiSessionString(Doc, "workspace_root", Workspace,
            sizeof(Workspace), false, &Present) &&
        MdoApiSessionString(Doc, "client_session_id",
            ClientSessionId, sizeof(ClientSessionId), false, &Present) &&
        MdoApiSessionUnsigned(Doc, "max_output_tokens",
            &Options.Agent.MaxOutputTokens, &Present) &&
        Present == xrtValueCount(Doc) &&
        MdoApiSessionProtocol(Protocol, &Options.Agent.Protocol) &&
        (ClientSessionId[0] == '\0' ||
         MdoApiClientSessionIdValid(ClientSessionId));
    if (!Valid) return MdoOperationFail(Failure, 422u, "session_create_invalid",
        "The session create document is invalid");
    Options.ProjectId = Project;
    Options.Title = Title[0] != '\0' ? Title : NULL;
    Options.Agent.AgentId = Agent[0] != '\0' ? Agent : NULL;
    Options.Agent.ModelId = Model[0] != '\0' ? Model : NULL;
    Options.Agent.ReasoningEffort = Reasoning[0] != '\0' ? Reasoning : NULL;
    Options.Agent.PermissionProfile = Permission[0] != '\0' ?
        Permission : NULL;
    Options.Agent.WorkspaceRoot = Workspace[0] != '\0' ? Workspace : NULL;
    Options.RequestedId = ClientSessionId[0] != '\0' ?
        ClientSessionId : NULL;
    return MdoResolveSession(&Options, Info, Replayed, Failure);
}

bool MdoApiSessionCreateRoute(MdoApiContext* Context)
{
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if (BodyStatus != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, BodyStatus);
    MdoSessionInfo Info;
    bool Replayed = false;
    MdoOperationFailure Failure = {0};
    bool Resolved = MdoProductCreateSession(Body.Value, &Info, &Replayed, &Failure);
    MdoApiJsonBodyUnit(&Body);
    if (Context->ApplicationResponse)
        Context->ApplicationResponse->MayHaveCompleted = Failure.MayHaveExecuted;
    if (!Resolved) return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    return MdoApiSessionReply(Context, Replayed ? 200u : 201u, &Info);
}

static bool MdoApiSessionPatch(MdoApiContext* Context, MdoSession* Session,
    xwork_error* Error, bool* Attempted)
{
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    const xvalue* TitleValue;
    const xvalue* PinnedValue;
    const xvalue* ArchivedValue;
    MdoApiSessionPatchKind Kind = MDO_API_SESSION_PATCH_NONE;
    char Title[MDO_SESSION_TITLE_CAPACITY];
    bool BooleanValue = false;
    xstrview Text;
    bool Valid = false;
    bool Ok;

    *Attempted = false;
    BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if ( BodyStatus != MDO_API_BODY_OK )
        return MdoApiReplyBodyError(Context, BodyStatus);
    TitleValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("title")) : NULL;
    PinnedValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("pinned")) : NULL;
    ArchivedValue = xrtValueType(Body.Value) == XVALUE_OBJECT ?
        xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("archived")) : NULL;
    if ( xrtValueType(Body.Value) == XVALUE_OBJECT &&
         xrtValueCount(Body.Value) == 1u && TitleValue != NULL &&
         xrtValueType(TitleValue) == XVALUE_STRING &&
         xrtValueGetString(TitleValue, &Text) &&
         Text.Size < sizeof(Title) &&
         memchr(Text.Data, 0, Text.Size) == NULL &&
         xrtUtf8Valid(Text, NULL) ) {
        if ( Text.Size != 0u ) memcpy(Title, Text.Data, Text.Size);
        Title[Text.Size] = '\0';
        Kind = MDO_API_SESSION_PATCH_TITLE;
        Valid = true;
    } else if ( xrtValueType(Body.Value) == XVALUE_OBJECT &&
                xrtValueCount(Body.Value) == 1u && PinnedValue != NULL &&
                xrtValueType(PinnedValue) == XVALUE_BOOL &&
                xrtValueGetBool(PinnedValue, &BooleanValue) ) {
        Kind = MDO_API_SESSION_PATCH_PINNED;
        Valid = true;
    } else if ( xrtValueType(Body.Value) == XVALUE_OBJECT &&
                xrtValueCount(Body.Value) == 1u && ArchivedValue != NULL &&
                xrtValueType(ArchivedValue) == XVALUE_BOOL &&
                xrtValueGetBool(ArchivedValue, &BooleanValue) ) {
        Kind = MDO_API_SESSION_PATCH_ARCHIVED;
        Valid = true;
    }
    MdoApiJsonBodyUnit(&Body);
    if ( !Valid )
        return MdoApiReplyError(Context, 422u, "session_patch_invalid",
            "PATCH must contain exactly one valid title, pinned, or archived field",
            NULL);
    *Attempted = true;
    if ( Kind == MDO_API_SESSION_PATCH_TITLE )
        Ok = MdoSessionRename(Session, Title, Error);
    else if ( Kind == MDO_API_SESSION_PATCH_PINNED )
        Ok = MdoSessionSetPinned(Session, BooleanValue, Error);
    else Ok = MdoSessionSetArchived(Session, BooleanValue, Error);
    return Ok;
}

static bool MdoApiSessionMutate(MdoApiContext* Context, bool Restore)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    MdoApiSessionPreconditionStatus Precondition;
    MdoSession* Session;
    MdoSessionInfo Info;
    xwork_error Error;
    uint64 ExpectedRevision = 0u;
    bool MatchesSession = false;
    bool Attempted = true;
    bool Ok;

    if ( !MdoApiSessionPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    Precondition = MdoApiSessionExpectedRevision(Context, SessionId,
        &ExpectedRevision, &MatchesSession);
    if ( Precondition == MDO_API_SESSION_PRECONDITION_MISSING )
        return MdoApiReplyError(Context, 428u, "precondition_required",
            "If-Match must contain the current session ETag", NULL);
    if ( Precondition != MDO_API_SESSION_PRECONDITION_OK )
        return MdoApiReplyError(Context, 400u, "invalid_precondition",
            "If-Match must use the form \"mdo-session-ID-N\"", NULL);
    if ( (Restore || Context->Request->head->MethodCode ==
            XHTTP_METHOD_DELETE) && !MdoApiSessionNoBody(Context) ) {
        return MdoApiReplyError(Context, 400u, "body_not_allowed",
            "This session operation does not accept a body", NULL);
    }
    memset(&Error, 0, sizeof(Error));
    xrtClearError();
    Session = MdoSessionLoad(Project, SessionId, &Error);
    if ( Session == NULL ) return MdoApiSessionLoadFailure(Context, &Error);
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable",
            "The session metadata is unavailable", NULL);
    }
    if ( !MatchesSession || Info.Revision != ExpectedRevision ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 412u, "revision_conflict",
            "The session changed; reload it before updating", NULL);
    }
    memset(&Error, 0, sizeof(Error));
    if ( Restore ) Ok = MdoSessionRestore(Session, &Error);
    else if ( Context->Request->head->MethodCode == XHTTP_METHOD_DELETE )
        Ok = MdoSessionMoveToTrash(Session, &Error);
    else Ok = MdoApiSessionPatch(Context, Session, &Error, &Attempted);
    if ( !Attempted ) {
        MdoSessionRelease(Session);
        return Ok;
    }
    if ( !Ok ) {
        MdoSessionRelease(Session);
        return MdoApiSessionMutationFailure(Context, Project, SessionId,
            ExpectedRevision, &Error);
    }
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable",
            "The session was updated but its metadata is unavailable", NULL);
    }
    MdoSessionRelease(Session);
    return MdoApiSessionReply(Context, 200u, &Info);
}

bool MdoApiSessionPurgeRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], SessionId[MDO_SESSION_ID_CAPACITY];
    MdoApiSessionPreconditionStatus Precondition;
    MdoProjectLease* Owner;
    MdoProjectReferenceGuard* References;
    MdoHomePurgeTarget Targets[2];
    MdoSessionInfo Info;
    MdoHomeSnapshot Home;
    xwork_error Error;
    xvalue* Data;
    uint64 ExpectedRevision = 0u;
    size_t i, Count;
    bool MatchesSession = false, Committed = false, Ok;
    if ( !MdoApiSessionPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path", "The project or session ID is invalid", NULL);
    Precondition = MdoApiSessionExpectedRevision(Context, SessionId, &ExpectedRevision, &MatchesSession);
    if ( Precondition == MDO_API_SESSION_PRECONDITION_MISSING )
        return MdoApiReplyError(Context, 428u, "precondition_required", "If-Match must contain the current session ETag", NULL);
    if ( Precondition != MDO_API_SESSION_PRECONDITION_OK )
        return MdoApiReplyError(Context, 400u, "invalid_precondition", "If-Match must use the form \"mdo-session-ID-N\"", NULL);
    if ( !MdoApiSessionNoBody(Context) )
        return MdoApiReplyError(Context, 400u, "body_not_allowed", "This session operation does not accept a body", NULL);
    if ( !MatchesSession )
        return MdoApiReplyError(Context, 412u, "revision_conflict", "The session changed; reload it before deleting", NULL);
    xrtClearError();
    Owner = MdoProjectLeaseAcquire(Project, MDO_PROJECT_LEASE_EXCLUSIVE, &Error);
    if ( Owner == NULL )
        return MdoApiReplyError(Context, Error.eCode == XWORK_ERROR_CONTEXT ? 409u : 503u,
            "session_purge_busy", "Wait for project runs and data operations to finish before deleting", NULL);
    References = MdoApiSessionReferencesBegin(Project, SessionId, Owner, &Error);
    if ( References == NULL ) {
        MdoProjectLeaseRelease(Owner);
        return MdoApiReplyError(Context, 503u, "session_purge_unavailable", "The session references could not be checked", NULL);
    }
    Count = MdoApiProjectReferencesCount(References);
    Ok = Count <= 2u;
    for ( i = 0u; Ok && i < Count; ++i ) Ok = MdoApiProjectReferencesAt(References, i, &Targets[i]);
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( Ok ) Ok = MdoSessionsPurge(Project, SessionId, ExpectedRevision, Owner,
        Targets, Count, &Info, &Committed, &Error);
    MdoApiProjectReferencesFree(References);
    MdoProjectLeaseRelease(Owner);
    if ( !Committed ) {
        if ( Info.Revision != 0u && Info.Revision != ExpectedRevision )
            return MdoApiReplyError(Context, 412u, "revision_conflict", "The session changed; reload it before deleting", NULL);
        if ( Info.Revision == 0u ) return MdoApiSessionLoadFailure(Context, &Error);
        if ( Error.eCode == XWORK_ERROR_CONTEXT )
            return MdoApiReplyError(Context, 409u, "session_purge_requires_trash", "Only idle sessions in the recycle bin can be permanently deleted", NULL);
        return MdoApiReplyError(Context, 503u, "session_purge_unavailable", "The session could not be permanently deleted", NULL);
    }
    memset(&Home, 0, sizeof(Home)); Home.Size = sizeof(Home);
    Data = xrtValueObject();
    if ( Data == NULL || !MdoApiValueSetString(Data, "project_id", Project) ||
         !MdoApiValueSetString(Data, "id", SessionId) || !MdoApiValueSetBool(Data, "deleted", true) ||
         !MdoApiValueSetBool(Data, "restart_required", !Ok || !MdoHomeGetSnapshot(&Home) || Home.RestartRequired) ) {
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable", "Deletion committed but its reply is unavailable; reload the list", NULL);
    }
    xrtClearError();
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

/* A history precondition ignores unrelated title/profile metadata, but fences
 * both appended events and replaced journals, even if sequences are reused. */
static bool MdoApiSessionHistoryToken(MdoSession* Session,
    const MdoSessionInfo* Info, char Token[65], uint64* Last, xwork_error* Error)
{
    if ( !MdoSessionLastSequence(Session, Last, Error) ) return false;
    MdoSessionEventSnapshot* Events = MdoSessionEventReplay(
        Info->ProjectId, Info->Id, 0, 1, Error);
    if ( Events == NULL ) return false;
    char Text[192];
    snprintf(Text, sizeof(Text), "history-v1/%s/%llu/%llu/%lld",
        MdoSessionEventSnapshotEpoch(Events),
        (unsigned long long)MdoSessionEventSnapshotLatestId(Events),
        (unsigned long long)*Last, (long long)Info->CreatedAt);
    unsigned char Hash[32];
    bool Ok = xrtSha256(Text, strlen(Text), Hash);
    MdoSessionEventSnapshotRelease(Events);
    if ( Ok )
        for ( size_t Index = 0; Index < 32; ++Index )
            snprintf(Token + Index * 2, 3, "%02x", Hash[Index]);
    return Ok;
}
static bool MdoApiHistoryTokenValid(const char* Token)
{
    return strlen(Token) == 64 && strspn(Token, "0123456789abcdef") == 64;
}
bool MdoApiSessionHistoryRoute(MdoApiContext* Context)
{
    MdoSessionInfo Info;
    MdoSession* Session;
    xwork_error Error;
    xvalue* Data;
    uint64 ExpectedRevision;
    uint64 LastSequence = 0u;
    char HistoryToken[65];
    bool ReplyResult;

    xstrview Query = Context->Target.Query;
    bool ForFork = Query.Size == 6u && !memcmp(Query.Data, "fork=1", 6u);
    uint64 ForkLimit = UINT64_MAX;
    Session = MdoApiSessionOpenSource(Context, false, &Info,
        &ExpectedRevision, &ReplyResult, ForFork ? &ForkLimit : NULL);
    if ( Session == NULL ) return ReplyResult;
    memset(&Error, 0, sizeof(Error));
    if ( ForkLimit != UINT64_MAX ) LastSequence = ForkLimit;
    else if ( !MdoApiSessionHistoryToken(Session,&Info,HistoryToken,&LastSequence,&Error) ) {
        MdoSessionRelease(Session);
        return MdoApiSessionActiveFailure(Context, &Error);
    }
    Data = xrtValueObject();
    if ( Data == NULL ||
         !MdoApiValueSetString(Data, "project_id", Info.ProjectId) ||
         !MdoApiValueSetString(Data, "session_id", Info.Id) ||
         !MdoApiValueSetUInt(Data, "revision", Info.Revision) ||
         !MdoApiValueSetUInt(Data, "last_sequence", LastSequence) ||
         (ForkLimit == UINT64_MAX ? !MdoApiValueSetString(Data,"history_token",HistoryToken)
                                  : !MdoApiValueSetBool(Data,"fork_only",true)) ) {
        xrtValueRelease(Data);
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u,
            "session_history_unavailable",
            "The session history boundary could not be read", NULL);
    }
    MdoSessionRelease(Session);
    return MdoApiSessionReplyData(Context, Data, &Info);
}

bool MdoApiSessionExportRoute(MdoApiContext* Context)
{
    MdoApiSessionCaptureGuard Guard;
    MdoSessionInfo Info;
    MdoSession* Session;
    xwork_error Error;
    str Document;
    char EntityTag[96];
    char Disposition[128];
    size_t DocumentSize = 0u;
    int EntityTagSize;
    int DispositionSize;
    uint64 ExpectedRevision;
    bool ReplyResult;
    bool Result;

    if (MdoApiSessionExternalCaptureFailure(Context,&ReplyResult)) return ReplyResult;
    Session = MdoApiSessionOpenActive(Context, false, &Info,
        &ExpectedRevision, &ReplyResult);
    if ( Session == NULL ) return ReplyResult;
    if ( !MdoApiSessionCaptureAcquire(&Guard) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 409u, "session_capture_busy",
            "Session data is changing; retry the export", NULL);
    }
    memset(&Error, 0, sizeof(Error));
    Document = MdoSessionExportJson(Session, &DocumentSize, &Error);
    MdoApiSessionCaptureRelease(&Guard);
    MdoSessionRelease(Session);
    if ( Document == NULL ) return MdoApiSessionActiveFailure(Context, &Error);
    EntityTagSize = snprintf(EntityTag, sizeof(EntityTag),
        "\"mdo-session-%s-%llu\"", Info.Id,
        (unsigned long long)Info.Revision);
    DispositionSize = snprintf(Disposition, sizeof(Disposition),
        "attachment; filename=\"mdo-session-%s.json\"", Info.Id);
    if ( EntityTagSize <= 0 || (size_t)EntityTagSize >= sizeof(EntityTag) ||
         DispositionSize <= 0 ||
         (size_t)DispositionSize >= sizeof(Disposition) ||
         DocumentSize > MDO_API_DOWNLOAD_MAX_BYTES ) {
        xrtFree(Document);
        return MdoApiReplyError(Context, 500u,
            "session_export_unavailable",
            "The session export exceeds the bounded download limit", NULL);
    }
    Result = MdoApiReplyDownload(Context, Document, DocumentSize,
        Disposition, EntityTag);
    xrtFree(Document);
    return Result;
}

bool MdoApiSessionBackupRoute(MdoApiContext* Context)
{
    MdoSessionInfo Info;
    MdoSession* Session;
    uint64 ExpectedRevision;
    bool ReplyResult;
    if ( !MdoApiSessionNoBody(Context) ) return MdoApiReplyError(Context, 400u,
        "body_not_allowed", "Session backup does not accept a request body", NULL);
    if (MdoApiSessionExternalCaptureFailure(Context,&ReplyResult)) return ReplyResult;
    Session = MdoApiSessionOpenActive(Context, false, &Info, &ExpectedRevision, &ReplyResult);
    return Session != NULL ? MdoApiSessionBackupStart(Context, Session) : ReplyResult;
}

/* Keep response construction outside the cache mutex. Publish a completed
 * result before sending its HTTP acknowledgement. */
static bool MdoApiSessionMessageObsolete(MdoApiContext*, uint64, uint64);
#include "message_edit.inc.c"

/* Reject an already-removed source without opening an Agent and recreating
 * its checkpoint journal. This is only a cheap read check: the mutation keeps
 * its authoritative event/sequence validation under the session locks. Errors
 * and stale metadata fall through to the normal route and its status codes. */
static bool MdoApiSessionMessageObsolete(MdoApiContext* Context,
    uint64 ThroughSequence, uint64 SourceEventId)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Id[MDO_SESSION_ID_CAPACITY];
    uint64 Revision = 0; bool Matches = false; xwork_error Error;
    if (!MdoApiSessionPath(Context, Project, Id) ||
        MdoApiSessionExpectedRevision(Context, Id, &Revision, &Matches) !=
            MDO_API_SESSION_PRECONDITION_OK || !Matches) return false;
    MdoSession* Session = MdoSessionLoad(Project, Id, &Error);
    MdoSessionInfo Info = {0}; Info.Size = sizeof(Info);
    bool Current = Session && MdoSessionGetInfo(Session, &Info) &&
        Info.Revision == Revision && Info.Status == MDO_SESSION_ACTIVE;
    MdoSessionRelease(Session);
    if (!Current) return false;
    MdoSessionEventSnapshot* Events = MdoSessionEventReplay(Project, Id,
        SourceEventId - 1u, 1u, &Error);
    if (!Events) return false;
    MdoSessionEventInfo Event = {0}; Event.Size = sizeof(Event);
    bool Found = MdoSessionEventSnapshotAt(Events, 0u, &Event) &&
        Event.EventId == SourceEventId && Event.Kind == XWORK_EVENT_AGENT_START &&
        Event.AgentDepth == 0u && Event.UserMessageSequence == ThroughSequence + 1u;
    MdoSessionEventSnapshotRelease(Events);
    return !Found;
}

static bool MdoApiSessionLedgerMutation(MdoApiContext* Context,
    bool Clear)
{
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    MdoSessionInfo Info;
    MdoSession* Session;
    xwork_error Error;
    uint64 ExpectedRevision;
    uint64 ThroughSequence = 0u;
    uint64 SourceEventId = 0u;
    size_t Present = 0u;
    bool ReplyResult;
    bool Ok;
    char EditId[33] = { 0 };
    char HistoryToken[65] = { 0 };

    if ( !Clear ) {
        BodyStatus = MdoApiJsonBodyReadBounded(Context, &Body,
            MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES);
        if ( BodyStatus != MDO_API_BODY_OK ) {
            return MdoApiReplyBodyError(Context, BodyStatus);
        }
        const xvalue* Replacement = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("replacement"));
        Ok = xrtValueType(Body.Value) == XVALUE_OBJECT &&
            MdoApiSessionUInt64(Body.Value, "through_sequence",
                &ThroughSequence, &Present) && Present == 1u &&
            MdoApiSessionUInt64(Body.Value, "source_event_id",
                &SourceEventId, &Present) &&
            (Present == 1u || (Present == 2u && SourceEventId != 0u &&
                ThroughSequence != UINT64_MAX)) &&
            MdoApiSessionString(Body.Value, "client_edit_id", EditId,
                sizeof(EditId), false, &Present) &&
            (EditId[0] == '\0' || (SourceEventId != 0u &&
                MdoApiClientSessionIdValid(EditId))) &&
            MdoApiSessionString(Body.Value,"history_token",HistoryToken,sizeof(HistoryToken),false,&Present) &&
            (!HistoryToken[0]||(EditId[0]&&MdoApiHistoryTokenValid(HistoryToken))) &&
            Present + (Replacement ? 1u : 0u) == xrtValueCount(Body.Value) &&
            (!Replacement || (EditId[0] && HistoryToken[0] && xrtValueType(Replacement) == XVALUE_OBJECT));
        if ( !Ok ) {
            MdoApiJsonBodyUnit(&Body);
            return MdoApiReplyError(Context, 422u,
                "session_truncate_invalid",
                "Truncate requires through_sequence, an optional positive source_event_id, and an optional client_edit_id for guarded edits",
                NULL);
        }
        if ( EditId[0] != '\0' ) {
            bool Result = MdoApiSessionEditOnce(Context, ThroughSequence,
                SourceEventId, EditId, HistoryToken, Replacement);
            MdoApiJsonBodyUnit(&Body); return Result;
        }
        MdoApiJsonBodyUnit(&Body);
    }
    if (!Clear && SourceEventId &&
        MdoApiSessionMessageObsolete(Context, ThroughSequence, SourceEventId))
        return MdoApiReplyError(Context, 409u, "session_message_changed",
            "The original message changed; refresh before editing or retrying", NULL);
    Session = MdoApiSessionOpenActive(Context, true, &Info,
        &ExpectedRevision, &ReplyResult);
    if ( Session == NULL ) return ReplyResult;
    if ( Clear && !MdoApiSessionNoBody(Context) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 400u, "body_not_allowed",
            "This session operation does not accept a body", NULL);
    }
    memset(&Error, 0, sizeof(Error));
    if ( !Clear && SourceEventId != 0u ) {
        MdoSessionMessageMutationResult Mutation = MdoSessionTruncateMessage(
            Session, ThroughSequence, SourceEventId, &Error);
        if ( Mutation == MDO_SESSION_MESSAGE_CHANGED ) {
            MdoSessionRelease(Session);
            return MdoApiReplyError(Context, 409u, "session_message_changed",
                "The original message changed; refresh before editing or retrying",
                NULL);
        }
        Ok = Mutation == MDO_SESSION_MESSAGE_OK;
    } else Ok = Clear ? MdoSessionClear(Session, &Error) :
        MdoSessionTruncateAfter(Session, ThroughSequence, &Error);
    if ( !Ok ) {
        MdoSessionRelease(Session);
        return MdoApiSessionMutationFailure(Context, Info.ProjectId,
            Info.Id, ExpectedRevision, &Error);
    }
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u,
            "session_result_unavailable",
            "The session was updated but its metadata is unavailable", NULL);
    }
    MdoSessionRelease(Session);
    return MdoApiSessionReply(Context, 200u, &Info);
}

bool MdoApiSessionClearRoute(MdoApiContext* Context)
{
    return MdoApiSessionLedgerMutation(Context, true);
}

bool MdoApiSessionTruncateRoute(MdoApiContext* Context)
{
    return MdoApiSessionLedgerMutation(Context, false);
}

bool MdoApiSessionForkRoute(MdoApiContext* Context)
{
    MdoApiJsonBody Body;
    MdoApiBodyStatus BodyStatus;
    MdoSessionForkOptions Options;
    MdoSessionInfo SourceInfo;
    MdoSessionInfo ForkInfo;
    MdoSession* Source;
    MdoSession* Fork;
    xwork_error Error;
    char Title[MDO_SESSION_TITLE_CAPACITY] = { 0 };
    char ClientSessionId[MDO_SESSION_ID_CAPACITY] = { 0 };
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char Directory[MDO_SESSION_PATH_CAPACITY];
    MdoApiSessionPreconditionStatus Precondition;
    uint64 ExpectedRevision;
    size_t Present = 0u;
    bool ReplyResult;
    bool Valid;
    bool MatchesSession = false;
    bool Locked = false;
    bool Exists = false;
    bool Replayed = false;

    if ( !MdoApiSessionPath(Context, Project, SessionId) )
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    Precondition = MdoApiSessionExpectedRevision(Context, SessionId,
        &ExpectedRevision, &MatchesSession);
    if ( Precondition == MDO_API_SESSION_PRECONDITION_MISSING )
        return MdoApiReplyError(Context, 428u, "precondition_required",
            "If-Match must contain the current session ETag", NULL);
    if ( Precondition != MDO_API_SESSION_PRECONDITION_OK )
        return MdoApiReplyError(Context, 400u, "invalid_precondition",
            "If-Match must use the form \"mdo-session-ID-N\"", NULL);
    if ( !MatchesSession )
        return MdoApiReplyError(Context, 412u, "revision_conflict",
            "The precondition belongs to another session", NULL);
    BodyStatus = MdoApiJsonBodyRead(Context, &Body);
    if ( BodyStatus != MDO_API_BODY_OK )
        return MdoApiReplyBodyError(Context, BodyStatus);
    MdoSessionForkOptionsInit(&Options);
    Valid = xrtValueType(Body.Value) == XVALUE_OBJECT &&
        MdoApiSessionString(Body.Value, "title", Title,
            sizeof(Title), false, &Present) &&
        MdoApiSessionUInt64(Body.Value, "through_sequence",
            &Options.ThroughSequence, &Present) &&
        MdoApiSessionString(Body.Value, "client_session_id",
            ClientSessionId, sizeof(ClientSessionId), false, &Present) &&
        Present == xrtValueCount(Body.Value) &&
        (ClientSessionId[0] == '\0' ||
         (MdoApiClientSessionIdValid(ClientSessionId) &&
          Options.ThroughSequence != UINT64_MAX));
    MdoApiJsonBodyUnit(&Body);
    if ( !Valid ) {
        return MdoApiReplyError(Context, 422u, "session_fork_invalid",
            "Fork accepts title, through_sequence and an optional client_session_id", NULL);
    }
    Options.Title = Title[0] != '\0' ? Title : NULL;
    Options.RequestedId = ClientSessionId[0] != '\0' ? ClientSessionId : NULL;
    memset(&Error, 0, sizeof(Error));
    memset(&ForkInfo, 0, sizeof(ForkInfo)); ForkInfo.Size = sizeof(ForkInfo);
    /* Reserve the same namespace as ordinary client-created sessions. An
     * existing directory is never removed or reused, including incomplete
     * forks after a crash. A replay only reads the exact child; it need not
     * open a source that has since changed, started running or been archived. */
    if ( Options.RequestedId != NULL ) {
        int Written = snprintf(Directory, sizeof(Directory),
            "sessions/%s/%s", Project, ClientSessionId);
        if ( Written <= 0 || (size_t)Written >= sizeof(Directory) ||
             g_MdoApiSessionCreateLock == NULL ||
             !xrtMutexLock(g_MdoApiSessionCreateLock) )
            return MdoApiReplyError(Context, 503u,
                "session_service_unavailable", "The session create lock is unavailable", NULL);
        Locked = true;
        if ( !MdoHomeExternalStat(Directory, &Exists, NULL) ) {
            xrtMutexUnlock(g_MdoApiSessionCreateLock);
            return MdoApiReplyError(Context, 503u, "session_service_unavailable",
                "The requested fork could not be inspected", NULL);
        }
    }
    if ( Exists ) {
        Fork = MdoSessionLoad(Project, ClientSessionId, &Error);
        if ( Fork == NULL ) {
            xrtMutexUnlock(g_MdoApiSessionCreateLock);
            return MdoApiReplyError(Context, 409u, "session_fork_incomplete",
                "The requested fork directory needs inspection", NULL);
        }
        Replayed = MdoSessionGetInfo(Fork, &ForkInfo) &&
            strcmp(ForkInfo.Id, ClientSessionId) == 0 &&
            strcmp(ForkInfo.ProjectId, Project) == 0 &&
            strcmp(ForkInfo.ParentSessionId, SessionId) == 0 &&
            ForkInfo.ForkedThroughSequence == Options.ThroughSequence &&
            (Options.Title == NULL || strcmp(ForkInfo.Title, Options.Title) == 0);
        MdoSessionRelease(Fork);
        xrtMutexUnlock(g_MdoApiSessionCreateLock);
        if ( !Replayed )
            return MdoApiReplyError(Context, 409u, "session_fork_conflict",
                "The requested ID belongs to another fork", NULL);
        return MdoApiSessionReply(Context, 200u, &ForkInfo);
    }
    uint64 ForkLimit = UINT64_MAX;
    Source = MdoApiSessionOpenSource(Context, true, &SourceInfo,
        &ExpectedRevision, &ReplyResult, &ForkLimit);
    if ( Source == NULL ) {
        if ( Locked ) xrtMutexUnlock(g_MdoApiSessionCreateLock);
        return ReplyResult;
    }
    Fork = MdoSessionForkAtLimit(Source, &Options, ForkLimit, &Error);
    MdoSessionRelease(Source);
    if ( Locked ) xrtMutexUnlock(g_MdoApiSessionCreateLock);
    if ( Fork == NULL )
        return MdoApiSessionMutationFailure(Context, SourceInfo.ProjectId,
            SourceInfo.Id, ExpectedRevision, &Error);
    if ( !MdoSessionGetInfo(Fork, &ForkInfo) ) {
        MdoSessionRelease(Fork);
        return MdoApiReplyError(Context, 500u,
            "session_result_unavailable",
            "The fork was created but its metadata is unavailable", NULL);
    }
    MdoSessionRelease(Fork);
    return MdoApiSessionReply(Context, 201u, &ForkInfo);
}

bool MdoApiSessionRestoreRoute(MdoApiContext* Context)
{
    return MdoApiSessionMutate(Context, true);
}

bool MdoApiSessionRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    MdoSession* Session;
    MdoSessionInfo Info;
    xwork_error Error;

    if ( Context->Request->head->MethodCode == XHTTP_METHOD_PATCH ||
         Context->Request->head->MethodCode == XHTTP_METHOD_DELETE )
        return MdoApiSessionMutate(Context, false);
    if ( !MdoApiSessionPath(Context, Project, SessionId) ) {
        return MdoApiReplyError(Context, 400u, "invalid_session_path",
            "The project or session ID is invalid", NULL);
    }
    memset(&Error, 0, sizeof(Error));
    xrtClearError();
    Session = MdoSessionLoad(Project, SessionId, &Error);
    if ( Session == NULL ) return MdoApiSessionLoadFailure(Context, &Error);
    memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
    if ( !MdoSessionGetInfo(Session, &Info) ) {
        MdoSessionRelease(Session);
        return MdoApiReplyError(Context, 500u, "session_result_unavailable",
            "The session metadata is unavailable", NULL);
    }
    MdoSessionRelease(Session);
    return MdoApiSessionReply(Context, 200u, &Info);
}

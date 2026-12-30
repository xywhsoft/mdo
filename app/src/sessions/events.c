#include "../../include/mdo/time.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "internal.h"
#include "backup_internal.h"
#include "../../include/mdo/attachments.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/models.h"

#define MDO_SESSION_EVENT_SCHEMA 16u
#define MDO_SESSION_EVENT_RECORD_LIMIT MDO_SESSION_EVENT_MAX_BYTES
#define MDO_SESSION_EVENT_NORMAL_BYTES (96u * 1024u)

bool MdoSessionIsProcessReceipt(xwork_event_kind Kind, const char* ToolName)
{
    return Kind == XWORK_EVENT_TOOL_DONE && ToolName &&
        (!strcmp(ToolName, "exec") || !strcmp(ToolName, "status"));
}

#define MDO_SESSION_EVENT_TEXT_LIMIT (64u * 1024u)
#define MDO_SESSION_EVENT_METADATA_LIMIT 4096u
#define MDO_SESSION_EVENT_REPLAY_DEFAULT 100u
#define MDO_SESSION_EVENT_REPLAY_MAX 1000u

typedef struct MdoSessionEventOwned {
    MdoSessionEventInfo Info;
    char* Text;
    char* ToolName;
    char* ToolCallId;
    char* ArtifactPath;
    char* Model;
    char* ModelId;
} MdoSessionEventOwned;

struct MdoSessionEventSnapshot {
    xatomic32 Refs;
    MdoSessionEventOwned* Events;
    size_t Count;
    size_t Capacity;
    uint64 NextCursor;
    uint64 LatestId;
    bool HistoryLost;
    char Epoch[65];
    MdoSessionEventOwned ActionPrompt;
};

struct MdoSessionEventBridge {
    xatomic32 Refs;
    xmutex* Lock;
    xfile RuntimeLock;
    MdoProjectLease* ProjectLease;
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    char ModelId[MDO_SESSION_IDENTITY_CAPACITY];
    uint64 ContextWindowTokens;
    MdoSessionEventSource Source;
    MdoModelInputEstimate Estimate; /* only while writing under Bridge->Lock */
    const MdoRetryTrace* Retry; /* borrowed only during the locked append */
    char Path[MDO_SESSION_PATH_CAPACITY];
    uint64 NextEventId;
    xwork_event_fn UserEvent;
    void* UserEventData;
    void* UserOwnerData;
    xwork_agent_owner_release_fn UserOwnerRelease;
    bool UserOwnerRetained;
    bool Registered;
    uint64 PendingRunId;
    char PendingIds[4][33];
    size_t PendingCount;
    bool PendingEmptyPrompt;
    char PendingQueueItemId[33];
    uint64 GoalRunId;
    bool GoalContinuation;
    char GoalHostRunId[49];
    /* Serialized under Lock. Child and unrelated run events cannot change
     * the main summary phase; final classification survives journal replay. */
    bool MainCompacting;
    uint64 ObservedConditions, ObservedWindow, ObservedTools;
    bool HasObservation;
    uint64 MainCompactionRunId;
    struct MdoEventStream* Streams;
    size_t StreamBytes;
    bool WatermarkAttached;
    bool AppendRollbackPending;
    uint64 AppendRollbackSize;

};

struct MdoSessionEventTrimPlan {
    MdoSessionEventBridge* Bridge;
    char* Data;
    size_t Keep;
    uint64 NextEventId;
    uint64 RemovedFromEventId;
    bool Clear;
    bool Changed;
};

static void MdoEventsError(xwork_error* Error, xwork_error_code Code,
    const char* Message)
{
    if ( Error == NULL ) return;
    xworkErrorInit(Error);
    Error->eCode = Code;
    snprintf(Error->sMessage, sizeof(Error->sMessage), "%s",
        Message != NULL ? Message : "session event operation failed");
}

static void MdoEventsXrtError(xwork_error* Error, const char* Fallback)
{
    const xerror* Cause = xrtGetError();
    MdoEventsError(Error, XWORK_ERROR_IO,
        Cause != NULL && xrtErrorMessage(Cause) != NULL ?
        xrtErrorMessage(Cause) : Fallback);
}

static bool MdoEventsIdValid(const char* Text, size_t Capacity)
{
    size_t i;
    size_t Size;
    if ( Text == NULL || Text[0] == '\0' ) return false;
    Size = strlen(Text);
    if ( Size >= Capacity || (Size == 1u && Text[0] == '.') ||
         (Size == 2u && Text[0] == '.' && Text[1] == '.') ) return false;
    for ( i = 0u; i < Size; ++i ) {
        unsigned char Byte = (unsigned char)Text[i];
        if ( (Byte >= 'a' && Byte <= 'z') ||
             (Byte >= 'A' && Byte <= 'Z') ||
             (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
             (Byte == '.' && i != 0u) ) continue;
        return false;
    }
    return true;
}

static bool MdoEventsPath(char Output[MDO_SESSION_PATH_CAPACITY],
    const char* ProjectId, const char* SessionId)
{
    int Written = snprintf(Output, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/ui-events.jsonl", ProjectId, SessionId);
    return Written > 0 && (size_t)Written < MDO_SESSION_PATH_CAPACITY;
}

static bool MdoEventsRuntimeLockPath(char Output[MDO_SESSION_PATH_CAPACITY],
    const char* ProjectId, const char* SessionId)
{
    int Written = snprintf(Output, MDO_SESSION_PATH_CAPACITY,
        "sessions/%s/%s/.runtime.lock", ProjectId, SessionId);
    return Written > 0 && (size_t)Written < MDO_SESSION_PATH_CAPACITY;
}

static bool MdoEventsRead(const char* Path, char** Data, size_t* Size)
{
    xfile File = NULL;
    xfileinfo Info;
    char* Bytes = NULL;
    bool Ok = false;
    *Data = NULL;
    *Size = 0u;
    File = MdoHomeOpenRead(Path);
    if ( File == NULL || !xrtFileStat(File, &Info) ||
         (Info.Available & XFILE_INFO_SIZE) == 0u ||
         Info.Type != XFILE_TYPE_FILE ||
         Info.Size > SIZE_MAX - 1u ) goto done;
    Bytes = (char*)xrtMalloc((size_t)Info.Size + 1u);
    if ( Bytes == NULL ||
         (Info.Size != 0u && !xrtReadFull(File, Bytes,
            (size_t)Info.Size, NULL)) ) goto done;
    Bytes[Info.Size] = '\0';
    *Data = Bytes;
    *Size = (size_t)Info.Size;
    Bytes = NULL;
    Ok = true;
done:
    if ( File != NULL && !xrtClose(File) ) Ok = false;
    xrtFree(Bytes);
    if ( !Ok ) {
        xrtFree(*Data);
        *Data = NULL;
        *Size = 0u;
    }
    return Ok;
}

static bool MdoEventsObjectTake(xvalue* Object, const char* Key,
    xvalue* Value)
{
    bool Ok = Object != NULL && Value != NULL &&
        xrtValueObjectSetTake(Object, xrtStrView(Key), &Value);
    xrtValueRelease(Value);
    return Ok;
}

static bool MdoEventsObjectString(xvalue* Object, const char* Key,
    const char* Text, size_t Size)
{
    return MdoEventsObjectTake(Object, Key,
        xrtValueString(xrtStrViewN(Text != NULL ? Text : "", Size)));
}

static bool MdoEventsBoundedView(const char* Text, size_t Claimed,
    size_t Limit, xstrview* View, bool* Truncated)
{
    size_t Size;
    if ( Text == NULL ) {
        View->Data = "";
        View->Size = 0u;
        return true;
    }
    if ( Claimed != SIZE_MAX ) Size = Claimed;
    else {
        for ( Size = 0u; Size < Limit && Text[Size] != '\0'; ++Size ) {}
        if ( Size == Limit && Text[Size] != '\0' ) *Truncated = true;
    }
    if ( Size > Limit ) {
        Size = Limit;
        *Truncated = true;
        while ( Size != 0u &&
                (((unsigned char)Text[Size] & 0xc0u) == 0x80u) ) --Size;
    }
    View->Data = Text;
    View->Size = Size;
    return xrtUtf8Valid(*View, NULL);
}

static void MdoEventsCompactionPhase(MdoSessionEventBridge* Bridge,
    const xwork_event* Event)
{
    if ( Event->uAgentDepth != 0u ) return;
    const xllm_session_stats* Stats=&Event->tSessionStats;
    if (Stats->bFillExactValid && Stats->uContextWindowTokens) {
        Bridge->ObservedConditions=Stats->uRequestConditions;
        Bridge->ObservedWindow=Stats->uWindowGeneration;
        Bridge->ObservedTools=Stats->uToolTokens;
        Bridge->HasObservation=true;
    } else if (Event->eKind==XWORK_EVENT_COMPACTION_DONE) Bridge->HasObservation=false;
    if ( Event->eKind == XWORK_EVENT_COMPACTION_START ) {
        Bridge->MainCompacting = true;
        Bridge->MainCompactionRunId = Event->uRunId;
    } else if ( Event->eKind == XWORK_EVENT_AGENT_START ||
                (Bridge->MainCompactionRunId == Event->uRunId &&
                 (Event->eKind == XWORK_EVENT_COMPACTION_DONE ||
                  Event->eKind == XWORK_EVENT_COMPACTION_REJECTED ||
                  Event->eKind == XWORK_EVENT_ERROR ||
                  Event->eKind == XWORK_EVENT_AGENT_DONE)) ) {
        Bridge->MainCompacting = false;
        Bridge->MainCompactionRunId = 0u;
    }
}

/* Do not persist provider prose, replay keys, partial tool data or headers
 * other than a bounded receipt. Only public transport labels are accepted. */
static bool MdoEventsLabel(char* Out, size_t Capacity, xstrview Text)
{
    if (Text.Size>=Capacity) return false;
    for (size_t I=0; I<Text.Size; ++I) {
        char C=Text.Data[I];
        if (!C || !strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:",C)) return false;
    }
    if (Text.Size) memcpy(Out,Text.Data,Text.Size);
    Out[Text.Size]=0;
    return true;
}

static void MdoEventsFailure(const xwork_event* Event, MdoModelFailureInfo* F)
{
    const xllm_diagnostics* D=&Event->tDiagnostics;
    /* Storage, callback and tool waits also have attempt counters. */
    if (!D->uStartedMs && !D->bResponseStarted && !D->iTransportStatus && !D->bModelDataDelivered) return;
    F->Present=true;
    F->Delivered=D->bModelDataDelivered;
    F->TransportStatus=D->iTransportStatus;
    F->SystemError=D->iSystemError;
    F->DurationMs=D->uTotalDurationMs;
    F->TimeoutMs=D->uEffectiveTimeoutMs;
    F->ResponseStatus=D->uResponseStatus;
    F->LastProgressMs=D->uLastProgressMs;
    strcpy(F->Progress,D->uLastProgressKind==XLLM_PROGRESS_TOOL ? "tool" :
        D->uLastProgressKind==XLLM_PROGRESS_REASONING ? "reasoning" :
        D->uLastProgressKind==XLLM_PROGRESS_TEXT ? "text" : "none");
    MdoEventsLabel(F->Phase,sizeof(F->Phase),xrtStrView(D->sTransportPhase));
    MdoEventsLabel(F->TransportError,sizeof(F->TransportError),xrtStrView(D->sTransportError));
    if (Event->sProviderRequestId)
        MdoEventsLabel(F->RequestId,sizeof(F->RequestId),xrtStrView(Event->sProviderRequestId));
    if (Event->sFinishReason && (Event->eKind==MDO_AGENT_EVENT_MODEL_RETRY ||
        !strncmp(Event->sFinishReason,"stream_",7) || !strncmp(Event->sFinishReason,"summary_",8)))
        MdoEventsLabel(F->Reason,sizeof(F->Reason),xrtStrView(Event->sFinishReason));
}

/* An apparently well-formed provider tag can still be a secret or user
 * input. Never persist arbitrary strings, hashes of the body or headers. */
const char* MdoSessionFailureTag(const char* Tag)
{
    static const char* const Tags[]={
        "api_error","error","stream_error","stream_disconnected","server_error",
        "internal_server_error","overloaded_error","service_unavailable","gateway_timeout",
        "upstream_timeout","bad_gateway","upstream_unavailable","rate_limit_error",
        "rate_limit_exceeded","insufficient_quota","quota_exceeded","upstream_quota_exceeded",
        "authentication_error","invalid_api_key","invalid_token","permission_error",
        "permission_denied","invalid_request_error","context_length_exceeded","content_filter",
        "insufficient_balance","daily_token_limit","minute_request_limit","request_too_large",
        "request_unconfirmed","upstream_configuration_error","concurrency_limit","timeout",
        "400","401","403","408","429","500","502","503","504"
    };
    if (!Tag || !*Tag) return "";
    for (size_t i=0;i<sizeof(Tags)/sizeof(Tags[0]);++i)
        if (!strcmp(Tag,Tags[i])) return Tags[i];
    return "other";
}

static bool MdoEventsWriteRetry(xvalue* Object,const MdoRetryTrace* T)
{
    if (!T->Decision[0]) return true;
    xvalue* V=xrtValueObject();
    cstr Code=MdoSessionFailureTag(T->Code),Type=MdoSessionFailureTag(T->Type);
    if (!V || !MdoEventsObjectString(V,"code",Code,strlen(Code)) ||
        !MdoEventsObjectString(V,"type",Type,strlen(Type)) ||
        !MdoEventsObjectString(V,"decision",T->Decision,strlen(T->Decision)) ||
        !MdoEventsObjectString(V,"local_id",T->LocalId,strlen(T->LocalId)) ||
        !MdoEventsObjectTake(V,"ordinary_left",xrtValueUInt(T->OrdinaryLeft)) ||
        !MdoEventsObjectTake(V,"stream_left",xrtValueUInt(T->StreamLeft)) ||
        (T->HasStreamUsed && !MdoEventsObjectTake(V,"stream_used",xrtValueUInt(T->StreamUsed)))) {
        xrtValueRelease(V);
        return false;
    }
    return MdoEventsObjectTake(Object,"retry",V);
}

bool MdoSessionWriteModelFailure(xvalue* Object, const MdoModelFailureInfo* F)
{
    if (!F->Present) return true;
    xvalue* V=xrtValueObject();
    if (!V || !MdoEventsObjectString(V,"request_id",F->RequestId,strlen(F->RequestId)) ||
        !MdoEventsObjectString(V,"transport_phase",F->Phase,strlen(F->Phase)) ||
        !MdoEventsObjectString(V,"transport_error",F->TransportError,strlen(F->TransportError)) ||
        !MdoEventsObjectTake(V,"transport_status",xrtValueInt(F->TransportStatus)) ||
        !MdoEventsObjectTake(V,"system_error",xrtValueInt(F->SystemError)) ||
        !MdoEventsObjectTake(V,"response_status",xrtValueUInt(F->ResponseStatus)) ||
        !MdoEventsObjectTake(V,"delivered",xrtValueBool(F->Delivered)) ||
        !MdoEventsObjectTake(V,"duration_ms",xrtValueUInt(F->DurationMs)) ||
        !MdoEventsObjectTake(V,"timeout_ms",xrtValueUInt(F->TimeoutMs)) ||
        !MdoEventsObjectTake(V,"last_progress_ms",xrtValueUInt(F->LastProgressMs)) ||
        !MdoEventsObjectString(V,"progress",F->Progress,strlen(F->Progress)) ||
        !MdoEventsObjectString(V,"reason",F->Reason,strlen(F->Reason)) ||
        !MdoEventsWriteRetry(V,&F->Retry)) {
        xrtValueRelease(V);
        return false;
    }
    return MdoEventsObjectTake(Object,"model_failure",V);
}

/* Capture only a reason, never persist the request fingerprint. Compare
 * with the last actual observation, even across intervening tool events. */
static const char* MdoEventsContextBasis(const MdoSessionEventBridge* Bridge, const xwork_event* Event)
{
    const xllm_session_stats* Stats=&Event->tSessionStats;
    if (Stats->bFillExactValid) return "usage";
    if (Stats->uActiveTokens>Stats->uDemandTokens) return "calibrated";
    if (Event->eKind==XWORK_EVENT_COMPACTION_DONE) return "compacted";
    if (!Bridge->HasObservation) return "estimate";
    if (Bridge->ObservedTools!=Stats->uToolTokens) return "tools_changed";
    if (Bridge->ObservedConditions!=Stats->uRequestConditions) return "conditions_changed";
    if (Bridge->ObservedWindow!=Stats->uWindowGeneration) return "window_changed";
    return "estimate";
}

static char* MdoEventsRecordWithHistory(const MdoSessionEventBridge* Bridge,
    uint64 EventId, const xwork_event* Event, const char* ModelId,
    uint64 ContextWindowTokens, const MdoSessionEventSource* Source, size_t* Size,
    const MdoSessionEventInfo* History)
{
    xvalue* Object = xrtValueObject();
    xstrview Text;
    xstrview ToolName;
    xstrview ToolCallId;
    xstrview ArtifactPath;
    xstrview Model;
    const char* QueueItemId = Event->eKind == XWORK_EVENT_AGENT_START &&
        Event->uAgentDepth == 0u &&
        Event->uRunId == Bridge->PendingRunId ?
            Bridge->PendingQueueItemId : "";
    const char* Reason = NULL;
    if (Event->eKind == XWORK_EVENT_COMPACTION_REJECTED && Event->sProviderCode) {
        const char* Code=Event->sProviderCode;
        Reason=!strcmp(Code,"compaction_no_gain") ? "compaction_no_gain" :
               !strcmp(Code,"partial_length") ? "partial_length" :
               !strcmp(Code,"compaction_quality") ? "compaction_quality" : "compaction_failed";
    }
    bool Truncated = Event->bTextTruncated;
    bool Receipt = MdoSessionIsProcessReceipt(Event->eKind, Event->sToolName);
    char* Json = NULL;
    if ( Object == NULL ||
         !MdoEventsBoundedView(Reason ? Reason : Event->sText, Reason ? strlen(Reason) : Event->iTextLength,
            Receipt ? MDO_PROCESS_RECEIPT_BYTES : MDO_SESSION_EVENT_TEXT_LIMIT, &Text, &Truncated) ||
         !MdoEventsBoundedView(Event->sToolName, SIZE_MAX,
            MDO_SESSION_EVENT_METADATA_LIMIT, &ToolName, &Truncated) ||
         !MdoEventsBoundedView(Event->sToolCallId, SIZE_MAX,
            MDO_SESSION_EVENT_METADATA_LIMIT, &ToolCallId, &Truncated) ||
         !MdoEventsBoundedView(Event->sArtifactPath, SIZE_MAX,
            MDO_SESSION_EVENT_METADATA_LIMIT, &ArtifactPath, &Truncated) ||
         !MdoEventsBoundedView(Event->sModel, SIZE_MAX,
            MDO_SESSION_EVENT_METADATA_LIMIT, &Model, &Truncated) ||
         !MdoEventsObjectTake(Object, "schema_version",
            xrtValueUInt(MDO_SESSION_EVENT_SCHEMA)) ||
         !MdoEventsObjectTake(Object, "event_id", xrtValueUInt(EventId)) ||
         !MdoEventsObjectTake(Object, "source_event_id",
            xrtValueUInt(Event->uEventId)) ||
         !MdoEventsObjectTake(Object, "occurred_at_us",
            xrtValueInt(Event->iOccurredAtUs)) ||
         !MdoEventsObjectString(Object, "project_id", Bridge->ProjectId,
            strlen(Bridge->ProjectId)) ||
         !MdoEventsObjectString(Object, "session_id", Bridge->SessionId,
            strlen(Bridge->SessionId)) ||
         !MdoEventsObjectTake(Object, "kind", xrtValueUInt(Event->eKind)) ||
         !MdoEventsObjectTake(Object, "agent_turn",
            xrtValueUInt(Event->uAgentTurn)) ||
         !MdoEventsObjectTake(Object, "user_message_sequence",
            xrtValueUInt(Event->uUserMessageSequence)) ||
         !MdoEventsObjectTake(Object, "agent_depth",
            xrtValueUInt(Event->uAgentDepth)) ||
         !MdoEventsObjectTake(Object, "agent_id",
            xrtValueUInt(Event->uAgentId)) ||
         !MdoEventsObjectTake(Object, "run_id", xrtValueUInt(Event->uRunId)) ||
         !MdoEventsObjectString(Object, "queue_item_id",
            QueueItemId, strlen(QueueItemId)) ||
         !MdoEventsObjectTake(Object, "task_id",
            xrtValueUInt(Event->uTaskId)) ||
         !MdoEventsObjectTake(Object, "artifact_id",
            xrtValueUInt(Event->uArtifactId)) ||
         !MdoEventsObjectTake(Object, "parent_run_id",
            xrtValueUInt(Event->uParentRunId)) ||
         !MdoEventsObjectTake(Object, "effects",
            xrtValueUInt(Event->uEffects)) ||
         !MdoEventsObjectTake(Object, "task_state",
            xrtValueUInt(Event->eTaskState)) ||
         !MdoEventsObjectTake(Object, "task_revision",
            xrtValueUInt(Event->uTaskRevision)) ||
         !MdoEventsObjectTake(Object, "input_tokens",
            xrtValueUInt(Event->tUsage.uInputTokens)) ||
         !MdoEventsObjectTake(Object, "output_tokens",
            xrtValueUInt(Event->tUsage.uOutputTokens)) ||
         !MdoEventsObjectTake(Object, "total_tokens",
            xrtValueUInt(Event->tUsage.uTotalTokens)) ||
         !MdoEventsObjectTake(Object, "success",
            xrtValueBool(Event->bSuccess)) ||
         !MdoEventsObjectTake(Object, "effect_applied",
            xrtValueBool(Event->bEffectApplied)) ||
         !MdoEventsObjectTake(Object, "text_truncated",
            xrtValueBool(Truncated)) ||
         !MdoEventsObjectString(Object, "text", Text.Data, Text.Size) ||
         !MdoEventsObjectString(Object, "tool_name", ToolName.Data,
            ToolName.Size) ||
         !MdoEventsObjectString(Object, "tool_call_id", ToolCallId.Data,
            ToolCallId.Size) ||
         !MdoEventsObjectString(Object, "artifact_path", ArtifactPath.Data,
            ArtifactPath.Size) ||
         !MdoEventsObjectString(Object, "model", Model.Data, Model.Size) ||
         !MdoEventsObjectString(Object, "model_id", ModelId,
            strlen(ModelId)) ||
         !MdoEventsObjectTake(Object, "context_window_tokens",
            xrtValueUInt(ContextWindowTokens)) )
        goto done;
    if (Event->uAgentDepth && Event->uDelegationId) {
        if (!MdoEventsObjectTake(Object, "delegation_id", xrtValueUInt(Event->uDelegationId)) ||
            !MdoEventsObjectTake(Object, "parent_agent_turn", xrtValueUInt(Event->uParentAgentTurn))) goto done;
    }
    if(Source&&Source->Member[0]){
        xvalue* Origin=xrtValueObject();
        if(!Origin||!MdoEventsObjectString(Origin,"namespace",Source->Namespace,strlen(Source->Namespace))||
            !MdoEventsObjectString(Origin,"member",Source->Member,strlen(Source->Member))||
            !MdoEventsObjectString(Origin,"agent",Source->Agent,strlen(Source->Agent))){xrtValueRelease(Origin);goto done;}
        if(!MdoEventsObjectTake(Object,"source",Origin))goto done;
    }
    if (!Event->uAgentDepth && Bridge->GoalRunId && Event->uRunId == Bridge->GoalRunId) {
        if ((Event->eKind == XWORK_EVENT_AGENT_START || Event->eKind == XWORK_EVENT_AGENT_DONE) &&
            !MdoEventsObjectString(Object, "goal_host_run_id", Bridge->GoalHostRunId,
                strlen(Bridge->GoalHostRunId))) goto done;
        if (Event->eKind == XWORK_EVENT_AGENT_START && Bridge->GoalContinuation &&
            !MdoEventsObjectTake(Object, "goal_continuation", xrtValueBool(true))) goto done;
    }
    if (Event->uAgentDepth == 0u && Event->tSessionStats.uContextWindowTokens) {
        const xllm_session_stats* Stats = &Event->tSessionStats;
        uint64 Fill = Stats->bFillExactValid ? Stats->uFillExact : 0u;
        uint64 Growth = Stats->bFillExactValid ? Stats->uIncrementMax : 0u;
        uint64 Input = Stats->uDemandTokens;
        xvalue* Usage = xrtValueObject();
        if (!Usage || !MdoEventsObjectTake(Usage, "exact", xrtValueBool(Stats->bFillExactValid)) ||
            !MdoEventsObjectTake(Usage, "fill_tokens", xrtValueUInt(Fill)) ||
            !MdoEventsObjectTake(Usage, "growth_tokens", xrtValueUInt(Growth)) ||
            !MdoEventsObjectTake(Usage, "estimated_input_tokens", xrtValueUInt(Input)) ||
            !MdoEventsObjectTake(Usage, "input_budget_tokens", xrtValueUInt(Stats->uInputBudgetTokens)) ||
            !MdoEventsObjectTake(Usage, "compact_threshold_tokens", xrtValueUInt(Stats->uCompactThresholdTokens))) {
            xrtValueRelease(Usage); goto done;
        }
        if ((!History || History->ContextBasis[0]) &&
            (Event->eKind==XWORK_EVENT_COMPACTION_START || Event->eKind==XWORK_EVENT_COMPACTION_DONE)) {
            const char* Basis=History ? History->ContextBasis : MdoEventsContextBasis(Bridge,Event);
            if (!MdoEventsObjectString(Usage,"basis",Basis,strlen(Basis)) ||
                !MdoEventsObjectTake(Usage,"active_tokens",xrtValueUInt(Stats->uActiveTokens)) ||
                !MdoEventsObjectTake(Usage,"tool_tokens",xrtValueUInt(Stats->uToolTokens)) ||
                !MdoEventsObjectTake(Usage,"summary_tokens",xrtValueUInt(Event->tCompactionQuality.uSummaryTokens))) {
                xrtValueRelease(Usage); goto done;
            }
        }
        if (!MdoEventsObjectTake(Object, "context", Usage)) goto done;
    }
    if (Event->eKind == XWORK_EVENT_MODEL_DONE ||
        Event->eKind == XWORK_EVENT_COMPACTION_DONE || Event->eKind == XWORK_EVENT_COMPACTION_REJECTED) {
        const MdoModelInputEstimate Empty={0};
        const MdoModelInputEstimate* Parts = Event->eKind == XWORK_EVENT_MODEL_DONE ? &Bridge->Estimate : &Empty;
        xvalue* Usage = xrtValueObject();
        if (!Usage ||
            !MdoEventsObjectTake(Usage, "reported", xrtValueUInt(Event->tUsage.uReported)) ||
            ((Event->tUsage.uReported & XLLM_USAGE_CACHE_READ) &&
             !MdoEventsObjectTake(Usage, "cached_input_tokens", xrtValueUInt(Event->tUsage.uCachedInputTokens))) ||
            ((Event->tUsage.uReported & XLLM_USAGE_CACHE_WRITE) &&
             !MdoEventsObjectTake(Usage, "cache_write_tokens", xrtValueUInt(Event->tUsage.uCacheWriteTokens))) ||
            ((Event->tUsage.uReported & XLLM_USAGE_REASONING) &&
             !MdoEventsObjectTake(Usage, "reasoning_tokens", xrtValueUInt(Event->tUsage.uReasoningTokens))) ||
            !MdoEventsObjectTake(Usage, "system_estimate", xrtValueUInt(Parts->System)) ||
            !MdoEventsObjectTake(Usage, "user_estimate", xrtValueUInt(Parts->User)) ||
            !MdoEventsObjectTake(Usage, "assistant_estimate", xrtValueUInt(Parts->Assistant)) ||
            !MdoEventsObjectTake(Usage, "results_estimate", xrtValueUInt(Parts->Results)) ||
            !MdoEventsObjectTake(Usage, "tools_estimate", xrtValueUInt(Parts->Tools))) {
            xrtValueRelease(Usage); goto done;
        }
        if (Parts->ToolHash[0] && (
            !MdoEventsObjectTake(Usage, "tool_count", xrtValueUInt(Parts->ToolCount)) ||
            !MdoEventsObjectTake(Usage, "mcp_count", xrtValueUInt(Parts->McpCount)) ||
            !MdoEventsObjectString(Usage, "tool_fingerprint", Parts->ToolHash, strlen(Parts->ToolHash)) ||
            !MdoEventsObjectString(Usage, "system_fingerprint", Parts->SystemHash, strlen(Parts->SystemHash)) ||
            !MdoEventsObjectString(Usage, "tool_change", Parts->ToolChange, strlen(Parts->ToolChange)) ||
            !MdoEventsObjectTake(Usage, "goal_present", xrtValueBool(Parts->GoalPresent)) ||
            !MdoEventsObjectTake(Usage, "goal_bound", xrtValueBool(Parts->GoalBound)))) {
            xrtValueRelease(Usage); goto done;
        }
        if (!MdoEventsObjectTake(Object, "model_usage", Usage)) goto done;
    }
    if (Event->eKind == XWORK_EVENT_MODEL_DONE) {
        xvalue* Timing = xrtValueObject();
        if (!Timing || !MdoEventsObjectTake(Timing, "first_byte_ms", xrtValueUInt(Event->tDiagnostics.uTimeToFirstByteMs)) ||
            !MdoEventsObjectTake(Timing, "first_token_ms", xrtValueUInt(Event->tDiagnostics.uFirstTokenMs)) ||
            !MdoEventsObjectTake(Timing, "request_duration_ms", xrtValueUInt(Event->tDiagnostics.uTotalDurationMs))) { xrtValueRelease(Timing); goto done; }
        if (!MdoEventsObjectTake(Object, "model_timing", Timing)) goto done;
        xstrview RequestId = {0}, FinishReason = {0};
        if (!MdoEventsBoundedView(Event->sProviderRequestId, SIZE_MAX,
                128u, &RequestId, &Truncated) ||
            !MdoEventsBoundedView(Event->sFinishReason, SIZE_MAX,
                128u, &FinishReason, &Truncated) ||
            !MdoEventsObjectString(Object, "model_request_id", RequestId.Data, RequestId.Size) ||
            !MdoEventsObjectString(Object, "model_finish_reason", FinishReason.Data, FinishReason.Size) ||
            !MdoEventsObjectTake(Object, "model_tool_call_count", xrtValueUInt(Event->iResponseToolCallCount)) ||
            !MdoEventsObjectTake(Object, "model_http_status", xrtValueUInt(Event->uHttpStatus)) ||
            !MdoEventsObjectTake(Object, "model_attempts", xrtValueUInt(Event->tDiagnostics.uAttemptCount))) goto done;
    }
    if (Event->eKind == XWORK_EVENT_ERROR) {
        xllm_error Error = {0};
        Error.eCode = Event->eModelErrorCode;
        Error.tDiagnostics = Event->tDiagnostics;
        Error.iHttpStatus = (int32)Event->uHttpStatus;
        if (Event->sProviderCode)
            snprintf(Error.sProviderCode, sizeof(Error.sProviderCode), "%s",
                Event->sProviderCode);
        if (Bridge->Retry) strcpy(Error.sProviderType,Bridge->Retry->Type);
        /* A provider's typed cause wins even during summarization. Otherwise
         * use the actual operation phase, never parse diagnostic English. */
        bool Guard = !strcmp(Error.sProviderCode,"repeated_results") ||
            !strcmp(Error.sProviderCode,"mdo_task_call_limit");
        const char* Kind = Error.eCode != XLLM_ERROR_NONE ?
            MdoModelErrorKind(&Error) :
            Guard ? Error.sProviderCode :
            Bridge->MainCompacting && Event->uAgentDepth == 0u &&
            Bridge->MainCompactionRunId == Event->uRunId ?
                "context_compaction" : "";
        if (History) Kind=History->ModelErrorKind;
        if (!MdoEventsObjectString(Object, "model_error_kind", Kind, strlen(Kind)) ||
            !MdoEventsObjectTake(Object, "model_http_status", xrtValueUInt(Event->uHttpStatus)) ||
            !MdoEventsObjectTake(Object, "model_attempts", xrtValueUInt(Event->tDiagnostics.uAttemptCount)))
            goto done;
    }
    if (Event->eKind == MDO_AGENT_EVENT_MODEL_RETRY) {
        const char* Kind = Event->sProviderCode ? Event->sProviderCode : "unknown";
        const char* WaitKind = Event->sFinishReason ? Event->sFinishReason : "";
        xstrview RequestId = {0};
        if (!MdoEventsObjectString(Object, "model_error_kind", Kind, strlen(Kind)) ||
            !MdoEventsObjectString(Object, "model_wait_kind", WaitKind, strlen(WaitKind)) ||
            !MdoEventsBoundedView(Event->sProviderRequestId, SIZE_MAX,
                128u, &RequestId, &Truncated) ||
            !MdoEventsObjectString(Object, "model_request_id", RequestId.Data, RequestId.Size) ||
            !MdoEventsObjectTake(Object, "model_http_status", xrtValueUInt(Event->uHttpStatus)) ||
            !MdoEventsObjectTake(Object, "model_attempts", xrtValueUInt(Event->tDiagnostics.uAttemptCount)) ||
            !MdoEventsObjectTake(Object, "model_retry_after_ms", xrtValueUInt(Event->tDiagnostics.uRetryAfterMs)))
            goto done;
        if (Event->tDiagnostics.uRequestBytes &&
            !MdoEventsObjectTake(Object, "model_request_bytes", xrtValueUInt(Event->tDiagnostics.uRequestBytes)))
            goto done;
    }
    if (Event->eKind==XWORK_EVENT_ERROR || Event->eKind==MDO_AGENT_EVENT_MODEL_RETRY) {
        MdoModelFailureInfo Failure={0};
        if (!History) MdoEventsFailure(Event,&Failure);
        if (!History && Bridge->Retry) {
            Failure.Retry=*Bridge->Retry;
            /* Match the actual policy decision even before the first model event. */
            if (Event->eKind==XWORK_EVENT_ERROR && !Failure.Reason[0] &&
                (!strcmp(Failure.Retry.Decision,"stream_exhausted") ||
                 !strcmp(Failure.Retry.Decision,"stream_disabled") ||
                 !strcmp(Failure.Retry.Decision,"header_eof_disabled")))
                MdoEventsLabel(Failure.Reason,sizeof(Failure.Reason),xrtStrView(Failure.Retry.Decision));
        }
        if (!MdoSessionWriteModelFailure(Object,History ? &History->ModelFailure : &Failure)) goto done;
    }
    Json = xrtJsonStringify(Object, false, Size);
    if ( Json != NULL && *Size > (Receipt ? MDO_SESSION_EVENT_RECORD_LIMIT : MDO_SESSION_EVENT_NORMAL_BYTES) ) {
        xrtFree(Json);
        Json = NULL;
    }
done:
    xrtValueRelease(Object);
    return Json;
}

static char* MdoEventsRecord(const MdoSessionEventBridge* Bridge,
    uint64 EventId, const xwork_event* Event, const char* ModelId,
    uint64 ContextWindowTokens, const MdoSessionEventSource* Source, size_t* Size)
{
    return MdoEventsRecordWithHistory(Bridge,EventId,Event,ModelId,ContextWindowTokens,Source,Size,NULL);
}

static bool MdoEventsAppendBytes(const char* Path, const char* Json,
    size_t Size)
{
    xfile File = MdoHomeOpenWrite(Path,
        XFILE_CREATE | XFILE_APPEND | XFILE_SYNC);
    bool Ok;
    if ( File == NULL ) return false;
    Ok = xrtWriteFull(File, Json, Size, NULL) &&
        xrtWriteFull(File, "\n", 1u, NULL) && xrtFlush(File);
    if ( !xrtClose(File) ) Ok = false;
    return Ok;
}

/* Bridge's runtime lock owns the file. Restore the uncommitted tail before
 * replaying a failed append; never publish or consume an ID until it lands. */
static bool MdoEventsAppendOwned(MdoSessionEventBridge* Bridge,const char* Json,size_t Size)
{
    bool Ok=true,Exists=false;xfileinfo Info={0};
    if(Bridge->AppendRollbackPending){
        /* XRT intentionally forbids resizing append-only handles. */
        xfile Repair=MdoHomeOpenWrite(Bridge->Path,XFILE_SYNC);
        if(!Repair)return false;
        Ok=xrtFileResize(Repair,Bridge->AppendRollbackSize)&&xrtFlush(Repair);
        if(!xrtClose(Repair))Ok=false;
        if(Ok)Bridge->AppendRollbackPending=false;
    }
    if(!Ok)return false;
    xfile File=MdoHomeOpenWrite(Bridge->Path,XFILE_CREATE|XFILE_APPEND|XFILE_SYNC);
    if(!File)return false;
    if(Ok)Ok=MdoHomeExternalStat(Bridge->Path,&Exists,&Info)&&Exists&&(Info.Available&XFILE_INFO_SIZE)!=0u;
    if(Ok){
        Bridge->AppendRollbackSize=Info.Size;Bridge->AppendRollbackPending=true;
        Ok=xrtWriteFull(File,Json,Size,NULL)&&xrtWriteFull(File,"\n",1u,NULL)&&xrtFlush(File);
    }
    if(!xrtClose(File))Ok=false;
    if(Ok)Bridge->AppendRollbackPending=false;
    return Ok;
}

static bool MdoEventsAppend(MdoSessionEventBridge* Bridge,
    const xwork_event* Event)
{
    xfileinfo Info;
    bool Exists = false;
    char* Json;
    size_t Size = 0u;
    bool Ok;
    bool MainModelCall = Event->uAgentDepth == 0u &&
        (Event->eKind == XWORK_EVENT_MODEL_DONE || Event->tSessionStats.uContextWindowTokens);
    if ( Bridge->NextEventId == 0u || Bridge->NextEventId == UINT64_MAX )
        return false;
    if ( MainModelCall && Bridge->ModelId[0] == '\0' ) return false;
    Json = MdoEventsRecord(Bridge, Bridge->NextEventId, Event,
        MainModelCall ? Bridge->ModelId : "",
        MainModelCall ? (Event->tSessionStats.uContextWindowTokens ?
            Event->tSessionStats.uContextWindowTokens : Bridge->ContextWindowTokens) : 0u, &Bridge->Source, &Size);
    if ( Json == NULL ||
         !MdoHomeExternalStat(Bridge->Path, &Exists, &Info) ) {
        xrtFree(Json);
        return false;
    }
    if ( Exists && (Info.Type != XFILE_TYPE_FILE ||
         (Info.Available & XFILE_INFO_SIZE) == 0u) ) {
        xrtFree(Json);
        return false;
    }
    /* Display history is independent of model context compaction. Only an
     * explicit user clear/edit may remove records; append never evicts them. */
    Ok = MdoEventsAppendOwned(Bridge, Json, Size);
    if ( Ok ) {
        MdoSessionsInternalEventIssued(Bridge->ProjectId, Bridge->SessionId, Bridge->NextEventId,true);
        MdoSessionsInternalPublish(Bridge->ProjectId, Bridge->SessionId,
            xrtStrViewN(Json, Size), Event->eKind != XWORK_EVENT_MODEL_TEXT_DELTA &&
                Event->eKind != XWORK_EVENT_MODEL_REASONING_DELTA);
        ++Bridge->NextEventId;
        MdoEventsCompactionPhase(Bridge, Event);
    }
    xrtFree(Json);
    return Ok;
}

#include "event_stream.inc.c"

static bool MdoEventsValueUInt(const xvalue* Object, const char* Key,
    uint64* Result)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Key));
    int64 Signed;
    if ( Value == NULL ) return false;
    if ( xrtValueType(Value) == XVALUE_UINT )
        return xrtValueGetUInt(Value, Result);
    if ( xrtValueType(Value) != XVALUE_INT ||
         !xrtValueGetInt(Value, &Signed) || Signed < 0 ) return false;
    *Result = (uint64)Signed;
    return true;
}

static bool MdoEventsValueInt(const xvalue* Object, const char* Key,
    int64* Result)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Key));
    uint64 Unsigned;
    if ( Value == NULL ) return false;
    if ( xrtValueType(Value) == XVALUE_INT )
        return xrtValueGetInt(Value, Result);
    if ( xrtValueType(Value) != XVALUE_UINT ||
         !xrtValueGetUInt(Value, &Unsigned) || Unsigned > INT64_MAX )
        return false;
    *Result = (int64)Unsigned;
    return true;
}

static bool MdoEventsValueBool(const xvalue* Object, const char* Key,
    bool* Result)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Key));
    return Value != NULL && xrtValueType(Value) == XVALUE_BOOL &&
        xrtValueGetBool(Value, Result);
}

static bool MdoEventsValueString(const xvalue* Object, const char* Key,
    xstrview* Result)
{
    const xvalue* Value = xrtValueObjectGet(Object, xrtStrView(Key));
    return Value != NULL && xrtValueType(Value) == XVALUE_STRING &&
        xrtValueGetString(Value, Result);
}

static bool MdoEventsReadFailure(const xvalue* V, MdoModelFailureInfo* F)
{
    xstrview S;
    int64 Status, System;
    uint64 Http;
    const xvalue* R=xrtValueObjectGet(V,XRT_STR_LITERAL("retry"));
    if (xrtValueType(V)!=XVALUE_OBJECT || xrtValueCount(V)!=(R?13u:12u) ||
        !MdoEventsValueString(V,"request_id",&S) || !MdoEventsLabel(F->RequestId,sizeof(F->RequestId),S) ||
        !MdoEventsValueString(V,"transport_phase",&S) || !MdoEventsLabel(F->Phase,sizeof(F->Phase),S) ||
        !MdoEventsValueString(V,"transport_error",&S) || !MdoEventsLabel(F->TransportError,sizeof(F->TransportError),S) ||
        !MdoEventsValueString(V,"progress",&S) || !MdoEventsLabel(F->Progress,sizeof(F->Progress),S) ||
        (strcmp(F->Progress,"none") && strcmp(F->Progress,"text") && strcmp(F->Progress,"reasoning") && strcmp(F->Progress,"tool")) ||
        !MdoEventsValueString(V,"reason",&S) || !MdoEventsLabel(F->Reason,sizeof(F->Reason),S) ||
        !MdoEventsValueInt(V,"transport_status",&Status) || Status<INT32_MIN || Status>INT32_MAX ||
        !MdoEventsValueInt(V,"system_error",&System) || System<INT32_MIN || System>INT32_MAX ||
        !MdoEventsValueUInt(V,"response_status",&Http) || Http>599u ||
        !MdoEventsValueBool(V,"delivered",&F->Delivered) ||
        !MdoEventsValueUInt(V,"duration_ms",&F->DurationMs) ||
        !MdoEventsValueUInt(V,"timeout_ms",&F->TimeoutMs) ||
        !MdoEventsValueUInt(V,"last_progress_ms",&F->LastProgressMs) || F->LastProgressMs>UINT32_MAX) return false;
    if (R) {
        MdoRetryTrace* T=&F->Retry;
        uint64 Ordinary,Stream,Used=0;
        T->HasStreamUsed=xrtValueObjectGet(R,XRT_STR_LITERAL("stream_used"))!=NULL;
        if (xrtValueType(R)!=XVALUE_OBJECT || xrtValueCount(R)!=(T->HasStreamUsed ? 7u : 6u) ||
            (T->HasStreamUsed && (!MdoEventsValueUInt(R,"stream_used",&Used) || Used>UINT32_MAX)) ||
            !MdoEventsValueString(R,"code",&S) || !MdoEventsLabel(T->Code,sizeof(T->Code),S) ||
            strcmp(T->Code,MdoSessionFailureTag(T->Code)) ||
            !MdoEventsValueString(R,"type",&S) || !MdoEventsLabel(T->Type,sizeof(T->Type),S) ||
            strcmp(T->Type,MdoSessionFailureTag(T->Type)) ||
            !MdoEventsValueString(R,"decision",&S) || !S.Size || !MdoEventsLabel(T->Decision,sizeof(T->Decision),S) ||
            !MdoEventsValueString(R,"local_id",&S) || !MdoEventsLabel(T->LocalId,sizeof(T->LocalId),S) ||
            (S.Size && (S.Size!=32u || strspn(T->LocalId,"0123456789abcdef")!=32u)) ||
            !MdoEventsValueUInt(R,"ordinary_left",&Ordinary) || Ordinary>100u ||
            !MdoEventsValueUInt(R,"stream_left",&Stream) || Stream>10u) return false;
        T->OrdinaryLeft=(uint32)Ordinary;
        T->StreamLeft=(uint32)Stream;
        T->StreamUsed=(uint32)Used;
    }
    F->TransportStatus=(int32)Status;
    F->SystemError=(int32)System;
    F->ResponseStatus=(uint32)Http;
    F->Present=true;
    return true;
}

static char* MdoEventsCopy(xstrview Text, size_t Limit)
{
    char* Copy;
    if ( Text.Size > Limit || !xrtUtf8Valid(Text, NULL) ) return NULL;
    Copy = (char*)xrtMalloc(Text.Size + 1u);
    if ( Copy == NULL ) return NULL;
    memcpy(Copy, Text.Data, Text.Size);
    Copy[Text.Size] = '\0';
    return Copy;
}

static void MdoEventsOwnedUnit(MdoSessionEventOwned* Event)
{
    if ( Event == NULL ) return;
    xrtFree(Event->Text);
    xrtFree(Event->ToolName);
    xrtFree(Event->ToolCallId);
    xrtFree(Event->ArtifactPath);
    xrtFree(Event->Model);
    xrtFree(Event->ModelId);
    memset(Event, 0, sizeof(*Event));
}

static bool MdoEventsParse(const char* ProjectId, const char* SessionId,
    xstrview Json, MdoSessionEventOwned* Result)
{
    xjsonreadconfig Config;
    xvalue* Root;
    xstrview Project;
    xstrview Session;
    xstrview Text;
    xstrview ToolName;
    xstrview ToolCallId;
    xstrview ArtifactPath;
    xstrview Model;
    xstrview ModelId = xrtStrView("");
    xstrview QueueItemId = xrtStrView("");
    uint64 Schema;
    uint64 Kind;
    uint64 AgentDepth;
    uint64 Effects;
    uint64 TaskState;
    size_t FieldCount;
    bool Ok = false;
    memset(Result, 0, sizeof(*Result));
    Result->Info.Size = sizeof(Result->Info);
    xrtJsonReadConfigInit(&Config);
    Config.MaxInputBytes = MDO_SESSION_EVENT_RECORD_LIMIT;
    Config.MaxDepth = 6u;
    /* Full model usage, timing, context and speaker metadata can coexist. */
    Config.MaxValues = 96u;
    Config.MaxContainerItems = 48u;
    Root = xrtJsonRead(Json, &Config);
    FieldCount = Root ? xrtValueCount(Root) : 0u;
    bool HasDelegation = Root && xrtValueObjectGet(Root, XRT_STR_LITERAL("delegation_id"));
    if (HasDelegation) {
        if (!MdoEventsValueUInt(Root, "delegation_id", &Result->Info.DelegationId) ||
            !Result->Info.DelegationId ||
            !MdoEventsValueUInt(Root, "parent_agent_turn", &Result->Info.ParentAgentTurn)) goto done;
        FieldCount -= 2u;
    } else if (Root && xrtValueObjectGet(Root, XRT_STR_LITERAL("parent_agent_turn"))) goto done;
    if (Root && xrtValueObjectGet(Root, xrtStrView("context"))) --FieldCount;
    if (Root && xrtValueObjectGet(Root, xrtStrView("source"))) --FieldCount;
    if (Root && xrtValueObjectGet(Root, xrtStrView("model_timing"))) --FieldCount;
    if (Root && xrtValueObjectGet(Root, xrtStrView("stream"))) --FieldCount;
    if (Root && xrtValueObjectGet(Root, xrtStrView("goal_continuation"))) --FieldCount;
    if (Root && xrtValueObjectGet(Root, xrtStrView("goal_host_run_id"))) --FieldCount;
    const xvalue* RequestBytes = xrtValueObjectGet(Root, XRT_STR_LITERAL("model_request_bytes"));
    if (RequestBytes) --FieldCount;
    const xvalue* Failure=xrtValueObjectGet(Root,XRT_STR_LITERAL("model_failure"));
    if (Failure) --FieldCount;
    const xvalue* UsageDetails = xrtValueObjectGet(Root, XRT_STR_LITERAL("model_usage"));
    if (UsageDetails) --FieldCount;
    if ( Root == NULL || xrtValueType(Root) != XVALUE_OBJECT ||
         !MdoEventsValueUInt(Root, "schema_version", &Schema) || Schema != MDO_SESSION_EVENT_SCHEMA ||
         (FieldCount != 32u && FieldCount != 35u && FieldCount != 37u && FieldCount != 38u) ||
         !MdoEventsValueUInt(Root, "event_id", &Result->Info.EventId) ||
         Result->Info.EventId == 0u ||
         !MdoEventsValueUInt(Root, "source_event_id",
            &Result->Info.SourceEventId) ||
         !MdoEventsValueInt(Root, "occurred_at_us", &Result->Info.OccurredAt) ||
         !MdoEventsValueString(Root, "project_id", &Project) ||
         !MdoEventsValueString(Root, "session_id", &Session) ||
         Project.Size != strlen(ProjectId) ||
         memcmp(Project.Data, ProjectId, Project.Size) != 0 ||
         Session.Size != strlen(SessionId) ||
         memcmp(Session.Data, SessionId, Session.Size) != 0 ||
         !MdoEventsValueUInt(Root, "kind", &Kind) ||
         Kind > (uint64)MDO_AGENT_EVENT_MODEL_RETRY ||
         !MdoEventsValueUInt(Root, "agent_turn", &Result->Info.AgentTurn) ||
         !MdoEventsValueUInt(Root,
            "user_message_sequence", &Result->Info.UserMessageSequence) ||
         !MdoEventsValueUInt(Root, "agent_depth", &AgentDepth) ||
         AgentDepth > UINT32_MAX || (HasDelegation && !AgentDepth) ||
         !MdoEventsValueUInt(Root, "agent_id", &Result->Info.AgentId) ||
         !MdoEventsValueUInt(Root, "run_id", &Result->Info.RunId) ||
         !MdoEventsValueString(Root, "queue_item_id", &QueueItemId) ||
         (QueueItemId.Size != 0u &&
          (QueueItemId.Size != 32u ||
           Kind != (uint64)XWORK_EVENT_AGENT_START || AgentDepth != 0u)) ||
         !MdoEventsValueUInt(Root, "task_id", &Result->Info.TaskId) ||
         !MdoEventsValueUInt(Root, "artifact_id", &Result->Info.ArtifactId) ||
         !MdoEventsValueUInt(Root, "parent_run_id", &Result->Info.ParentRunId) ||
         !MdoEventsValueUInt(Root, "effects", &Effects) ||
         Effects > UINT32_MAX ||
         !MdoEventsValueUInt(Root, "task_state", &TaskState) ||
         TaskState > UINT32_MAX ||
         !MdoEventsValueUInt(Root, "task_revision",
            &Result->Info.TaskRevision) ||
         !MdoEventsValueUInt(Root, "input_tokens",
             &Result->Info.InputTokens) ||
         !MdoEventsValueUInt(Root, "output_tokens",
             &Result->Info.OutputTokens) ||
         !MdoEventsValueUInt(Root, "total_tokens",
             &Result->Info.TotalTokens) ||
         !MdoEventsValueBool(Root, "success", &Result->Info.Success) ||
         !MdoEventsValueBool(Root, "effect_applied",
            &Result->Info.EffectApplied) ||
         !MdoEventsValueBool(Root, "text_truncated",
            &Result->Info.TextTruncated) ||
         !MdoEventsValueString(Root, "text", &Text) ||
         !MdoEventsValueString(Root, "tool_name", &ToolName) ||
         !MdoEventsValueString(Root, "tool_call_id", &ToolCallId) ||
         !MdoEventsValueString(Root, "artifact_path", &ArtifactPath) ||
         !MdoEventsValueString(Root, "model", &Model) ||
         !MdoEventsValueString(Root, "model_id", &ModelId) ||
         !MdoEventsValueUInt(Root, "context_window_tokens",
              &Result->Info.ContextWindowTokens)) goto done;
    {
        const xvalue* Stream = xrtValueObjectGet(Root, XRT_STR_LITERAL("stream"));
        if (Stream && ((Kind != XWORK_EVENT_MODEL_TEXT_DELTA && Kind != XWORK_EVENT_MODEL_REASONING_DELTA) ||
            xrtValueType(Stream) != XVALUE_OBJECT || xrtValueCount(Stream) != 3u ||
            !MdoEventsValueUInt(Stream,"first",&Result->Info.StreamFirstId) ||
            !MdoEventsValueUInt(Stream,"through",&Result->Info.StreamThroughId) ||
            !MdoEventsValueBool(Stream,"volatile",&Result->Info.StreamVolatile) ||
            !Result->Info.StreamFirstId || Result->Info.StreamFirstId > Result->Info.EventId ||
            Result->Info.StreamThroughId >= Result->Info.EventId)) goto done;
    }
    {
        const xvalue* Source=xrtValueObjectGet(Root,XRT_STR_LITERAL("source"));
        if(Source){
            xstrview Namespace,Member,Agent;
            if(xrtValueType(Source)!=XVALUE_OBJECT||xrtValueCount(Source)!=3||
                !MdoEventsValueString(Source,"namespace",&Namespace)||Namespace.Size>=sizeof(Result->Info.Source.Namespace)||
                !MdoEventsValueString(Source,"member",&Member)||!Member.Size||Member.Size>=sizeof(Result->Info.Source.Member)||
                !MdoEventsValueString(Source,"agent",&Agent)||Agent.Size>=sizeof(Result->Info.Source.Agent))goto done;
            memcpy(Result->Info.Source.Namespace,Namespace.Data,Namespace.Size);
            memcpy(Result->Info.Source.Member,Member.Data,Member.Size);memcpy(Result->Info.Source.Agent,Agent.Data,Agent.Size);
        }
    }
    {
        const xvalue* Usage = xrtValueObjectGet(Root, xrtStrView("context"));
        if (Usage != NULL) {
            if (AgentDepth != 0u ||
                xrtValueType(Usage) != XVALUE_OBJECT || (xrtValueCount(Usage) != 6u && xrtValueCount(Usage) != 10u) ||
                !MdoEventsValueBool(Usage, "exact", &Result->Info.ContextExact) ||
                !MdoEventsValueUInt(Usage, "fill_tokens", &Result->Info.ContextFillTokens) ||
                !MdoEventsValueUInt(Usage, "growth_tokens", &Result->Info.ContextGrowthTokens) ||
                !MdoEventsValueUInt(Usage, "estimated_input_tokens", &Result->Info.ContextInputTokens) ||
                !MdoEventsValueUInt(Usage, "input_budget_tokens", &Result->Info.ContextInputBudgetTokens) ||
                !MdoEventsValueUInt(Usage, "compact_threshold_tokens", &Result->Info.ContextCompactThresholdTokens) ||
                !Result->Info.ContextWindowTokens ||
                Result->Info.ContextInputBudgetTokens > Result->Info.ContextWindowTokens ||
                Result->Info.ContextCompactThresholdTokens > Result->Info.ContextInputBudgetTokens)
                goto done;
            if (xrtValueCount(Usage)==10u) {
                xstrview Basis;
                MdoSessionEventInfo* I=&Result->Info;
                if ((Kind!=XWORK_EVENT_COMPACTION_START && Kind!=XWORK_EVENT_COMPACTION_DONE) ||
                    !MdoEventsValueString(Usage,"basis",&Basis) || !Basis.Size ||
                    !MdoEventsLabel(I->ContextBasis,sizeof(I->ContextBasis),Basis) ||
                    !MdoEventsValueUInt(Usage,"active_tokens",&I->ContextActiveTokens) ||
                    !MdoEventsValueUInt(Usage,"tool_tokens",&I->ContextToolTokens) ||
                    !MdoEventsValueUInt(Usage,"summary_tokens",&I->ContextSummaryTokens) ||
                    I->ContextToolTokens>I->ContextActiveTokens) goto done;
            }
            Result->Info.ContextAvailable = true;
        }
    }
    if (Kind == (uint64)XWORK_EVENT_MODEL_DONE) {
        xstrview RequestId, FinishReason;
        uint64 HttpStatus, Attempts, ToolCalls;
        if (FieldCount != 37u ||
            !MdoEventsValueString(Root, "model_request_id", &RequestId) || RequestId.Size > 128u ||
            !MdoEventsValueString(Root, "model_finish_reason", &FinishReason) || FinishReason.Size > 128u ||
            !MdoEventsValueUInt(Root, "model_tool_call_count", &ToolCalls) || ToolCalls > UINT32_MAX ||
            !MdoEventsValueUInt(Root, "model_http_status", &HttpStatus) || HttpStatus > 599u ||
            !MdoEventsValueUInt(Root, "model_attempts", &Attempts) || Attempts > UINT32_MAX) goto done;
        memcpy(Result->Info.ModelRequestId, RequestId.Data, RequestId.Size);
        memcpy(Result->Info.ModelFinishReason, FinishReason.Data, FinishReason.Size);
        Result->Info.ModelToolCallCount = (uint32)ToolCalls;
        Result->Info.ModelHttpStatus = (uint32)HttpStatus;
        Result->Info.ModelAttempts = (uint32)Attempts;
    } else if (FieldCount == 37u) goto done;
    if (Kind != XWORK_EVENT_COMPACTION_DONE && Kind != XWORK_EVENT_COMPACTION_REJECTED &&
        (UsageDetails != NULL) != (Kind == (uint64)XWORK_EVENT_MODEL_DONE)) goto done;
    if (UsageDetails) {
        MdoModelInputEstimate* Parts = &Result->Info.InputEstimate;
        uint64 Reported;
        if (!MdoEventsValueUInt(UsageDetails,"reported",&Reported) ||
            Reported > (XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT | XLLM_USAGE_TOTAL |
                        XLLM_USAGE_CACHE_READ | XLLM_USAGE_CACHE_WRITE | XLLM_USAGE_REASONING)) goto done;
        Result->Info.UsageReported = (uint32)Reported;
        size_t Expected = 6u + !!(Reported & XLLM_USAGE_CACHE_READ) +
            !!(Reported & XLLM_USAGE_CACHE_WRITE) + !!(Reported & XLLM_USAGE_REASONING);
        if (xrtValueCount(UsageDetails)==Expected+7u) {
            xstrview Tools,System,Change;
            if (!MdoEventsValueUInt(UsageDetails,"tool_count",&Parts->ToolCount) ||
                !MdoEventsValueUInt(UsageDetails,"mcp_count",&Parts->McpCount) || Parts->McpCount>Parts->ToolCount ||
                !MdoEventsValueString(UsageDetails,"tool_fingerprint",&Tools) || Tools.Size!=16 ||
                !MdoEventsValueString(UsageDetails,"system_fingerprint",&System) || System.Size!=16 ||
                !MdoEventsValueString(UsageDetails,"tool_change",&Change) || !Change.Size || Change.Size>=sizeof(Parts->ToolChange) ||
                !MdoEventsValueBool(UsageDetails,"goal_present",&Parts->GoalPresent) ||
                !MdoEventsValueBool(UsageDetails,"goal_bound",&Parts->GoalBound)) goto done;
            memcpy(Parts->ToolHash,Tools.Data,Tools.Size);
            memcpy(Parts->SystemHash,System.Data,System.Size);
            memcpy(Parts->ToolChange,Change.Data,Change.Size);
        } else if (xrtValueCount(UsageDetails)!=Expected) goto done;
        if (((Reported & XLLM_USAGE_CACHE_READ) &&
             !MdoEventsValueUInt(UsageDetails,"cached_input_tokens",&Result->Info.CachedInputTokens)) ||
            ((Reported & XLLM_USAGE_CACHE_WRITE) &&
             !MdoEventsValueUInt(UsageDetails,"cache_write_tokens",&Result->Info.CacheWriteTokens)) ||
            ((Reported & XLLM_USAGE_REASONING) &&
             !MdoEventsValueUInt(UsageDetails,"reasoning_tokens",&Result->Info.ReasoningTokens)) ||
            !MdoEventsValueUInt(UsageDetails,"system_estimate",&Parts->System) ||
            !MdoEventsValueUInt(UsageDetails,"user_estimate",&Parts->User) ||
            !MdoEventsValueUInt(UsageDetails,"assistant_estimate",&Parts->Assistant) ||
            !MdoEventsValueUInt(UsageDetails,"results_estimate",&Parts->Results) ||
            !MdoEventsValueUInt(UsageDetails,"tools_estimate",&Parts->Tools)) goto done;
        Result->Info.HasModelUsage = true;
    }
    const xvalue* Timing = xrtValueObjectGet(Root, XRT_STR_LITERAL("model_timing"));
    if (Failure && ((Kind!=(uint64)XWORK_EVENT_ERROR && Kind!=(uint64)MDO_AGENT_EVENT_MODEL_RETRY) ||
        !MdoEventsReadFailure(Failure,&Result->Info.ModelFailure))) goto done;
    if (Timing && (Kind != (uint64)XWORK_EVENT_MODEL_DONE || xrtValueCount(Timing) != 3u ||
        !MdoEventsValueUInt(Timing,"first_byte_ms",&Result->Info.ModelFirstByteMs) ||
        !MdoEventsValueUInt(Timing,"first_token_ms",&Result->Info.ModelFirstTokenMs) ||
        !MdoEventsValueUInt(Timing,"request_duration_ms",&Result->Info.ModelRequestDurationMs))) goto done;
    if (FieldCount == 35u) {
        xstrview ErrorKind;
        uint64 HttpStatus, Attempts;
        if (Kind != (uint64)XWORK_EVENT_ERROR ||
            !MdoEventsValueString(Root, "model_error_kind", &ErrorKind) ||
            ErrorKind.Size >= sizeof(Result->Info.ModelErrorKind) ||
            !MdoEventsValueUInt(Root, "model_http_status", &HttpStatus) ||
            HttpStatus > 599u ||
            !MdoEventsValueUInt(Root, "model_attempts", &Attempts) ||
            Attempts > UINT32_MAX) goto done;
        memcpy(Result->Info.ModelErrorKind, ErrorKind.Data, ErrorKind.Size);
        Result->Info.ModelHttpStatus = (uint32)HttpStatus;
        Result->Info.ModelAttempts = (uint32)Attempts;
    } else if (Kind == (uint64)XWORK_EVENT_ERROR) goto done;
    if (Kind == (uint64)MDO_AGENT_EVENT_MODEL_RETRY) {
        xstrview ErrorKind;
        uint64 HttpStatus, Attempts, Delay;
        if (FieldCount != 38u ||
            !MdoEventsValueString(Root, "model_error_kind", &ErrorKind) ||
            ErrorKind.Size >= sizeof(Result->Info.ModelErrorKind) ||
            !MdoEventsValueUInt(Root, "model_http_status", &HttpStatus) || HttpStatus > 599u ||
            !MdoEventsValueUInt(Root, "model_attempts", &Attempts) || Attempts > UINT32_MAX ||
            !MdoEventsValueUInt(Root, "model_retry_after_ms", &Delay) || Delay > UINT32_MAX) goto done;
        memcpy(Result->Info.ModelErrorKind, ErrorKind.Data, ErrorKind.Size);
        Result->Info.ModelHttpStatus = (uint32)HttpStatus;
        Result->Info.ModelAttempts = (uint32)Attempts;
        Result->Info.ModelRetryAfterMs = (uint32)Delay;
        {
            xstrview WaitKind, RequestId;
            if (!MdoEventsValueString(Root, "model_wait_kind", &WaitKind) ||
                WaitKind.Size >= sizeof(Result->Info.ModelWaitKind) ||
                !MdoEventsValueString(Root, "model_request_id", &RequestId) ||
                RequestId.Size >= sizeof(Result->Info.ModelRequestId)) goto done;
            memcpy(Result->Info.ModelWaitKind, WaitKind.Data, WaitKind.Size);
            memcpy(Result->Info.ModelRequestId, RequestId.Data, RequestId.Size);
        }
    } else if (FieldCount == 38u) goto done;
    if (RequestBytes && (Kind != (uint64)MDO_AGENT_EVENT_MODEL_RETRY ||
        !MdoEventsValueUInt(Root, "model_request_bytes", &Result->Info.ModelRequestBytes))) goto done;
    const xvalue* Goal = xrtValueObjectGet(Root, XRT_STR_LITERAL("goal_continuation"));
    if (Goal && (Kind != XWORK_EVENT_AGENT_START || AgentDepth != 0u ||
        !xrtValueGetBool(Goal, &Result->Info.GoalContinuation))) goto done;
    const xvalue* GoalRun = xrtValueObjectGet(Root, XRT_STR_LITERAL("goal_host_run_id"));
    if (GoalRun) {
        xstrview Id;
        if ((Kind != XWORK_EVENT_AGENT_START && Kind != XWORK_EVENT_AGENT_DONE) || AgentDepth ||
            !xrtValueGetString(GoalRun, &Id) || !Id.Size ||
            Id.Size >= sizeof(Result->Info.GoalHostRunId) || memchr(Id.Data, 0, Id.Size)) goto done;
        memcpy(Result->Info.GoalHostRunId, Id.Data, Id.Size);
    }
    if ( QueueItemId.Size != 0u ) {
        size_t Index;
        for ( Index = 0u; Index < QueueItemId.Size; ++Index ) {
            unsigned char Byte = (unsigned char)QueueItemId.Data[Index];
            if ( !((Byte >= '0' && Byte <= '9') ||
                   (Byte >= 'a' && Byte <= 'f')) ) goto done;
        }
        memcpy(Result->Info.QueueItemId, QueueItemId.Data, 32u);
    }
    bool Receipt = MdoSessionIsProcessReceipt((xwork_event_kind)Kind, ToolName.Data);
    if (!Receipt && Json.Size > MDO_SESSION_EVENT_NORMAL_BYTES) goto done;
    Result->Text = MdoEventsCopy(Text, Receipt ? MDO_PROCESS_RECEIPT_BYTES : MDO_SESSION_EVENT_TEXT_LIMIT);
    Result->ToolName = MdoEventsCopy(ToolName, MDO_SESSION_EVENT_METADATA_LIMIT);
    Result->ToolCallId = MdoEventsCopy(ToolCallId,
        MDO_SESSION_EVENT_METADATA_LIMIT);
    Result->ArtifactPath = MdoEventsCopy(ArtifactPath,
        MDO_SESSION_EVENT_METADATA_LIMIT);
    Result->Model = MdoEventsCopy(Model, MDO_SESSION_EVENT_METADATA_LIMIT);
    Result->ModelId = MdoEventsCopy(ModelId,
        MDO_SESSION_IDENTITY_CAPACITY - 1u);
    if ( Result->Text == NULL || Result->ToolName == NULL ||
         Result->ToolCallId == NULL || Result->ArtifactPath == NULL ||
         Result->Model == NULL || Result->ModelId == NULL ) goto done;
    Result->Info.SchemaVersion = (uint32)Schema;
    Result->Info.Kind = (xwork_event_kind)Kind;
    Result->Info.AgentDepth = (uint32)AgentDepth;
    Result->Info.Effects = (xwork_tool_effects)Effects;
    Result->Info.TaskState = (uint32)TaskState;
    Result->Info.Text = Result->Text;
    Result->Info.ToolName = Result->ToolName;
    Result->Info.ToolCallId = Result->ToolCallId;
    Result->Info.ArtifactPath = Result->ArtifactPath;
    Result->Info.Model = Result->Model;
    Result->Info.ModelId = Result->ModelId;
    Ok = true;
done:
    xrtValueRelease(Root);
    if ( !Ok ) MdoEventsOwnedUnit(Result);
    return Ok;
}

bool MdoSessionsInternalEventVisit(const char* ProjectId, const char* SessionId,
    xstrview Json, MdoSessionEventVisitor Visitor, void* Data)
{
    MdoSessionEventOwned Event;
    bool Ok;
    if ( ProjectId == NULL || SessionId == NULL ) return false;
    Ok = MdoEventsParse(ProjectId, SessionId, Json, &Event);
    if ( Ok && Visitor != NULL ) Ok = Visitor(&Event.Info, Data);
    MdoEventsOwnedUnit(&Event);
    return Ok;
}

#include "event_reader.inc.c"
static bool MdoEventRecordContains(xstrview Record,const char* Text,size_t Length)
{
    if(!Length||Length>Record.Size)return false;
    const char* At = Record.Data;
    const char* End = Record.Data + Record.Size - Length + 1u;
    while (At < End) {
        At = (const char*)memchr(At, Text[0], (size_t)(End - At));
        if (!At) return false;
        if (!memcmp(At, Text, Length)) return true;
        ++At;
    }
    return false;
}

static bool MdoViewEpoch(MdoEventReader* Reader, char Output[65]);
static bool MdoViewCurrent(const char* Path,const MdoEventReader* Reader);
#include "conversation_turns.inc.c"

static bool MdoEventsScanLatestPath(const char* Project, const char* Session,
    const char* Path, uint64* Latest, bool* Incomplete)
{
    MdoEventReader* Reader = MdoEventReaderOpen(Path);
    uint64 LastNewline = 0u;
    bool Lost = false;
    bool Ok;
    if ( Reader == NULL ) return false;
    *Latest = MdoEventReaderLatest(Reader, Project, Session, &Lost);
    *Incomplete = Reader->Size != 0u &&
        (!MdoEventReaderNewline(Reader, Reader->Size, &LastNewline) ||
         LastNewline + 1u != Reader->Size);
    Ok = !Reader->Failed;
    MdoEventReaderClose(Reader);
    return Ok;
}

MdoSessionEventBridge* MdoSessionEventBridgeCreate(
    const char* ProjectId, const char* SessionId,
    MdoProjectLease* ProjectLease,
    xwork_event_fn UserEvent, void* UserEventData,
    void* UserOwnerData, xwork_agent_owner_retain_fn UserOwnerRetain,
    xwork_agent_owner_release_fn UserOwnerRelease, xwork_error* Error)
{
    MdoSessionEventBridge* Bridge;
    bool Exists = false;
    xfileinfo Info;
    uint64 Latest = 0u;
    bool Incomplete = false;
    char RuntimeLockPath[MDO_SESSION_PATH_CAPACITY];
    xworkErrorInit(Error);
    if ( ProjectLease == NULL ||
         !MdoEventsIdValid(ProjectId, MDO_PROJECT_ID_CAPACITY) ||
         !MdoEventsIdValid(SessionId, MDO_SESSION_ID_CAPACITY) ||
         ((UserOwnerRetain != NULL) != (UserOwnerRelease != NULL)) ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid session event bridge request");
        return NULL;
    }
    Bridge = (MdoSessionEventBridge*)xrtCalloc(1u, sizeof(*Bridge));
    if ( Bridge == NULL ) {
        MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot allocate the session event bridge");
        return NULL;
    }
    xrtAtomic32Init(&Bridge->Refs, 1u);
    Bridge->ProjectLease = MdoProjectLeaseRef(ProjectLease);
    if ( Bridge->ProjectLease == NULL ) {
        MdoEventsError(Error, XWORK_ERROR_LIMIT,
            "cannot retain the session project lease");
        goto fail;
    }
    Bridge->Lock = xrtMutexCreate();
    snprintf(Bridge->ProjectId, sizeof(Bridge->ProjectId), "%s", ProjectId);
    snprintf(Bridge->SessionId, sizeof(Bridge->SessionId), "%s", SessionId);
    Bridge->UserEvent = UserEvent;
    Bridge->UserEventData = UserEventData;
    Bridge->UserOwnerData = UserOwnerData;
    Bridge->UserOwnerRelease = UserOwnerRelease;
    if ( Bridge->Lock == NULL ||
         !MdoEventsPath(Bridge->Path, ProjectId, SessionId) ||
         !MdoEventsRuntimeLockPath(RuntimeLockPath, ProjectId, SessionId) )
        goto memory;
    if ( UserOwnerRetain != NULL ) {
        if ( !UserOwnerRetain(UserOwnerData) ) {
            MdoEventsError(Error, XWORK_ERROR_CONTEXT,
                "session callback owner is no longer retainable");
            goto fail;
        }
        Bridge->UserOwnerRetained = true;
    }
    Bridge->RuntimeLock = MdoHomeOpenWrite(RuntimeLockPath,
        XFILE_READ | XFILE_CREATE | XFILE_SYNC);
    if ( Bridge->RuntimeLock == NULL ) {
        MdoEventsXrtError(Error, "cannot open the session runtime lock");
        goto fail;
    }
    if ( !xrtFileLock(Bridge->RuntimeLock, XFILE_LOCK_EXCLUSIVE, false) ) {
        /* Two local readers can pass the active-session check together.
         * Contention here has the same retry/409 contract as an already
         * registered runtime. Do not consume a saved Continue. */
        if (xrtErrorKind(xrtGetError()) == XERR_AGAIN)
            MdoEventsError(Error, XWORK_ERROR_CONTEXT, MDO_SESSION_RUNTIME_BUSY_ERROR);
        else
            MdoEventsXrtError(Error, "cannot lock the session runtime");
        (void)xrtClose(Bridge->RuntimeLock);
        Bridge->RuntimeLock = NULL;
        goto fail;
    }
    if ( !MdoHomeExternalStat(Bridge->Path, &Exists, &Info) ) goto io;
    if ( Exists ) {
        if ( Info.Type != XFILE_TYPE_FILE ||
             (Info.Available & XFILE_INFO_SIZE) == 0u ||
             !MdoEventsScanLatestPath(ProjectId, SessionId, Bridge->Path,
                &Latest, &Incomplete) ) goto io;
        if ( Incomplete && !MdoEventsAppendBytes(Bridge->Path, "", 0u) )
            goto io;
    }
    if ( Latest == UINT64_MAX ) {
        MdoEventsError(Error, XWORK_ERROR_LIMIT,
            "session event identity space is exhausted");
        goto fail;
    }
    if (!MdoSessionsInternalEventNext(ProjectId,SessionId,Latest,&Bridge->NextEventId)) goto memory;
    Bridge->WatermarkAttached = true;
    return Bridge;
memory:
    MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
        "cannot allocate the session event bridge");
    goto fail;
io:
    MdoEventsXrtError(Error, "cannot inspect the session event journal");
fail:
    MdoSessionEventBridgeRelease(Bridge);
    return NULL;
}

/* Member sequence numbers belong to another ledger. Until an operation can
 * capture every participating ledger atomically, fail before changing any of
 * them instead of interpreting those numbers against the coordinator. */
static bool MdoEventsSingleLedger(const char* Project, const char* Session,
    const char* Data, size_t Size, xwork_error* Error)
{
    size_t Start = 0u;
    while (Start < Size) {
        const char* End = memchr(Data + Start, '\n', Size - Start);
        if (!End) break;
        size_t Length = (size_t)(End - Data - Start); MdoSessionEventOwned Entry;
        if (Length && Length <= MDO_SESSION_EVENT_RECORD_LIMIT &&
            MdoEventsParse(Project, Session, xrtStrViewN(Data + Start, Length), &Entry)) {
            bool Member = Entry.Info.AgentDepth == 0u && Entry.Info.Source.Member[0];
            MdoEventsOwnedUnit(&Entry);
            if (Member) {
                MdoEventsError(Error, XWORK_ERROR_CONTEXT, MDO_SESSION_MEMBER_HISTORY_ERROR);
                return false;
            }
        } else xrtClearError();
        Start += Length + 1u;
    }
    return true;
}
bool MdoSessionEventBridgeSingleLedger(MdoSessionEventBridge* Bridge, xwork_error* Error)
{
    if(!Bridge)return false;
    bool Ok=true;xstrview Record;
    xrtMutexLock(Bridge->Lock);
    MdoEventReader* Reader=MdoEventReaderOpen(Bridge->Path);
    if(!Reader)Ok=false;
    while(Ok&&MdoEventReaderNext(Reader,&Record)){
        /* Escaped JSON property names must retain the full parser path. */
        if(!MdoEventRecordContains(Record,"\"source\"",8u) &&
            !memchr(Record.Data,'\\',Record.Size))continue;
        MdoSessionEventOwned Entry;
        if(MdoEventsParse(Bridge->ProjectId,Bridge->SessionId,Record,&Entry)){
            bool Member=!Entry.Info.AgentDepth&&Entry.Info.Source.Member[0];
            MdoEventsOwnedUnit(&Entry);
            if(Member){MdoEventsError(Error,XWORK_ERROR_CONTEXT,MDO_SESSION_MEMBER_HISTORY_ERROR);Ok=false;}
        }else xrtClearError();
    }
    if(!Reader||(Reader&&Reader->Failed)){MdoEventsXrtError(Error,"cannot inspect the conversation's ledger ownership");Ok=false;}
    MdoEventReaderClose(Reader);xrtMutexUnlock(Bridge->Lock);return Ok;
}

/* Forks are prepared before the child Agent is published. Rebuild the UI
 * journal under the child's identity, keeping only completed source runs
 * before the requested user-message boundary. The result is published in one
 * atomic write, without discarding an older prefix to meet a byte quota. */
bool MdoSessionEventBridgeClonePrefix(MdoSessionEventBridge* Bridge,
    const char* SourceProjectId, const char* SourceSessionId,
    uint64 ThroughSequence, const xllm_session* Fork, bool RequireTurnEnd, xwork_error* Error)
{
    char SourcePath[MDO_SESSION_PATH_CAPACITY];
    char* Source = NULL;
    char* Output = NULL;
    size_t SourceSize = 0u;
    size_t OutputSize = 0u;
    size_t Capacity = 0u;
    size_t Start = 0u;
    uint64 LastSourceEventId = 0u;
    bool FoundTurnEnd = false;
    xfileinfo Info;
    bool Exists = false;
    bool Ok = false;
    xworkErrorInit(Error);
    if ( Bridge == NULL || Bridge->NextEventId != 1u ||
         !MdoEventsIdValid(SourceProjectId, MDO_PROJECT_ID_CAPACITY) ||
         !MdoEventsIdValid(SourceSessionId, MDO_SESSION_ID_CAPACITY) ||
         !MdoEventsPath(SourcePath, SourceProjectId, SourceSessionId) ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid event journal fork request");
        return false;
    }
    if ( ThroughSequence == 0u ) return true;
    xllm_session_entry_view Tail = {0};
    Tail.iSize = sizeof(Tail);
    if ( !Fork || !xllmSessionEntryCount(Fork) ||
         !xllmSessionEntryAt(Fork,xllmSessionEntryCount(Fork)-1u,&Tail) ||
         Tail.uSequence != ThroughSequence ) goto boundary;
    if ( !MdoHomeExternalStat(SourcePath, &Exists, &Info) ) goto io;
    if ( !Exists ) {
        if ( RequireTurnEnd ) goto boundary;
        return true;
    }
    if ( Info.Type != XFILE_TYPE_FILE ||
         (Info.Available & XFILE_INFO_SIZE) == 0u ||
         !MdoEventsRead(SourcePath, &Source, &SourceSize) ) goto io;
    if ( RequireTurnEnd && !MdoEventsSingleLedger(SourceProjectId,
            SourceSessionId, Source, SourceSize, Error) ) goto done;
    while ( Start < SourceSize ) {
        const char* End = (const char*)memchr(Source + Start, '\n',
            SourceSize - Start);
        MdoSessionEventOwned Entry;
        xwork_event Event;
        char* Json = NULL;
        size_t JsonSize = 0u;
        size_t Length;
        size_t Needed;
        if ( End == NULL ) break;
        Length = (size_t)(End - (Source + Start));
        if ( Length == 0u || Length > MDO_SESSION_EVENT_RECORD_LIMIT ||
             !MdoEventsParse(SourceProjectId, SourceSessionId,
                xrtStrViewN(Source + Start, Length), &Entry) ) {
            xrtClearError();
            Start += Length + 1u;
            continue;
        }
        Start += Length + 1u;
        if ( Entry.Info.EventId <= LastSourceEventId ) {
            MdoEventsOwnedUnit(&Entry);
            continue;
        }
        LastSourceEventId = Entry.Info.EventId;
        if ( Entry.Info.Kind == XWORK_EVENT_AGENT_START &&
             Entry.Info.AgentDepth == 0u &&
             Entry.Info.UserMessageSequence > ThroughSequence ) {
            FoundTurnEnd = Entry.Info.UserMessageSequence == ThroughSequence + 1u;
            MdoEventsOwnedUnit(&Entry);
            break;
        }
        /* One user prompt can contain many model turns. Do not project
         * later turns of the same run into an earlier branch. */
        if ( !Entry.Info.AgentDepth && Entry.Info.AgentTurn &&
             (Entry.Info.AgentTurn > Tail.uTurn ||
              (Entry.Info.AgentTurn == Tail.uTurn && Tail.pMessage->eRole == XLLM_ROLE_USER &&
               Entry.Info.Kind != XWORK_EVENT_AGENT_START)) ) {
            MdoEventsOwnedUnit(&Entry);
            break;
        }
        if ( OutputSize == 0u && Entry.Info.EventId > 1u )
            Bridge->NextEventId = Entry.Info.EventId;
        if ( Bridge->NextEventId == UINT64_MAX ) {
            MdoEventsOwnedUnit(&Entry);
            MdoEventsError(Error, XWORK_ERROR_LIMIT,
                "fork event identity space is exhausted");
            goto done;
        }
        if ( Entry.Info.Kind == XWORK_EVENT_AGENT_START &&
             Entry.Info.AgentDepth == 0u &&
             !MdoSessionAttachmentEventClone(SourceProjectId,
                SourceSessionId, Entry.Info.EventId, Bridge->ProjectId,
                Bridge->SessionId, Bridge->NextEventId,
                Entry.Info.RunId) ) {
            MdoEventsOwnedUnit(&Entry);
            MdoEventsXrtError(Error,
                "cannot copy retained images into the fork session");
            goto done;
        }
        memset(&Event, 0, sizeof(Event));
        Event.eKind = Entry.Info.Kind;
        Event.uAgentTurn = Entry.Info.AgentTurn;
        Event.uUserMessageSequence = Entry.Info.UserMessageSequence;
        Event.uAgentDepth = Entry.Info.AgentDepth;
        Event.uEventId = Entry.Info.SourceEventId;
        Event.iOccurredAtUs = Entry.Info.OccurredAt;
        Event.uAgentId = Entry.Info.AgentId;
        Event.uRunId = Entry.Info.RunId;
        Event.uTaskId = Entry.Info.TaskId;
        Event.uArtifactId = Entry.Info.ArtifactId;
        Event.uParentRunId = Entry.Info.ParentRunId;
        Event.uDelegationId = Entry.Info.DelegationId;
        Event.uParentAgentTurn = Entry.Info.ParentAgentTurn;
        Event.uEffects = Entry.Info.Effects;
        Event.eTaskState = Entry.Info.TaskState;
        Event.uTaskRevision = Entry.Info.TaskRevision;
        /* A fork copies observations as recorded. Never infer their basis
         * from the new branch's live window or its current settings. */
        if (Entry.Info.ContextAvailable) {
            xllm_session_stats* Stats=&Event.tSessionStats;
            Stats->uContextWindowTokens=Entry.Info.ContextWindowTokens;
            Stats->bFillExactValid=Entry.Info.ContextExact;
            Stats->uFillExact=Entry.Info.ContextFillTokens;
            Stats->uIncrementMax=Entry.Info.ContextGrowthTokens;
            Stats->uDemandTokens=Entry.Info.ContextInputTokens;
            Stats->uInputBudgetTokens=Entry.Info.ContextInputBudgetTokens;
            Stats->uCompactThresholdTokens=Entry.Info.ContextCompactThresholdTokens;
            Stats->uActiveTokens=Entry.Info.ContextActiveTokens;
            Stats->uToolTokens=Entry.Info.ContextToolTokens;
            Event.tCompactionQuality.uSummaryTokens=Entry.Info.ContextSummaryTokens;
        }
        Event.tUsage.uReported = Entry.Info.UsageReported;
        Event.tUsage.uInputTokens = Entry.Info.InputTokens;
        Event.tUsage.uOutputTokens = Entry.Info.OutputTokens;
        Event.tUsage.uTotalTokens = Entry.Info.TotalTokens;
        Event.tUsage.uCachedInputTokens = Entry.Info.CachedInputTokens;
        Event.tUsage.uCacheWriteTokens = Entry.Info.CacheWriteTokens;
        Event.tUsage.uReasoningTokens = Entry.Info.ReasoningTokens;
        Event.bSuccess = Entry.Info.Success;
        Event.bEffectApplied = Entry.Info.EffectApplied;
        Event.bTextTruncated = Entry.Info.TextTruncated;
        Event.sText = Entry.Info.Text;
        Event.iTextLength = strlen(Entry.Info.Text);
        Event.sToolName = Entry.Info.ToolName;
        Event.sToolCallId = Entry.Info.ToolCallId;
        char Artifact[MDO_SESSION_BACKUP_PATH_CAPACITY];
        if ( Entry.Info.ArtifactPath[0] ) {
            if (!MdoBackupArtifactRelative(xrtStrView(Entry.Info.ArtifactPath), Artifact)) {
                MdoEventsOwnedUnit(&Entry);
                goto io;
            }
            Event.sArtifactPath = Artifact;
        }
        Event.sModel = Entry.Info.Model;
        Event.sProviderRequestId = Entry.Info.ModelRequestId; Event.sFinishReason = Entry.Info.ModelFinishReason;
        Event.iResponseToolCallCount = Entry.Info.ModelToolCallCount; Event.uHttpStatus = Entry.Info.ModelHttpStatus;
        Event.tDiagnostics.uAttemptCount = Entry.Info.ModelAttempts;
        Event.tDiagnostics.uTimeToFirstByteMs = Entry.Info.ModelFirstByteMs;
        Event.tDiagnostics.uFirstTokenMs = Entry.Info.ModelFirstTokenMs;
        Event.tDiagnostics.uTotalDurationMs = Entry.Info.ModelRequestDurationMs;
        if (Entry.Info.Kind == MDO_AGENT_EVENT_MODEL_RETRY) {
            Event.sProviderCode = Entry.Info.ModelErrorKind;
            Event.sFinishReason = Entry.Info.ModelWaitKind;
            Event.sProviderRequestId = Entry.Info.ModelRequestId;
            Event.uHttpStatus = Entry.Info.ModelHttpStatus;
            Event.tDiagnostics.uAttemptCount = Entry.Info.ModelAttempts;
            Event.tDiagnostics.uRetryAfterMs = Entry.Info.ModelRetryAfterMs;
            Event.tDiagnostics.uRequestBytes = Entry.Info.ModelRequestBytes;
        }
        Bridge->Estimate = Entry.Info.InputEstimate;
        Json = MdoEventsRecordWithHistory(Bridge, Bridge->NextEventId, &Event,
            Entry.Info.ModelId, Entry.Info.ContextWindowTokens, &Entry.Info.Source, &JsonSize,&Entry.Info);
        memset(&Bridge->Estimate,0,sizeof(Bridge->Estimate));
        MdoEventsOwnedUnit(&Entry);
        if ( Json == NULL ) {
            MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
                "cannot serialize the fork event journal");
            goto done;
        }
        if ( OutputSize > SIZE_MAX - JsonSize - 1u ) {
            xrtFree(Json);
            MdoEventsError(Error, XWORK_ERROR_LIMIT,
                "fork event journal exceeds its bounded copy limit");
            goto done;
        }
        Needed = OutputSize + JsonSize + 1u;
        if ( Needed > Capacity ) {
            size_t Next = Capacity != 0u ? Capacity : 4096u;
            char* NewOutput;
            while ( Next < Needed ) {
                if ( Next > SIZE_MAX / 2u ) { Next = Needed; break; }
                Next *= 2u;
            }
            NewOutput = (char*)xrtRealloc(Output, Next);
            if ( NewOutput == NULL ) {
                xrtFree(Json);
                MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
                    "cannot allocate the fork event journal");
                goto done;
            }
            Output = NewOutput;
            Capacity = Next;
        }
        memcpy(Output + OutputSize, Json, JsonSize);
        OutputSize += JsonSize;
        Output[OutputSize++] = '\n';
        ++Bridge->NextEventId;
        xrtFree(Json);
    }
    if ( RequireTurnEnd && (!FoundTurnEnd || !OutputSize) ) goto boundary;
    if ( OutputSize != 0u &&
         !MdoHomeAtomicWrite(Bridge->Path, Output, OutputSize, false) )
        goto io;
    if ( OutputSize != 0u ) {
        MdoSessionEventTrimPlan Projection;
        memset(&Projection, 0, sizeof(Projection));
        Projection.Bridge = Bridge;
        Projection.Data = Output;
        Projection.Keep = OutputSize;
        Projection.NextEventId = Bridge->NextEventId;
        if ( !MdoSessionEventTrimReconcileTodo(&Projection, Error) )
            goto done;
    }
    Ok = true;
    goto done;
boundary:
    MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
        "a historical fork must end at a completed turn");
    goto done;
io:
    MdoEventsXrtError(Error, "cannot clone the session event journal");
done:
    xrtFree(Output);
    xrtFree(Source);
    return Ok;
}

static bool MdoEventsMessageMatches(MdoSessionEventBridge* Bridge,
    const char* Data, size_t Size, uint64 SourceEventId, uint64 Sequence)
{
    size_t Start = 0u;
    bool Found = false;
    while ( Start < Size ) {
        const char* End = (const char*)memchr(Data + Start, '\n', Size - Start);
        MdoSessionEventOwned Entry;
        size_t Length;
        if ( End == NULL ) break;
        Length = (size_t)(End - (Data + Start));
        if ( Length != 0u && Length <= MDO_SESSION_EVENT_RECORD_LIMIT &&
             MdoEventsParse(Bridge->ProjectId, Bridge->SessionId,
                xrtStrViewN(Data + Start, Length), &Entry) ) {
            if ( Entry.Info.EventId == SourceEventId ) {
                bool Matches = !Found &&
                    Entry.Info.Kind == XWORK_EVENT_AGENT_START &&
                    Entry.Info.AgentDepth == 0u &&
                    Entry.Info.UserMessageSequence == Sequence;
                MdoEventsOwnedUnit(&Entry);
                if ( !Matches ) return false;
                Found = true;
            } else MdoEventsOwnedUnit(&Entry);
        } else xrtClearError();
        Start += Length + 1u;
    }
    return Found;
}

MdoSessionEventTrimPlan* MdoSessionEventTrimPrepare(
    MdoSessionEventBridge* Bridge, uint64 ThroughSequence, bool Clear,
    uint64 SourceEventId, bool* MessageChanged, xwork_error* Error)
{
    MdoSessionEventTrimPlan* Plan = NULL;
    char* Data = NULL;
    size_t Size = 0u;
    size_t Start = 0u;
    size_t Keep = 0u;
    uint64 LastEventId = 0u;
    bool SawUnsequencedStart = false;
    bool HaveRunBoundary = false;
    bool Exists = false;
    xfileinfo Info;
    xworkErrorInit(Error);
    if ( MessageChanged != NULL ) *MessageChanged = false;
    if ( Bridge == NULL || (SourceEventId != 0u &&
            (Clear || ThroughSequence == UINT64_MAX)) ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "an active event bridge is required to trim history");
        return NULL;
    }
    Plan = (MdoSessionEventTrimPlan*)xrtCalloc(1u, sizeof(*Plan));
    if ( Plan == NULL || !MdoSessionEventBridgeRef(Bridge) ) goto memory;
    Plan->Bridge = Bridge;
    Plan->Clear = Clear || ThroughSequence == 0u;
    if ( Plan->Clear ) Plan->RemovedFromEventId = 1u;
    xrtMutexLock(Bridge->Lock);
    Plan->NextEventId = Bridge->NextEventId;
    if ( !MdoHomeExternalStat(Bridge->Path, &Exists, &Info) ||
         (Exists && (Info.Type != XFILE_TYPE_FILE ||
          (Info.Available & XFILE_INFO_SIZE) == 0u ||
          !MdoEventsRead(Bridge->Path, &Data, &Size))) ) goto io;
    if (!MdoEventsSingleLedger(Bridge->ProjectId, Bridge->SessionId, Data, Size, Error)) goto fail;
    /* Validate against the unmodified journal, including a first-message edit
     * whose trim plan is Clear. Manager serialization spans this check and the
     * mutation, so another history edit cannot replace the source in between. */
    if ( SourceEventId != 0u && !MdoEventsMessageMatches(Bridge,
            Data, Size, SourceEventId, ThroughSequence + 1u) ) {
        if ( MessageChanged != NULL ) *MessageChanged = true;
        MdoEventsError(Error, XWORK_ERROR_CONTEXT,
            "the original message changed; reload before editing or retrying");
        goto fail;
    }
    while ( !Plan->Clear && Start < Size ) {
        const char* End = (const char*)memchr(Data + Start, '\n',
            Size - Start);
        MdoSessionEventOwned Entry;
        size_t Length;
        if ( End == NULL ) break;
        Length = (size_t)(End - (Data + Start));
        if ( Length == 0u || Length > MDO_SESSION_EVENT_RECORD_LIMIT ||
             !MdoEventsParse(Bridge->ProjectId, Bridge->SessionId,
                xrtStrViewN(Data + Start, Length), &Entry) ) {
            xrtClearError();
            HaveRunBoundary = false;
            Start += Length + 1u;
            continue;
        }
        if ( Entry.Info.EventId <= LastEventId ) {
            MdoEventsOwnedUnit(&Entry);
            HaveRunBoundary = false;
            Start += Length + 1u;
            continue;
        }
        LastEventId = Entry.Info.EventId;
        if ( Entry.Info.Kind == XWORK_EVENT_AGENT_START &&
             Entry.Info.AgentDepth == 0u ) {
            HaveRunBoundary = true;
            if ( Entry.Info.UserMessageSequence == 0u )
                SawUnsequencedStart = true;
            if ( Entry.Info.UserMessageSequence > ThroughSequence ) {
                Plan->RemovedFromEventId = Entry.Info.EventId;
                MdoEventsOwnedUnit(&Entry);
                break;
            }
        }
        if ( Entry.Info.Kind == MDO_SESSION_EVENT_HISTORY_TRUNCATED )
            HaveRunBoundary = true;
        /* A bounded journal may start halfway through a removed run. Events
         * before the first top-level start have no reliable ledger boundary. */
        if ( !HaveRunBoundary ) {
            MdoEventsOwnedUnit(&Entry);
            Start += Length + 1u;
            continue;
        }
        MdoEventsOwnedUnit(&Entry);
        memmove(Data + Keep, Data + Start, Length + 1u);
        Keep += Length + 1u;
        Start += Length + 1u;
    }
    /* Old journals cannot identify an exact message boundary. Hiding their
     * projection is safer than showing messages removed from the ledger. */
    if ( Plan->Clear || SawUnsequencedStart ) {
        Keep = 0u;
        Plan->RemovedFromEventId = 1u;
    }
    Plan->Data = Data;
    Plan->Keep = Keep;
    Plan->Changed = Plan->Clear || Keep != Size;
    if ( Plan->Changed && Plan->RemovedFromEventId == 0u )
        Plan->RemovedFromEventId = 1u;
    xrtMutexUnlock(Bridge->Lock);
    return Plan;
io:
    MdoEventsXrtError(Error, "cannot read the session event journal");
    goto fail;
memory:
    MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
        "cannot allocate the event trim plan");
    MdoSessionEventTrimPlanRelease(Plan);
    return NULL;
fail:
    xrtMutexUnlock(Bridge->Lock);
    xrtFree(Data);
    MdoSessionEventTrimPlanRelease(Plan);
    return NULL;
}

bool MdoSessionEventTrimApply(MdoSessionEventTrimPlan* Plan,
    xwork_error* Error)
{
    MdoSessionEventBridge* Bridge;
    xwork_event Marker;
    char* Json = NULL;
    char* Output = NULL;
    size_t JsonSize = 0u;
    size_t Keep;
    size_t Total;
    bool Ok = false;
    xworkErrorInit(Error);
    if ( Plan == NULL || Plan->Bridge == NULL ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "an event trim plan is required");
        return false;
    }
    Bridge = Plan->Bridge;
    if ( !Plan->Changed ) return true;
    xrtMutexLock(Bridge->Lock);
    if ( Bridge->NextEventId != Plan->NextEventId ||
         Bridge->NextEventId == UINT64_MAX ) {
        MdoEventsError(Error, XWORK_ERROR_CONTEXT,
            "the event journal changed during history maintenance");
        goto done;
    }
    memset(&Marker, 0, sizeof(Marker));
    Marker.eKind = MDO_SESSION_EVENT_HISTORY_TRUNCATED;
    /* Synthetic markers use source_event_id as the first discarded UI ID.
     * This lets sidecar repair recognize a prior partial mutation on retry. */
    Marker.uEventId = Plan->RemovedFromEventId;
    Marker.iOccurredAtUs = MdoUtcUs();
    Marker.bSuccess = true;
    Marker.sText = Plan->Clear ? "会话历史已清空" : "会话历史已截断";
    Marker.iTextLength = strlen(Marker.sText);
    Json = MdoEventsRecord(Bridge, Bridge->NextEventId,
        &Marker, "", 0u, NULL, &JsonSize);
    if ( Json == NULL || Plan->Keep > SIZE_MAX - JsonSize - 1u ) {
        MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot serialize the history boundary");
        goto done;
    }
    Keep = Plan->Keep;
    Total = Keep + JsonSize + 1u;
    Output = (char*)xrtMalloc(Total);
    if ( Output == NULL ) {
        MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
            "cannot allocate the trimmed event journal");
        goto done;
    }
    if ( Keep != 0u ) memcpy(Output, Plan->Data, Keep);
    memcpy(Output + Keep, Json, JsonSize);
    Output[Keep + JsonSize] = '\n';
    if ( !MdoHomeAtomicWrite(Bridge->Path, Output, Total, false) ) {
        MdoEventsXrtError(Error, "cannot publish the trimmed event journal");
        goto done;
    }
    Plan->Keep = Keep;
    ++Bridge->NextEventId;
    Ok = true;
done:
    xrtFree(Output);
    xrtFree(Json);
    xrtMutexUnlock(Bridge->Lock);
    return Ok;
}

/* The todo sidecar is a projection of a successful main-Agent tool event.
 * Rebuild it from the retained journal when its source event was removed.
 * A bounded journal may have evicted an older valid source; preserve that
 * sidecar unless a history marker explicitly invalidates its event ID. */
bool MdoSessionEventTrimReconcileTodo(MdoSessionEventTrimPlan* Plan,
    xwork_error* Error)
{
    xvalue* Stored = NULL;
    uint64 StoredId = 0u;
    uint64 FirstId = 0u;
    uint64 LatestTodoId = 0u;
    char* LatestTodoText = NULL;
    size_t LatestTodoSize = 0u;
    size_t Start = 0u;
    bool StoredFound = false;
    bool Stale;
    bool Ok = false;
    xworkErrorInit(Error);
    if ( Plan == NULL || Plan->Bridge == NULL ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "an event trim plan is required to reconcile the plan");
        return false;
    }
    if ( !MdoSessionTodoLoad(Plan->Bridge->ProjectId,
            Plan->Bridge->SessionId, &Stored) ||
         !MdoEventsValueUInt(Stored, "event_id", &StoredId) ) {
        MdoEventsError(Error, XWORK_ERROR_IO,
            "cannot read the session plan projection");
        goto done;
    }
    Stale = Plan->Clear ||
        (Plan->RemovedFromEventId != 0u &&
         StoredId >= Plan->RemovedFromEventId &&
         StoredId < Plan->NextEventId);
    while ( Start < Plan->Keep ) {
        const char* End = (const char*)memchr(Plan->Data + Start, '\n',
            Plan->Keep - Start);
        MdoSessionEventOwned Entry;
        size_t Length;
        if ( End == NULL ) goto malformed;
        Length = (size_t)(End - (Plan->Data + Start));
        if ( Length == 0u || Length > MDO_SESSION_EVENT_RECORD_LIMIT ||
             !MdoEventsParse(Plan->Bridge->ProjectId,
                Plan->Bridge->SessionId,
                xrtStrViewN(Plan->Data + Start, Length), &Entry) )
            goto malformed;
        if ( FirstId == 0u ) FirstId = Entry.Info.EventId;
        if ( StoredId != 0u && Entry.Info.EventId == StoredId )
            StoredFound = true;
        if ( StoredId != 0u &&
             Entry.Info.Kind == MDO_SESSION_EVENT_HISTORY_TRUNCATED &&
             StoredId < Entry.Info.EventId &&
             StoredId >= (Entry.Info.SourceEventId != 0u ?
                Entry.Info.SourceEventId : 1u) ) Stale = true;
        if ( Entry.Info.Kind == XWORK_EVENT_TOOL_DONE &&
             Entry.Info.Success && Entry.Info.AgentDepth == 0u &&
             MdoSessionsIsTodoTool(Entry.ToolName) &&
             !Entry.Info.TextTruncated ) {
            size_t TextSize = strlen(Entry.Text);
            char* Copy = (char*)xrtMalloc(TextSize + 1u);
            if ( Copy == NULL ) {
                MdoEventsOwnedUnit(&Entry);
                MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
                    "cannot retain the previous session plan");
                goto done;
            }
            memcpy(Copy, Entry.Text, TextSize + 1u);
            xrtFree(LatestTodoText);
            LatestTodoText = Copy;
            LatestTodoSize = TextSize;
            LatestTodoId = Entry.Info.EventId;
        }
        MdoEventsOwnedUnit(&Entry);
        Start += Length + 1u;
    }
    if ( StoredId != 0u && !StoredFound &&
         (FirstId == 0u || StoredId >= FirstId) ) Stale = true;
    if ( Stale || LatestTodoId > StoredId ) {
        if ( LatestTodoId != 0u ) {
            xwork_event Event;
            memset(&Event, 0, sizeof(Event));
            Event.eKind = XWORK_EVENT_TOOL_DONE;
            Event.bSuccess = true;
            Event.sToolName = "todo";
            Event.sText = LatestTodoText;
            Event.iTextLength = LatestTodoSize;
            Ok = MdoSessionTodoProject(Plan->Bridge->ProjectId,
                Plan->Bridge->SessionId, LatestTodoId, &Event);
        } else Ok = StoredId == 0u ||
            MdoSessionTodoReset(Plan->Bridge->ProjectId,
                Plan->Bridge->SessionId);
        if ( !Ok ) MdoEventsError(Error, XWORK_ERROR_IO,
            "cannot publish the reconciled session plan");
    } else Ok = true;
    goto done;
malformed:
    MdoEventsError(Error, XWORK_ERROR_IO,
        "the retained event journal is malformed");
done:
    xrtFree(LatestTodoText);
    xrtValueRelease(Stored);
    return Ok;
}

void MdoSessionEventTrimPlanRelease(MdoSessionEventTrimPlan* Plan)
{
    if ( Plan == NULL ) return;
    xrtFree(Plan->Data);
    MdoSessionEventBridgeRelease(Plan->Bridge);
    xrtFree(Plan);
}

bool MdoSessionEventBridgeRef(void* Value)
{
    MdoSessionEventBridge* Bridge = (MdoSessionEventBridge*)Value;
    uint32 Refs;
    if ( Bridge == NULL ) return false;
    Refs = xrtAtomic32Load(&Bridge->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 Expected = Refs;
        if ( Refs == 0u || Refs == UINT32_MAX ) return false;
        if ( xrtAtomic32CompareExchange(&Bridge->Refs, &Expected, Refs + 1u,
                XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) ) return true;
        Refs = Expected;
    }
}

void MdoSessionEventBridgeRelease(void* Value)
{
    MdoSessionEventBridge* Bridge = (MdoSessionEventBridge*)Value;
    uint32 Previous;
    if ( Bridge == NULL ) return;
    Previous = xrtAtomic32FetchSub(&Bridge->Refs, 1u, XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    /* Terminal callbacks already commit complete events. Owner loss discards
     * the unfinished tail without writing a partial event to the journal. */
    MdoEventsStreamDiscard(Bridge);
    if (Bridge->WatermarkAttached)
        MdoSessionsInternalEventDetach(Bridge->ProjectId,Bridge->SessionId);
    if ( Bridge->RuntimeLock != NULL ) {
        (void)xrtFileUnlock(Bridge->RuntimeLock);
        (void)xrtClose(Bridge->RuntimeLock);
    }
    if ( Bridge->Registered )
        MdoSessionsInternalActiveRelease(Bridge->ProjectId, Bridge->SessionId);
    if ( Bridge->UserOwnerRetained && Bridge->UserOwnerRelease != NULL )
        Bridge->UserOwnerRelease(Bridge->UserOwnerData);
    if ( Bridge->Lock != NULL ) xrtMutexDestroy(Bridge->Lock);
    MdoProjectLeaseRelease(Bridge->ProjectLease);
    memset(Bridge, 0, sizeof(*Bridge));
    xrtFree(Bridge);
}

void MdoSessionEventBridgeSetRegistered(MdoSessionEventBridge* Bridge)
{
    if ( Bridge != NULL ) Bridge->Registered = true;
}

bool MdoSessionEventBridgeSetProfile(MdoSessionEventBridge* Bridge,
    const char* ModelId, uint64 ContextWindowTokens)
{
    size_t Size;
    if ( Bridge == NULL || ModelId == NULL || ContextWindowTokens == 0u )
        return false;
    Size = strlen(ModelId);
    if ( Size == 0u || Size >= sizeof(Bridge->ModelId) ||
         !xrtUtf8Valid(xrtStrViewN(ModelId, Size), NULL) ) return false;
    xrtMutexLock(Bridge->Lock);
    memcpy(Bridge->ModelId, ModelId, Size + 1u);
    Bridge->ContextWindowTokens = ContextWindowTokens;
    xrtMutexUnlock(Bridge->Lock);
    return true;
}

bool MdoSessionEventBridgeSetSource(MdoSessionEventBridge* Bridge,const MdoSessionEventSource* Source){
    if(!Bridge||!Source)return false;
    xrtMutexLock(Bridge->Lock);
    Bridge->Source=*Source;
    xrtMutexUnlock(Bridge->Lock);
    return true;
}
bool MdoSessionEventBridgePendingSet(MdoSessionEventBridge* Bridge,
    uint64 RunId, const char Ids[4][33], size_t Count,
    bool EmptyPrompt, const char* QueueItemId)
{
    bool Ok;
    size_t Index;
    if ( Bridge == NULL || RunId == 0u || Count > 4u ||
         (EmptyPrompt && Count == 0u) ||
         (Count != 0u && Ids == NULL) ) return false;
    if ( QueueItemId != NULL ) {
        if ( strlen(QueueItemId) != 32u ) return false;
        for ( Index = 0u; Index < 32u; ++Index ) {
            unsigned char Byte = (unsigned char)QueueItemId[Index];
            if ( !((Byte >= '0' && Byte <= '9') ||
                   (Byte >= 'a' && Byte <= 'f')) ) return false;
        }
    }
    xrtMutexLock(Bridge->Lock);
    Ok = true;
    Bridge->PendingRunId = RunId;
    Bridge->PendingCount = Count;
    Bridge->PendingEmptyPrompt = EmptyPrompt;
    memset(Bridge->PendingIds, 0, sizeof(Bridge->PendingIds));
    memset(Bridge->PendingQueueItemId, 0,
        sizeof(Bridge->PendingQueueItemId));
    if ( QueueItemId != NULL )
        memcpy(Bridge->PendingQueueItemId, QueueItemId, 32u);
    if ( Count != 0u )
        memcpy(Bridge->PendingIds, Ids, Count * sizeof(Ids[0]));
    xrtMutexUnlock(Bridge->Lock);
    return Ok;
}

void MdoSessionEventBridgeGoalMark(MdoSessionEventBridge* Bridge, uint64 RunId,
    const char* ManagedRunId, bool Continuation)
{
    if (!Bridge) return;
    xrtMutexLock(Bridge->Lock);
    Bridge->GoalRunId = RunId;
    Bridge->GoalContinuation = Continuation;
    snprintf(Bridge->GoalHostRunId, sizeof(Bridge->GoalHostRunId), "%s", ManagedRunId);
    xrtMutexUnlock(Bridge->Lock);
}

void MdoSessionEventBridgePendingClear(MdoSessionEventBridge* Bridge,
    uint64 RunId)
{
    if ( Bridge == NULL || RunId == 0u ) return;
    xrtMutexLock(Bridge->Lock);
    if ( Bridge->PendingRunId == RunId ) {
        Bridge->PendingRunId = 0u;
        Bridge->PendingCount = 0u;
        Bridge->PendingEmptyPrompt = false;
        memset(Bridge->PendingIds, 0, sizeof(Bridge->PendingIds));
        memset(Bridge->PendingQueueItemId, 0,
            sizeof(Bridge->PendingQueueItemId));
    }
    xrtMutexUnlock(Bridge->Lock);
}

bool MdoSessionEventBridgeOnEvent(void* Value, const xwork_event* Event)
{
    return MdoSessionEventBridgeMeasured(Value, Event, NULL, NULL);
}

bool MdoSessionEventBridgeMeasured(void* Value, const xwork_event* Event,
    const MdoModelInputEstimate* Estimate, const MdoRetryTrace* Retry)
{
    MdoSessionEventBridge* Bridge = (MdoSessionEventBridge*)Value;
    MdoSessionDataLease* DataLease;
    xwork_event UserEvent;
    bool Ok;
    if ( Bridge == NULL || Event == NULL ) return false;
    DataLease = MdoSessionDataAcquire(Bridge->ProjectId, Bridge->SessionId,
        MDO_SESSION_DATA_WRITE, NULL);
    if ( DataLease == NULL ) { xrtSetErrorKind(XERR_IO); return false; }
    UserEvent = *Event;
    xrtMutexLock(Bridge->Lock);
    Ok = MdoEventsStreamDelta(Event) || MdoEventsStreamFinish(Bridge, Event);
    if ( Ok && Event->eKind == XWORK_EVENT_AGENT_START &&
         Event->uAgentDepth == 0u ) {
        const size_t Count = Bridge->PendingRunId == Event->uRunId ?
            Bridge->PendingCount : 0u;
        /* xwork's diagnostic start text may contain an image placeholder.
         * Persist the actual empty submission for display, edit, retry and
         * export. Run-bound intent distinguishes it from literal user text;
         * the original runtime event and model message remain untouched. */
        if ( Count != 0u && Bridge->PendingEmptyPrompt ) {
            UserEvent.sText = "";
            UserEvent.iTextLength = 0u;
            UserEvent.bTextTruncated = false;
        }
        Ok = MdoSessionAttachmentEventWrite(Bridge->ProjectId,
            Bridge->SessionId, Bridge->NextEventId, Event->uRunId,
            Bridge->PendingIds, Count);
    }
    if (Estimate) Bridge->Estimate = *Estimate;
    Bridge->Retry=Retry;
    if ( Ok ) Ok = MdoEventsStreamAppend(Bridge, &UserEvent);
    Bridge->Retry=NULL;
    if (Estimate) memset(&Bridge->Estimate,0,sizeof(Bridge->Estimate));
    if ( Ok && Event->eKind == XWORK_EVENT_AGENT_START && !Event->uAgentDepth )
        (void)MdoSessionRecordActivity(Bridge->ProjectId, Bridge->SessionId,
            Event->uUserMessageSequence != 0u &&
                (!Bridge->GoalContinuation || Bridge->GoalRunId != Event->uRunId),
            MDO_SESSION_OUTCOME_NONE);
    if ( Ok && Event->eKind == XWORK_EVENT_AGENT_START &&
         Event->uAgentDepth == 0u &&
         Bridge->PendingRunId == Event->uRunId ) {
        Bridge->PendingRunId = 0u;
        Bridge->PendingCount = 0u;
        Bridge->PendingEmptyPrompt = false;
        memset(Bridge->PendingIds, 0, sizeof(Bridge->PendingIds));
        memset(Bridge->PendingQueueItemId, 0,
            sizeof(Bridge->PendingQueueItemId));
    }
    /* A UI projection failure must not cancel a successful Agent tool call.
     * The journal remains authoritative for the completed tool event. */
    if ( Ok && !MdoSessionTodoProject(Bridge->ProjectId,
            Bridge->SessionId, Bridge->NextEventId - 1u, Event) )
        xrtClearError();
    xrtMutexUnlock(Bridge->Lock);
    MdoSessionDataRelease(DataLease);
    if ( !Ok ) {
        /* A failed durable sink is an IO error, not the user's Stop action. */
        xrtSetErrorKind(XERR_IO);
        return false;
    }
    if(Bridge->UserEvent&&!Bridge->UserEvent(Bridge->UserEventData,Event)){
        /* The append already committed. A custom callback refusal is a
         * cancellation boundary, never permission to append the event again. */
        xrtSetErrorKind(XERR_CANCELLED);return false;
    }
    return true;
}

bool MdoSessionEventSinkRetrySafe(xwork_event_fn Sink){return Sink==MdoSessionEventBridgeOnEvent;}

static bool MdoEventsSnapshotGrow(MdoSessionEventSnapshot* Snapshot)
{
    size_t Capacity;
    void* Events;
    if ( Snapshot->Count < Snapshot->Capacity ) return true;
    Capacity = Snapshot->Capacity != 0u ? Snapshot->Capacity * 2u : 16u;
    Events = xrtRealloc(Snapshot->Events,
        Capacity * sizeof(*Snapshot->Events));
    if ( Events == NULL ) return false;
    Snapshot->Events = (MdoSessionEventOwned*)Events;
    Snapshot->Capacity = Capacity;
    return true;
}

#include "conversation_page.inc.c"

const char* MdoSessionEventSnapshotEpoch(const MdoSessionEventSnapshot* Snapshot)
{ return Snapshot ? Snapshot->Epoch : ""; }

MdoSessionEventSnapshot* MdoSessionEventReplay(const char* ProjectId,
    const char* SessionId, uint64 AfterEventId, size_t Limit,
    xwork_error* Error)
{
    MdoSessionEventSnapshot* Snapshot = NULL;
    MdoEventReader* Reader = NULL;
    char Path[MDO_SESSION_PATH_CAPACITY];
    xstrview Record;
    uint64 Previous = AfterEventId;
    xworkErrorInit(Error);
    if ( !MdoEventsIdValid(ProjectId, MDO_PROJECT_ID_CAPACITY) ||
         !MdoEventsIdValid(SessionId, MDO_SESSION_ID_CAPACITY) ||
         Limit > MDO_SESSION_EVENT_REPLAY_MAX ||
         !MdoEventsPath(Path, ProjectId, SessionId) ) {
        MdoEventsError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "invalid session event replay request");
        return NULL;
    }
    if ( Limit == 0u ) Limit = MDO_SESSION_EVENT_REPLAY_DEFAULT;
    Snapshot = (MdoSessionEventSnapshot*)xrtCalloc(1u, sizeof(*Snapshot));
    if ( Snapshot == NULL ) goto memory;
    xrtAtomic32Init(&Snapshot->Refs, 1u);
    Snapshot->NextCursor = AfterEventId;
    Reader = MdoEventReaderOpen(Path);
    if ( Reader == NULL ) goto io;
    if (!MdoViewEpoch(Reader, Snapshot->Epoch)) goto io;
    Snapshot->LatestId = MdoEventReaderLatest(Reader, ProjectId, SessionId,
        &Snapshot->HistoryLost);
    /* Retain compatibility with journals already evicted by older releases. */
    Reader->Position = 0u;
    if ( MdoEventReaderNext(Reader, &Record) ) {
        MdoSessionEventOwned First;
        if ( MdoEventsParse(ProjectId, SessionId, Record, &First) ) {
            if ( First.Info.EventId > 1u && AfterEventId < First.Info.EventId - 1u )
                Snapshot->HistoryLost = true;
            MdoEventsOwnedUnit(&First);
        } else { Snapshot->HistoryLost = true; xrtClearError(); }
    }
    MdoEventReaderAfter(Reader, ProjectId, SessionId, AfterEventId);
    while ( Snapshot->Count < Limit && MdoEventReaderNext(Reader, &Record) ) {
        MdoSessionEventOwned Event;
        if ( !MdoEventsParse(ProjectId, SessionId, Record, &Event) ) {
            Snapshot->HistoryLost = true;
            xrtClearError();
            continue;
        }
        if ( Event.Info.EventId > Previous ) {
            if ( !MdoEventsSnapshotGrow(Snapshot) ) {
                MdoEventsOwnedUnit(&Event);
                goto memory;
            }
            Previous = Event.Info.EventId;
            Snapshot->Events[Snapshot->Count++] = Event;
            Snapshot->NextCursor = Previous;
        } else MdoEventsOwnedUnit(&Event);
    }
    if ( Reader->Failed ) goto io;
    MdoEventReaderClose(Reader);
    return Snapshot;
memory:
    MdoEventReaderClose(Reader);
    MdoSessionEventSnapshotRelease(Snapshot);
    MdoEventsError(Error, XWORK_ERROR_OUT_OF_MEMORY,
        "cannot allocate the session event replay");
    return NULL;
io:
    MdoEventReaderClose(Reader);
    MdoSessionEventSnapshotRelease(Snapshot);
    MdoEventsXrtError(Error, "cannot read the session event journal");
    return NULL;
}

bool MdoSessionEventBridgeCaptureTryLock(MdoSessionEventBridge* Bridge)
{
    return Bridge != NULL && xrtMutexTryLock(Bridge->Lock);
}

void MdoSessionEventBridgeCaptureUnlock(MdoSessionEventBridge* Bridge)
{
    if ( Bridge != NULL ) xrtMutexUnlock(Bridge->Lock);
}

bool MdoSessionsInternalQueueInput(const char* ProjectId,
    const char* SessionId, const char* QueueItemId, uint64* EventId,
    uint64* AgentRunId, MdoQueueEventCursor* Cursor)
{
    char Path[MDO_SESSION_PATH_CAPACITY];
    if(!EventId||!AgentRunId||!QueueItemId||
       !MdoEventsIdValid(ProjectId,MDO_PROJECT_ID_CAPACITY)||
       !MdoEventsIdValid(SessionId,MDO_SESSION_ID_CAPACITY)||strlen(QueueItemId)!=32u||
       !MdoEventsPath(Path,ProjectId,SessionId))return false;
    *EventId=0u;*AgentRunId=0u;
    for(size_t I=0;I<32u;++I)
        if(!((QueueItemId[I]>='0'&&QueueItemId[I]<='9')||(QueueItemId[I]>='a'&&QueueItemId[I]<='f')))return false;
    MdoEventReader* Reader=MdoEventReaderOpen(Path);if(!Reader)return false;
    /* The journal appends complete lines. Clear, trim and restore replace it.
     * Never advance across a torn tail or cache a failed record decode. */
    if (Cursor && !Reader->File) {
        /* A prepared receipt can race the worker's first append. Reopen once
         * only for first publication, then validate the new handle as usual. */
        bool Exists = false;
        Cursor->Offset = 0u;
        MdoEventReaderClose(Reader);
        if (!MdoHomeExternalStat(Path, &Exists, NULL)) return false;
        if (!Exists) return true;
        Reader = MdoEventReaderOpen(Path);
        if (!Reader || !Reader->File) {
            MdoEventReaderClose(Reader);
            return false;
        }
    }
    char Epoch[65];
    bool Cacheable = Cursor && (Reader->Info.Available & XFILE_INFO_IDENTITY) &&
        Reader->Size && MdoViewEpoch(Reader, Epoch);
    Reader->Position = 0u;
    if (Cacheable && Cursor->Offset && Cursor->Size <= Reader->Size &&
        (Cursor->Size < Reader->Size || Cursor->Modified == Reader->Info.Modified) &&
        !strcmp(Cursor->Epoch, Epoch))
        Reader->Position = Cursor->Offset;
    if (Cursor) Cursor->Offset = 0u;
    xstrview Record;
    while(MdoEventReaderNext(Reader,&Record)){
        if(!MdoEventRecordContains(Record,QueueItemId,32u))continue;
        MdoSessionEventOwned Event;
        if(MdoEventsParse(ProjectId,SessionId,Record,&Event)){
            if(Event.Info.Kind==XWORK_EVENT_AGENT_START&&!Event.Info.AgentDepth&&
                !strcmp(Event.Info.QueueItemId,QueueItemId)){
                *EventId=Event.Info.EventId;*AgentRunId=Event.Info.RunId;
            }
            MdoEventsOwnedUnit(&Event);if(*EventId)break;
        }else { Cacheable = false; xrtClearError(); }
    }
    bool Ok = !Reader->Failed && (!Cursor || MdoViewCurrent(Path, Reader));
    if (Ok && Cacheable && !*EventId) {
        memcpy(Cursor->Epoch, Epoch, sizeof(Epoch));
        Cursor->Offset = Reader->Position;
        Cursor->Size = Reader->Size;
        Cursor->Modified = Reader->Info.Modified;
    }
    MdoEventReaderClose(Reader);
    return Ok;
}

bool MdoSessionEventQueueInput(const char* ProjectId, const char* SessionId,
    const char* QueueItemId, uint64* EventId, uint64* AgentRunId)
{
    return MdoSessionsInternalQueueInput(ProjectId, SessionId, QueueItemId, EventId, AgentRunId, NULL);
}

bool MdoSessionEventQueueStartSeen(const char* ProjectId,
    const char* SessionId, const char* QueueItemId, uint64 AgentRunId, bool* Seen)
{
    uint64 EventId, FoundRun;
    if(!Seen||!AgentRunId)return false;
    *Seen=false;
    if(!MdoSessionEventQueueInput(ProjectId,SessionId,QueueItemId,&EventId,&FoundRun))return false;
    *Seen=EventId&&FoundRun==AgentRunId;return true;
}

MdoSessionEventSnapshot* MdoSessionEventSnapshotRef(
    MdoSessionEventSnapshot* Snapshot)
{
    uint32 Refs;
    if ( Snapshot == NULL ) return NULL;
    Refs = xrtAtomic32Load(&Snapshot->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 Expected = Refs;
        if ( Refs == 0u || Refs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&Snapshot->Refs, &Expected, Refs + 1u,
                XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) ) return Snapshot;
        Refs = Expected;
    }
}

void MdoSessionEventSnapshotRelease(MdoSessionEventSnapshot* Snapshot)
{
    uint32 Previous;
    size_t i;
    if ( Snapshot == NULL ) return;
    Previous = xrtAtomic32FetchSub(&Snapshot->Refs, 1u, XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    for ( i = 0u; i < Snapshot->Count; ++i )
        MdoEventsOwnedUnit(&Snapshot->Events[i]);
    MdoEventsOwnedUnit(&Snapshot->ActionPrompt);
    xrtFree(Snapshot->Events);
    xrtFree(Snapshot);
}

size_t MdoSessionEventSnapshotCount(const MdoSessionEventSnapshot* Snapshot)
{
    return Snapshot != NULL ? Snapshot->Count : 0u;
}

bool MdoSessionEventSnapshotAt(const MdoSessionEventSnapshot* Snapshot,
    size_t Index, MdoSessionEventInfo* Info)
{
    uint32 Size;
    if ( Snapshot == NULL || Index >= Snapshot->Count || Info == NULL ||
         Info->Size < offsetof(MdoSessionEventInfo, ModelId) ) return false;
    Size = Info->Size;
    memcpy(Info, &Snapshot->Events[Index].Info,
        Size < sizeof(*Info) ? Size : sizeof(*Info));
    Info->Size = Size;
    return true;
}

uint64 MdoSessionEventSnapshotNextCursor(
    const MdoSessionEventSnapshot* Snapshot)
{
    return Snapshot != NULL ? Snapshot->NextCursor : 0u;
}

uint64 MdoSessionEventSnapshotLatestId(
    const MdoSessionEventSnapshot* Snapshot)
{
    return Snapshot != NULL ? Snapshot->LatestId : 0u;
}

bool MdoSessionEventSnapshotHistoryLost(
    const MdoSessionEventSnapshot* Snapshot)
{
    return Snapshot != NULL && Snapshot->HistoryLost;
}

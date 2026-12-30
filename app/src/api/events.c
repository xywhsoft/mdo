#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "../application/history.h"
#include "../service/job.h"
#include "../service/store.h"
#include "../../include/mdo/attachments.h"
#include "../../include/mdo/sessions.h"

#define MDO_API_EVENT_DEFAULT_LIMIT 32u
#define MDO_API_EVENT_MAX_LIMIT 32u
#define MDO_API_EVENT_TEXT_BYTES 4096u
#define MDO_API_EVENT_SINGLE_TEXT_BYTES 65536u

static cstr MdoApiEventKindText(xwork_event_kind Kind)
{
    switch ( (uint32)Kind ) {
    case XWORK_EVENT_AGENT_START: return "agent_start";
    case XWORK_EVENT_MODEL_START: return "model_start";
    case XWORK_EVENT_MODEL_TEXT_DELTA: return "model_text_delta";
    case XWORK_EVENT_MODEL_REASONING_DELTA: return "model_reasoning_delta";
    case XWORK_EVENT_MODEL_DONE: return "model_done";
    case XWORK_EVENT_TOOL_START: return "tool_start";
    case XWORK_EVENT_TOOL_DONE: return "tool_done";
    case XWORK_EVENT_COMPACTION_START: return "compaction_start";
    case XWORK_EVENT_COMPACTION_REJECTED: return "compaction_rejected";
    case XWORK_EVENT_COMPACTION_DONE: return "compaction_done";
    case XWORK_EVENT_AGENT_DONE: return "agent_done";
    case XWORK_EVENT_ERROR: return "error";
    case XWORK_EVENT_ARTIFACT_CREATED: return "artifact_created";
    case XWORK_EVENT_TASK_UPDATED: return "task_updated";
    case XWORK_EVENT_RECOVERY_REQUIRED: return "recovery_required";
    case XWORK_EVENT_RECOVERY_RESOLVED: return "recovery_resolved";
    case MDO_SESSION_EVENT_HISTORY_TRUNCATED: return "history_truncated";
    case MDO_AGENT_EVENT_MODEL_RETRY: return "model_retry";
    default: return "unknown";
    }
}

static bool MdoApiEventTerminal(xwork_event_kind Kind)
{
    return Kind == XWORK_EVENT_AGENT_DONE || Kind == XWORK_EVENT_ERROR;
}

static bool MdoApiUnsigned(xstrview Text, uint64 Maximum, uint64* pValue)
{
    uint64 Value = 0u;
    size_t Index;

    if ( Text.Size == 0u || pValue == NULL ) return false;
    for ( Index = 0u; Index < Text.Size; Index++ ) {
        uint64 Digit;
        if ( Text.Data[Index] < '0' || Text.Data[Index] > '9' ) return false;
        Digit = (uint64)(Text.Data[Index] - '0');
        if ( Digit > Maximum || Value > (Maximum - Digit) / 10u ) return false;
        Value = Value * 10u + Digit;
    }
    *pValue = Value;
    return true;
}

static bool MdoApiEventQuery(xstrview Query, uint64* pAfter, size_t* pLimit,
    bool* pFullText, char Epoch[65])
{
    size_t Position = 0u;
    bool HasAfter = false;
    bool HasLimit = false;
    bool HasFullText = false;

    *pAfter = 0u;
    *pLimit = MDO_API_EVENT_DEFAULT_LIMIT;
    if ( pFullText != NULL ) *pFullText = false;
    Epoch[0] = '\0';
    while ( Position < Query.Size ) {
        size_t End = Position;
        size_t Equal = SIZE_MAX;
        xstrview Name;
        xstrview Value;
        uint64 Number;
        while ( End < Query.Size && Query.Data[End] != '&' ) {
            if ( Query.Data[End] == '=' && Equal == SIZE_MAX ) Equal = End;
            End++;
        }
        if ( End == Position || Equal == SIZE_MAX || Equal == Position ||
             Equal + 1u == End ) return false;
        Name = xrtStrViewN(Query.Data + Position, Equal - Position);
        Value = xrtStrViewN(Query.Data + Equal + 1u, End - Equal - 1u);
        if ( Name.Size == 5u && memcmp(Name.Data, "after", 5u) == 0 ) {
            if ( HasAfter || !MdoApiUnsigned(Value, UINT64_MAX, &Number) )
                return false;
            *pAfter = Number;
            HasAfter = true;
        } else if ( Name.Size == 5u &&
                    memcmp(Name.Data, "limit", 5u) == 0 ) {
            if ( HasLimit || !MdoApiUnsigned(Value, MDO_API_EVENT_MAX_LIMIT,
                    &Number) || Number == 0u ) return false;
            *pLimit = (size_t)Number;
            HasLimit = true;
        } else if ( Name.Size == 9u &&
                    memcmp(Name.Data, "full_text", 9u) == 0 ) {
            if ( pFullText == NULL || HasFullText || Value.Size != 1u ||
                 Value.Data[0] != '1' ) return false;
            *pFullText = true;
            HasFullText = true;
        } else if (xrtStrEqual(Name, XRT_STR_LITERAL("epoch"))) {
            if (Epoch[0] || Value.Size != 64u) return false;
            for (size_t i = 0u; i < Value.Size; ++i)
                if (!((Value.Data[i] >= '0' && Value.Data[i] <= '9') ||
                      (Value.Data[i] >= 'a' && Value.Data[i] <= 'f'))) return false;
            memcpy(Epoch, Value.Data, 64u); Epoch[64] = '\0';
        } else return false;
        Position = End + (End < Query.Size ? 1u : 0u);
        if ( Position == Query.Size && End < Query.Size ) return false;
    }
    return !HasFullText || (HasAfter && HasLimit && *pLimit == 1u);
}

static xstrview MdoApiEventText(cstr Text, size_t Size, size_t Limit,
    bool* pTruncated)
{
    size_t Retained = Size;

    if ( Text == NULL ) return (xstrview){ NULL, 0u };
    if ( Retained > Limit ) {
        Retained = Limit;
        while ( Retained != 0u &&
               (((const unsigned char*)Text)[Retained] & 0xc0u) == 0x80u )
            Retained--;
        *pTruncated = true;
    }
    return xrtStrViewN(Text, Retained);
}

static bool MdoApiCaptureId(MdoApiContext* Context, size_t Index,
    char* Output, size_t Capacity)
{
    xstrview Value;
    size_t Position;

    if ( Context == NULL || Index >= Context->ParamCount || Capacity == 0u )
        return false;
    Value = Context->Params[Index];
    if ( Value.Size == 0u || Value.Size >= Capacity ) return false;
    for ( Position = 0u; Position < Value.Size; Position++ ) {
        unsigned char Byte = (unsigned char)Value.Data[Position];
        if ( !((Byte >= 'a' && Byte <= 'z') ||
               (Byte >= 'A' && Byte <= 'Z') ||
               (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' ||
               Byte == '.') ) return false;
    }
    memcpy(Output, Value.Data, Value.Size);
    Output[Value.Size] = '\0';
    return true;
}

static bool MdoApiSessionEventValueLimit(const MdoSessionEventInfo* Event,
    const char* ProjectId, const char* SessionId, size_t TextLimit,
    xvalue** pValue)
{
    xvalue* Item = xrtValueObject();
    char Attachments[4][33] = {{ 0 }};
    size_t AttachmentCount = 0u;
    size_t TextSize = Event->Text != NULL && !Event->GoalContinuation ? strlen(Event->Text) : 0u;
    bool Truncated = Event->TextTruncated && !Event->GoalContinuation;
    xstrview Text = MdoApiEventText(Event->GoalContinuation ? "" : Event->Text, TextSize,
        TextLimit,
        &Truncated);
    bool Ok = Item != NULL &&
        MdoApiValueSetUInt(Item, "schema_version", Event->SchemaVersion) &&
        MdoApiValueSetUInt(Item, "event_id", Event->EventId) &&
        MdoApiValueSetUInt(Item, "aggregate_end_id", Event->AggregateEndId) &&
        MdoApiValueSetUInt(Item, "source_event_id", Event->SourceEventId) &&
        MdoApiValueSetInt(Item, "time", Event->OccurredAt) &&
        MdoApiValueSetString(Item, "kind", MdoApiEventKindText(Event->Kind)) &&
        MdoApiValueSetUInt(Item, "kind_code", Event->Kind) &&
        MdoApiValueSetBool(Item, "terminal", MdoApiEventTerminal(Event->Kind)) &&
        MdoApiValueSetBool(Item, "success", Event->Success) &&
        MdoApiValueSetUInt(Item, "agent_id", Event->AgentId) &&
        MdoApiValueSetUInt(Item, "run_id", Event->RunId) &&
        MdoApiValueSetUInt(Item, "parent_run_id", Event->ParentRunId) &&
        (!Event->DelegationId ||
            (MdoApiValueSetUInt(Item, "delegation_id", Event->DelegationId) &&
             MdoApiValueSetUInt(Item, "parent_agent_turn", Event->ParentAgentTurn))) &&
        MdoApiValueSetUInt(Item, "task_id", Event->TaskId) &&
        MdoApiValueSetUInt(Item, "artifact_id", Event->ArtifactId) &&
        MdoApiValueSetUInt(Item, "agent_turn", Event->AgentTurn) &&
        MdoApiValueSetUInt(Item, "user_message_sequence",
            Event->UserMessageSequence) &&
        MdoApiValueSetUInt(Item, "agent_depth", Event->AgentDepth) &&
        MdoApiValueSetUInt(Item, "effects", Event->Effects) &&
        MdoApiValueSetBool(Item, "effect_applied", Event->EffectApplied) &&
        MdoApiValueSetBool(Item, "text_truncated", Truncated) &&
        MdoApiValueSetUInt(Item, "original_text_bytes", TextSize) &&
        MdoApiValueSetStringView(Item, "text", Text) &&
        MdoApiValueSetString(Item, "tool_name", Event->ToolName) &&
        MdoApiValueSetString(Item, "tool_call_id", Event->ToolCallId) &&
        MdoApiValueSetString(Item, "artifact_path", Event->ArtifactPath) &&
        MdoApiValueSetString(Item, "model", Event->Model) &&
        MdoApiValueSetString(Item, "model_id", Event->ModelId) &&
        MdoApiValueSetUInt(Item, "context_window_tokens",
            Event->ContextWindowTokens) &&
        MdoApiValueSetUInt(Item, "task_state", Event->TaskState) &&
        MdoApiValueSetUInt(Item, "task_revision", Event->TaskRevision);
    if (Ok && Event->StreamFirstId)
        Ok = MdoApiValueSetUInt(Item,"stream_first_id",Event->StreamFirstId) &&
            MdoApiValueSetUInt(Item,"stream_through_id",Event->StreamThroughId) &&
            MdoApiValueSetBool(Item,"stream_volatile",Event->StreamVolatile);
    if (Ok && Event->QueueItemId[0])
        Ok = MdoApiValueSetString(Item, "queue_item_id", Event->QueueItemId);
    if (Ok && MdoServiceReservedRun(Event->QueueItemId)) {
        xvalue* Job=NULL;
        if (MdoServiceJobRead(Event->QueueItemId,false,&Job) &&
            MdoServiceHexId(SdkField(Job,"app_id"),32u) && SdkField(Job,"session_id") &&
            SessionId && !strcmp(SessionId,SdkField(Job,"session_id")))
            Ok=MdoApiValueSetString(Item,"service_app_id",SdkField(Job,"app_id"));
        xrtValueRelease(Job);
    }
    if (Ok && Event->GoalContinuation)
        Ok = MdoApiValueSetBool(Item, "goal_continuation", true);
    uint32 Reported = Event->UsageReported;
    if (Ok && (Reported & XLLM_USAGE_INPUT))
        Ok = MdoApiValueSetUInt(Item, "input_tokens", Event->InputTokens);
    if (Ok && (Reported & XLLM_USAGE_OUTPUT))
        Ok = MdoApiValueSetUInt(Item, "output_tokens", Event->OutputTokens);
    if (Ok && ((Reported & XLLM_USAGE_TOTAL) ||
        (Reported & (XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT)) == (XLLM_USAGE_INPUT | XLLM_USAGE_OUTPUT)))
        Ok = MdoApiValueSetUInt(Item, "total_tokens", Event->TotalTokens);
    if(Ok&&Event->Source.Member[0]){
        xvalue* Source=xrtValueObject();
        Ok=Source&&MdoApiValueSetString(Source,"namespace",Event->Source.Namespace)&&
            MdoApiValueSetString(Source,"member",Event->Source.Member)&&MdoApiValueSetString(Source,"agent",Event->Source.Agent)&&
            MdoApiValueSetTake(Item,"source",&Source);xrtValueRelease(Source);
    }
    if (Ok && Event->ContextAvailable) {
        xvalue* Usage = xrtValueObject();
        Ok = Usage && MdoApiValueSetBool(Usage, "exact", Event->ContextExact) &&
            MdoApiValueSetUInt(Usage, "fill_tokens", Event->ContextFillTokens) &&
            MdoApiValueSetUInt(Usage, "growth_tokens", Event->ContextGrowthTokens) &&
            MdoApiValueSetUInt(Usage, "estimated_input_tokens", Event->ContextInputTokens) &&
            MdoApiValueSetUInt(Usage, "input_budget_tokens", Event->ContextInputBudgetTokens) &&
            MdoApiValueSetUInt(Usage, "compact_threshold_tokens", Event->ContextCompactThresholdTokens) &&
            (!Event->ContextBasis[0] || (
                MdoApiValueSetString(Usage,"basis",Event->ContextBasis) &&
                MdoApiValueSetUInt(Usage,"active_tokens",Event->ContextActiveTokens) &&
                MdoApiValueSetUInt(Usage,"tool_tokens",Event->ContextToolTokens) &&
                MdoApiValueSetUInt(Usage,"summary_tokens",Event->ContextSummaryTokens))) &&
            MdoApiValueSetTake(Item, "context", &Usage);
        xrtValueRelease(Usage);
    }
    if (Ok && Event->Kind == XWORK_EVENT_MODEL_DONE)
        Ok = MdoApiValueSetString(Item, "model_request_id", Event->ModelRequestId) &&
            MdoApiValueSetString(Item, "model_finish_reason", Event->ModelFinishReason) &&
            MdoApiValueSetUInt(Item, "model_tool_call_count", Event->ModelToolCallCount) &&
            MdoApiValueSetUInt(Item, "model_http_status", Event->ModelHttpStatus) &&
            MdoApiValueSetUInt(Item, "model_attempts", Event->ModelAttempts);
    if (Ok && Event->HasModelUsage) {
        const MdoModelInputEstimate* Parts = &Event->InputEstimate;
        xvalue* Usage = xrtValueObject();
        Ok = Usage && MdoApiValueSetUInt(Usage,"reported",Reported) &&
            MdoApiValueSetUInt(Usage,"system_estimate",Parts->System) &&
            MdoApiValueSetUInt(Usage,"user_estimate",Parts->User) &&
            MdoApiValueSetUInt(Usage,"assistant_estimate",Parts->Assistant) &&
            MdoApiValueSetUInt(Usage,"results_estimate",Parts->Results) &&
            MdoApiValueSetUInt(Usage,"tools_estimate",Parts->Tools);
        if (Ok && Parts->ToolHash[0])
            Ok = MdoApiValueSetUInt(Usage,"tool_count",Parts->ToolCount) &&
                 MdoApiValueSetUInt(Usage,"mcp_count",Parts->McpCount) &&
                 MdoApiValueSetString(Usage,"tool_fingerprint",Parts->ToolHash) &&
                 MdoApiValueSetString(Usage,"system_fingerprint",Parts->SystemHash) &&
                 MdoApiValueSetString(Usage,"tool_change",Parts->ToolChange) &&
                 MdoApiValueSetBool(Usage,"goal_present",Parts->GoalPresent) &&
                 MdoApiValueSetBool(Usage,"goal_bound",Parts->GoalBound);
        /* xllm normalizes input to include both cache reads and writes.
         * Expose disjoint counts and preserve explicit zero counters. */
        if (Ok && (Reported & XLLM_USAGE_CACHE_READ)) {
            Ok = MdoApiValueSetUInt(Usage,"cached_input_tokens",Event->CachedInputTokens);
            if (Ok && (Reported & XLLM_USAGE_INPUT) && Event->CachedInputTokens <= Event->InputTokens &&
                Event->CacheWriteTokens <= Event->InputTokens - Event->CachedInputTokens)
                Ok = MdoApiValueSetUInt(Usage,"non_cached_input_tokens",
                    Event->InputTokens - Event->CachedInputTokens - Event->CacheWriteTokens);
        }
        if (Ok && (Reported & XLLM_USAGE_CACHE_WRITE))
            Ok = MdoApiValueSetUInt(Usage,"cache_write_tokens",Event->CacheWriteTokens);
        if (Ok && (Reported & XLLM_USAGE_REASONING))
            Ok = MdoApiValueSetUInt(Usage,"reasoning_tokens",Event->ReasoningTokens);
        if (Ok) Ok = MdoApiValueSetTake(Item,"model_usage",&Usage);
        xrtValueRelease(Usage);
    }
    if (Ok && Event->Kind == XWORK_EVENT_MODEL_DONE) {
        xvalue* Timing = xrtValueObject();
        Ok = Timing && MdoApiValueSetUInt(Timing,"first_byte_ms",Event->ModelFirstByteMs) &&
            MdoApiValueSetUInt(Timing,"first_token_ms",Event->ModelFirstTokenMs) &&
            MdoApiValueSetUInt(Timing,"request_duration_ms",Event->ModelRequestDurationMs) && MdoApiValueSetTake(Item,"model_timing",&Timing);
        xrtValueRelease(Timing);
    }
    if (Ok && Event->Kind == XWORK_EVENT_ERROR)
        Ok = MdoApiValueSetString(Item, "model_error_kind", Event->ModelErrorKind) &&
            MdoApiValueSetUInt(Item, "model_http_status", Event->ModelHttpStatus) &&
            MdoApiValueSetUInt(Item, "model_attempts", Event->ModelAttempts);
    if (Ok && Event->Kind == MDO_AGENT_EVENT_MODEL_RETRY)
        Ok = MdoApiValueSetString(Item, "model_error_kind", Event->ModelErrorKind) &&
            MdoApiValueSetString(Item, "model_wait_kind", Event->ModelWaitKind) &&
            MdoApiValueSetString(Item, "model_request_id", Event->ModelRequestId) &&
            MdoApiValueSetUInt(Item, "model_http_status", Event->ModelHttpStatus) &&
            MdoApiValueSetUInt(Item, "model_attempts", Event->ModelAttempts) &&
            MdoApiValueSetUInt(Item, "model_retry_after_ms", Event->ModelRetryAfterMs);
    if (Ok && Event->Kind == MDO_AGENT_EVENT_MODEL_RETRY && Event->ModelRequestBytes)
        Ok = MdoApiValueSetUInt(Item, "model_request_bytes", Event->ModelRequestBytes);
    if (Ok && (Event->Kind==XWORK_EVENT_ERROR || Event->Kind==MDO_AGENT_EVENT_MODEL_RETRY))
        Ok=MdoSessionWriteModelFailure(Item,&Event->ModelFailure);
    if (Ok && Event->Kind == XWORK_EVENT_TOOL_START && !Event->RunId && !Event->AgentDepth) {
        xvalue* Outcome=NULL;
        Ok=MdoApplicationToolOutcome(ProjectId,SessionId,Event->ToolCallId,Event->ToolName,&Outcome);
        if(Ok&&Outcome)Ok=MdoApiValueSetTake(Item,"tool_outcome",&Outcome);
        xrtValueRelease(Outcome);
    }
    if ( Ok && Event->Kind == XWORK_EVENT_AGENT_START &&
         Event->AgentDepth == 0u )
        Ok = MdoSessionAttachmentEventRead(ProjectId, SessionId,
            Event->EventId, Event->RunId, Attachments, &AttachmentCount) &&
            MdoAttachmentIdsWriteValue(Item, Attachments, AttachmentCount);
    if ( !Ok ) { xrtValueRelease(Item); return false; }
    *pValue = Item;
    return true;
}

bool MdoApiSessionEventsRoute(MdoApiContext* Context)
{
    char Epoch[65];
    char ProjectId[MDO_PROJECT_ID_CAPACITY];
    char SessionId[MDO_SESSION_ID_CAPACITY];
    MdoOperationFailure Failure = {0};
    uint64 After;
    size_t Limit;
    bool FullText;
    size_t Index;
    bool Ok;

    if ( !MdoApiCaptureId(Context, 0u, ProjectId, sizeof(ProjectId)) ||
         !MdoApiCaptureId(Context, 1u, SessionId, sizeof(SessionId)) )
        return MdoApiReplyError(Context, 400u, "invalid_path",
            "Project and session identifiers are invalid", NULL);
    if ( !MdoApiEventQuery(Context->Target.Query, &After, &Limit,
            &FullText, Epoch) )
        return MdoApiReplyError(Context, 400u, "invalid_query",
            "Only bounded event queries are accepted",
            NULL);
    MdoHistoryWindow Window = {.After = After, .Limit = Limit, .Epoch = Epoch};
    MdoSessionEventSnapshot* Snapshot = MdoReadEvents(ProjectId, SessionId, &Window, &Failure);
    if (!Snapshot) return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    Ok = Data != NULL && Items != NULL;
    for ( Index = 0u; Ok && Index < MdoSessionEventSnapshotCount(Snapshot);
          Index++ ) {
        MdoSessionEventInfo Event;
        xvalue* Item = NULL;
        memset(&Event, 0, sizeof(Event)); Event.Size = sizeof(Event);
        Ok = MdoSessionEventSnapshotAt(Snapshot, Index, &Event) &&
            MdoApiSessionEventValue(&Event, ProjectId, SessionId,
                FullText, &Item) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetString(Data, "stream", "session") &&
        MdoApiValueSetString(Data, "project_id", ProjectId) &&
        MdoApiValueSetString(Data, "session_id", SessionId) &&
        MdoApiValueSetString(Data, "epoch", MdoSessionEventSnapshotEpoch(Snapshot)) &&
        MdoApiValueSetUInt(Data, "after", After) &&
        MdoApiValueSetUInt(Data, "next_cursor",
            MdoSessionEventSnapshotNextCursor(Snapshot)) &&
        MdoApiValueSetUInt(Data, "latest_event_id",
            MdoSessionEventSnapshotLatestId(Snapshot)) &&
        MdoApiValueSetBool(Data, "history_lost",
            MdoSessionEventSnapshotHistoryLost(Snapshot)) &&
        MdoApiValueSetTake(Data, "items", &Items);
    xrtValueRelease(Items);
    MdoSessionEventSnapshotRelease(Snapshot);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    if ( Data == NULL ) return MdoApiReplyError(Context, 500u,
        "events_unavailable", "Session events could not be replayed", NULL);
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

bool MdoApiSessionTurnsRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY];
    uint64 Before = 0u, Limit = 4u;
    bool HasBefore = false, HasLimit = false;
    size_t Position = 0u;
    xstrview Query = Context->Target.Query;
    xwork_error Error;
    MdoSession* Loaded;
    xvalue* Data;
    if ( !MdoApiCaptureId(Context, 0u, Project, sizeof(Project)) ||
         !MdoApiCaptureId(Context, 1u, Session, sizeof(Session)) )
        return MdoApiReplyError(Context, 400u, "invalid_path", "Invalid session identity", NULL);
    while ( Position < Query.Size ) {
        size_t End = Position, Equal = SIZE_MAX;
        xstrview Name, Value;
        uint64 Number;
        while ( End < Query.Size && Query.Data[End] != '&' ) {
            if ( Query.Data[End] == '=' && Equal == SIZE_MAX ) Equal = End;
            ++End;
        }
        if ( Equal == SIZE_MAX || Equal <= Position || Equal + 1u >= End ) goto invalid;
        Name = xrtStrViewN(Query.Data + Position, Equal - Position);
        Value = xrtStrViewN(Query.Data + Equal + 1u, End - Equal - 1u);
        if ( Name.Size == 6u && memcmp(Name.Data, "before", 6u) == 0 ) {
            if ( HasBefore || !MdoApiUnsigned(Value, UINT64_MAX, &Number) ) goto invalid;
            HasBefore = true; Before = Number;
        } else if ( Name.Size == 5u && memcmp(Name.Data, "limit", 5u) == 0 ) {
            if ( HasLimit || !MdoApiUnsigned(Value, 64u, &Number) || Number == 0u ) goto invalid;
            HasLimit = true; Limit = Number;
        } else goto invalid;
        Position = End + (End < Query.Size ? 1u : 0u);
        if ( Position == Query.Size && End < Query.Size ) goto invalid;
    }
    xworkErrorInit(&Error);
    Loaded = MdoSessionLoad(Project, Session, &Error);
    if ( Loaded == NULL ) return MdoApiReplyError(Context, 404u, "session_not_found",
        "The requested session does not exist", NULL);
    MdoSessionRelease(Loaded);
    Data = MdoSessionConversationTurns(Project, Session, Before, (size_t)Limit, &Error);
    if ( Data == NULL ) return MdoApiReplyError(Context, 500u, "conversation_unavailable",
        "Conversation history cannot be read", NULL);
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
invalid:
    return MdoApiReplyError(Context, 400u, "invalid_query", "Only before and limit are accepted", NULL);
}

static bool MdoApiConversationHash(xstrview Bytes, char Hex[65])
{
    xsha256 Hash; uint8 Digest[32]; xrtSha256Init(&Hash);
    if (!xrtSha256Update(&Hash, Bytes.Data, Bytes.Size) || !xrtSha256Final(&Hash, Digest)) return false;
    for (size_t i = 0u; i < 32u; ++i) snprintf(Hex+i*2u, 3u, "%02x", Digest[i]);
    return true;
}

bool MdoApiSessionEventValue(const MdoSessionEventInfo* Event,
    const char* ProjectId, const char* SessionId, bool FullText, xvalue** pValue)
{
    size_t Limit = FullText ? MDO_API_EVENT_SINGLE_TEXT_BYTES : MDO_API_EVENT_TEXT_BYTES;
    if (FullText && Event && MdoSessionIsProcessReceipt(Event->Kind, Event->ToolName))
        Limit = MDO_PROCESS_RECEIPT_BYTES;
    return MdoApiSessionEventValueLimit(Event, ProjectId, SessionId, Limit, pValue);
}

static xvalue* MdoApiConversationNotices(const MdoConversationPageInfo* Page)
{
    static const char* const Codes[] = { "", "scan_limit", "invalid_record",
        "text_limit", "event_limit", "unreadable_event" };
    xvalue* Notices = xrtValueArray();
    if (!Notices) return NULL;
    for (size_t i = 0u; i < Page->NoticeCount; ++i) {
        const MdoConversationNotice* Notice = &Page->Notices[i];
        if (Notice->Kind < MDO_CONVERSATION_SCAN_LIMIT || Notice->Kind > MDO_CONVERSATION_UNREADABLE_EVENT) continue;
        /* The journal reader retains this boundary for whole-turn consumers.
         * The timeline follows the cursor, so no event was lost here. */
        if (Notice->Kind == MDO_CONVERSATION_EVENT_LIMIT && Page->HasMore) continue;
        const char* Code = Codes[Notice->Kind]; char Id[160]; xvalue* Item = xrtValueObject();
        snprintf(Id, sizeof(Id), "%s:%llu:%s", Page->Epoch, (unsigned long long)Notice->Offset, Code);
        bool Ok = Item && MdoApiValueSetString(Item, "id", Id) &&
            MdoApiValueSetString(Item, "code", Code) &&
            MdoApiValueSetUInt(Item, "before_event_id", Notice->BeforeEventId) &&
            MdoApiValueSetUInt(Item, "offset", Notice->Offset) && MdoApiValueAppendTake(Notices, &Item);
        xrtValueRelease(Item);
        if (!Ok) { xrtValueRelease(Notices); return NULL; }
    }
    return Notices;
}

bool MdoApiSessionConversationRoute(MdoApiContext* Context)
{
    char Project[MDO_PROJECT_ID_CAPACITY], Session[MDO_SESSION_ID_CAPACITY], Epoch[65] = "", Hash[65];
    uint64 Before = 0u, After = 0u, Limit = 4u, ScanBefore = 0u; unsigned Seen = 0u;
    xstrview Query = Context->Target.Query;
    MdoOperationFailure Failure = {0};
    MdoConversationPageInfo Page;
    xvalue *Items = NULL, *Data = NULL, *Notices = NULL; char* Json = NULL;
    size_t JsonSize = 0u, ItemsBytes;
    if (Context->ParamCount != 2u ||
        !MdoApiCaptureId(Context, 0u, Project, sizeof(Project)) ||
        !MdoApiCaptureId(Context, 1u, Session, sizeof(Session))) goto invalid;
    for (size_t Position = 0u; Position < Query.Size;) {
        size_t End = Position, Equal;
        while (End < Query.Size && Query.Data[End] != '&') ++End;
        Equal = Position;
        while (Equal < End && Query.Data[Equal] != '=') ++Equal;
        if (Equal == Position || Equal == End || Equal+1u == End) goto invalid;
        xstrview Name = xrtStrViewN(Query.Data+Position, Equal-Position);
        xstrview Value = xrtStrViewN(Query.Data+Equal+1u, End-Equal-1u);
        unsigned Bit = xrtStrEqual(Name, XRT_STR_LITERAL("before")) ? 1u :
            xrtStrEqual(Name, XRT_STR_LITERAL("after")) ? 2u :
            xrtStrEqual(Name, XRT_STR_LITERAL("limit")) ? 4u :
            xrtStrEqual(Name, XRT_STR_LITERAL("epoch")) ? 8u :
            xrtStrEqual(Name, XRT_STR_LITERAL("scan_before")) ? 16u : 0u;
        if (!Bit || (Seen & Bit)) goto invalid;
        Seen |= Bit;
        if (Bit == 8u) {
            if (Value.Size != 64u) goto invalid;
            for (size_t i = 0u; i < Value.Size; ++i)
                if (!((Value.Data[i] >= '0' && Value.Data[i] <= '9') ||
                      (Value.Data[i] >= 'a' && Value.Data[i] <= 'f'))) goto invalid;
            memcpy(Epoch, Value.Data, Value.Size);
        } else {
            uint64 Number;
            if (!MdoApiUnsigned(Value, Bit == 4u ? 4u : UINT64_MAX, &Number) ||
                (Bit == 4u && !Number)) goto invalid;
            if (Bit == 1u) Before = Number; else if (Bit == 2u) After = Number;
            else if (Bit == 16u) ScanBefore = Number; else Limit = Number;
        }
        Position = End + (End < Query.Size ? 1u : 0u);
        if (Position == Query.Size && End < Query.Size) goto invalid;
    }
    if ((Before && After) || ((Seen & 16u) && (!(Seen & 8u) || (Seen & 2u)))) goto invalid;
    MdoHistoryWindow Window = {Before, After, Epoch, (size_t)Limit, (Seen & 16u) != 0u, ScanBefore, false};
    MdoSessionEventSnapshot* Snapshot;
read_page:
    ItemsBytes = 2u;
    Snapshot = MdoReadMessages(Project, Session, &Window, &Page, &Failure);
    if (!Snapshot) return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    Items = xrtValueArray(); Data = xrtValueObject();
    if (!Items || !Data) goto fail;
    bool NeedsActionPrompt = Page.ActionPrompt.UserMessageSequence != 0u;
    for (size_t i = 0u; i < MdoSessionEventSnapshotCount(Snapshot); ++i) {
        MdoSessionEventInfo Event; xvalue* Item = NULL; char Node[256];
        Event.Size = sizeof(Event);
        if (!MdoSessionEventSnapshotAt(Snapshot, i, &Event)) {
            MdoSessionConversationPageNotice(&Page, MDO_CONVERSATION_UNREADABLE_EVENT, 0u, i);
            continue;
        }
        size_t TextLimit = Event.AgentDepth == 0u &&
            (Event.Kind == XWORK_EVENT_MODEL_TEXT_DELTA || Event.Kind == XWORK_EVENT_AGENT_START)
            ? 1024u * 1024u : MDO_API_EVENT_SINGLE_TEXT_BYTES;
        if (!MdoApiSessionEventValueLimit(&Event, Project, Session, TextLimit, &Item)) {
            MdoSessionConversationPageNotice(&Page, MDO_CONVERSATION_UNREADABLE_EVENT, Event.EventId, Event.EventId);
            continue;
        }
        if (!MdoApiValueSetString(Item, "projection_epoch", Page.Epoch)) { xrtValueRelease(Item); goto fail; }
        if (Event.Kind == XWORK_EVENT_AGENT_START && !Event.AgentDepth &&
            (Event.UserMessageSequence || Event.SchemaVersion < 3u)) NeedsActionPrompt = false;
        if (NeedsActionPrompt && Event.Kind == XWORK_EVENT_MODEL_TEXT_DELTA && !Event.AgentDepth) {
            xvalue* Prompt = NULL;
            bool Ok = MdoApiSessionEventValueLimit(&Page.ActionPrompt, Project, Session, 4096u, &Prompt) &&
                MdoApiValueSetString(Prompt, "projection_epoch", Page.Epoch) &&
                MdoApiValueSetTake(Item, "action_prompt", &Prompt);
            xrtValueRelease(Prompt);
            if (!Ok) MdoSessionConversationPageNotice(&Page,
                MDO_CONVERSATION_UNREADABLE_EVENT, Event.EventId, Event.EventId);
        }
        snprintf(Node, sizeof(Node), "%s:%s:%llu", Session, Page.Epoch, (unsigned long long)Event.EventId);
        size_t Size = 0u; char* Encoded = xrtJsonStringify(Item, false, &Size);
        bool Ok = Encoded && MdoApiConversationHash(xrtStrViewN(Encoded, Size), Hash) &&
            MdoApiValueSetString(Item, "content_hash", Hash) && MdoApiValueSetString(Item, "node_id", Node);
        xrtFree(Encoded);
        if (Ok) {
            /* Hash/node fields add less than this reserve. Bound the actual
             * envelope per item so one bad section cannot reject the page. */
            size_t Cost = Size + strlen(Node) + 128u;
            if (Cost + 1u > MDO_API_CONVERSATION_ITEMS_MAX_BYTES - ItemsBytes) {
                xrtValueRelease(Item);
                if (!Window.WholeTurns) goto smaller_page;
                MdoSessionConversationPageNotice(&Page, MDO_CONVERSATION_UNREADABLE_EVENT, Event.EventId, Event.EventId);
                continue;
            }
            ItemsBytes += Cost + 1u;
            Ok = MdoApiValueAppendTake(Items, &Item);
        }
        xrtValueRelease(Item);
        if (!Ok) goto fail;
    }
    Json = xrtJsonStringify(Items, false, &JsonSize);
    if (Json && JsonSize > MDO_API_CONVERSATION_ITEMS_MAX_BYTES) {
        if (Window.WholeTurns) goto fail;
        goto smaller_page;
    }
    Notices = MdoApiConversationNotices(&Page);
    if (!Json || !MdoApiConversationHash(xrtStrViewN(Json, JsonSize), Hash) ||
        !MdoApiValueSetString(Data, "project_id", Project) ||
        !MdoApiValueSetString(Data, "session_id", Session) ||
        !MdoApiValueSetString(Data, "epoch", Page.Epoch) ||
        !MdoApiValueSetString(Data, "items_hash", Hash) ||
        !MdoApiValueSetStringView(Data, "items_json", xrtStrViewN(Json, JsonSize)) ||
        !MdoApiValueSetUInt(Data, "latest_event_id", MdoSessionEventSnapshotLatestId(Snapshot)) ||
        !MdoApiValueSetUInt(Data, "next_cursor", MdoSessionEventSnapshotNextCursor(Snapshot)) ||
        !MdoApiValueSetUInt(Data, "next_before", Page.NextBefore) ||
        !Notices || !MdoApiValueSetTake(Data, "notices", &Notices) ||
        !MdoApiValueSetBool(Data, "delta", Page.Delta) ||
        !MdoApiValueSetBool(Data, "has_more", Page.HasMore) ||
        !MdoApiValueSetBool(Data, "history_lost", MdoSessionEventSnapshotHistoryLost(Snapshot))) goto fail;
    if (Page.HasScanBefore && !MdoApiValueSetUInt(Data, "next_scan_before", Page.NextScanBefore)) goto fail;
    xrtFree(Json); xrtValueRelease(Items); MdoSessionEventSnapshotRelease(Snapshot);
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
smaller_page:
    /* Extra wire metadata can exceed the journal estimate. Re-read once
     * with the small turn window so the reader sets the exact continuation
     * instead of advancing the cursor past omitted tool calls. */
    xrtFree(Json); Json = NULL;
    xrtValueRelease(Items); xrtValueRelease(Data); MdoSessionEventSnapshotRelease(Snapshot);
    Window.WholeTurns = true;
    goto read_page;
invalid:
    return MdoApiReplyError(Context, 400u, "invalid_query", "Only bounded before, after, epoch, scan_before and limit are accepted", NULL);
fail:
    xrtFree(Json); xrtValueRelease(Items); xrtValueRelease(Data); xrtValueRelease(Notices); MdoSessionEventSnapshotRelease(Snapshot);
    return MdoApiReplyError(Context, 500u, "conversation_unavailable", "Conversation snapshot could not be serialized", NULL);
}

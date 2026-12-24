#include <stdio.h>
#include "sessions.h"
#include "job.h"
#include "images.inc.c"
#include "result_retry.inc.c"

static bool MdoServiceJobPath(cstr Id, bool Result, char Path[128])
{
    if (!MdoServiceReservedRun(Id) || !MdoServiceHexId(Id,32u)) return false;
    snprintf(Path,128,"service/jobs/%s/%s.json",Id,Result ? "result" : "request");
    return true;
}

bool MdoServiceJobRead(cstr Id, bool Result, xvalue** Record)
{
    char Path[128];
    *Record = NULL;
    return MdoServiceJobPath(Id,Result,Path) && (!Result || MdoResultWaiting(Id,Record)) &&
        (*Record || MdoServiceRead(Path,Result ? 128u*1024u : 8192u,Record));
}

bool MdoServiceJobWrite(cstr Id, bool Result, const xvalue* Record)
{
    char Path[128];
    return MdoServiceJobPath(Id,Result,Path) && MdoServiceWrite(Path,Result ? 128u*1024u : 8192u,Record);
}

bool MdoServiceJobCompleted(cstr Id, cstr Session)
{
    xvalue* Job=NULL, *Final=NULL;
    bool Done=MdoServiceJobRead(Id,false,&Job) && SdkField(Job,"session_id") &&
        !strcmp(Session,SdkField(Job,"session_id")) &&
        MdoServiceJobRead(Id,true,&Final) && MdoServiceBool(Final,"terminal") &&
        SdkField(Final,"status") && !strcmp(SdkField(Final,"status"),"succeeded");
    xrtValueRelease(Job);
    xrtValueRelease(Final);
    return Done;
}

bool MdoServiceSealJob(cstr Id, xvalue* Record)
{
    if (!MdoServiceBool(Record,"staging")) return true;
    xrtValueObjectRemove(Record,XRT_STR_LITERAL("staging"));
    return MdoServiceJobWrite(Id,false,Record);
}

/* A pending queue entry can become visible before its publisher seals the
 * intent. Never make an ambiguous SENDING claim during that interval. After
 * a crash the queue itself is proof of insertion, so the next worker may
 * seal it under the same application stripe without waiting for a replay. */
bool MdoServicePublished(cstr Id)
{
    xvalue* Job=NULL;
    bool Ok=MdoServiceJobRead(Id,false,&Job);
    if (Ok && MdoServiceBool(Job,"staging")) {
        MdoServicePrincipal P={0};
        MdoServiceTransaction T={0};
        MdoOperationFailure F={0};
        if (MdoServiceReauthorize(SdkField(Job,"app_id"),SdkField(Job,"key_id"),
                MdoServiceNumber(Job,"policy"),&P)) {
            xrtValueRelease(Job);
            Job=NULL;
            Ok=MdoServiceBeginEx(true,&T,&P,MDO_SERVICE_SUBMIT,false,false,&F) &&
                MdoServiceJobRead(Id,false,&Job) && Job && MdoServiceSealJob(Id,Job);
            MdoServiceEnd(&T);
        }
    }
    xrtValueRelease(Job);
    return Ok;
}

/* Run after native selection, without either the queue or run-manager mutex.
 * A copied queue file, stale application policy or amended prompt cannot
 * acquire local-user credentials by being picked up by the native worker. */
bool MdoServiceWorkCheck(const MdoRunStartOptions* O, MdoServiceWork* Work)
{
    xvalue* Record = NULL;
    MdoServicePrincipal P = {0};
    MdoOperationFailure Failure = {0};
    MdoServiceTransaction T = {0};
    MdoSessionInfo Info;
    char Hash[65];
    MdoTurnRecovery Turn;
    cstr Id=O->QueueItemId;
    if (O->Resume) {
        if (!MdoTurnRead(O->ProjectId,O->SessionId,&Turn)) {
            Work->Storage=true;
            return false;
        }
        if (!MdoServiceReservedRun(Turn.Id)) return true; /* local UI turn */
        Id=Turn.Id;
    }
    char Images[4][33]={{0}};
    size_t Count=0;
    xvalue* Final=NULL;
    /* A failed read is not a policy decision. A successfully inspected
     * but missing request or an existing result still prevents dispatch. */
    bool Loaded=MdoServiceJobRead(Id,false,&Record) &&
        (!Record || MdoServiceJobRead(Id,true,&Final));
    bool Ok = Loaded && Record && !Final &&
        (O->Resume || MdoServiceDispatchOpen(Record)) &&
        MdoServiceReauthorize(SdkField(Record,"app_id"), SdkField(Record,"key_id"),
            MdoServiceNumber(Record,"policy"), &P) &&
        MdoServiceReservedSession(O->SessionId) && !strcmp(P.Project,O->ProjectId) &&
        SdkField(Record,"session_id") && !strcmp(O->SessionId,SdkField(Record,"session_id")) &&
        (O->Resume || (O->Prompt && MdoServiceDigest(O->Prompt,strlen(O->Prompt),Hash) &&
        SdkField(Record,"hash") && !strcmp(Hash,SdkField(Record,"hash")))) &&
        !O->MemberRoute && !O->ProfileModelId &&
        (!SdkGet(Record,"attachments") || MdoAttachmentIdsRead(SdkGet(Record,"attachments"),Images,&Count)) &&
        (O->Resume || (Count==O->AttachmentCount && (!Count ||
            (O->AttachmentIds && !memcmp(Images,O->AttachmentIds,Count*33u))))) &&
        /* Native image admission holds the attachment lock. Never wait here
         * for an uploader holding the application stripe in the other order. */
        MdoServiceBeginEx(O->AttachmentCount!=0,&T,&P,MDO_SERVICE_SUBMIT,false,false,&Failure) &&
        MdoServiceImages(&P,O->SessionId,Images,Count,!O->Resume) &&
        MdoServiceFindSession(&T,O->SessionId,&Info,&Failure) &&
        (O->Resume || !SdkGet(Record,"expected_revision") ||
            (MdoServiceHexId(SdkField(Record,"expected_revision"),64u) &&
            MdoServiceHistoryCheck(&Info,SdkField(Record,"expected_revision"),NULL,&Failure))) &&
        Info.Status == MDO_SESSION_ACTIVE && !strcmp(Info.ModelId,P.Model) && MdoServiceAgentAllowed(&P,Info.AgentId) &&
        !strcmp(Info.AgentId,SdkField(Record,"agent_id") ? SdkField(Record,"agent_id") : "mdo.default") &&
        MdoServiceAgentAvailable(Info.AgentId) && T.Execute==MdoServiceBool(Record,"execute");
    Work->Storage=!Loaded || (Ok && !MdoServiceSealJob(Id,Record));
    if (Work->Storage) Ok=false;
    if (Ok) {
        memcpy(Work->Id,Id,sizeof(Work->Id));
        memcpy(Work->Application,P.Application,sizeof(Work->Application));
        memcpy(Work->KeyId,P.Key,sizeof(Work->KeyId));
        Work->Policy=P.Policy;
        Work->ActiveLimit=P.ActiveLimit;
        Work->Execute=T.Execute;
        cstr Format=SdkField(Record,"response_format");
        Work->Json=Format && !strcmp(Format,"json_object");
    }
    Work->HistoryChanged=!Ok && !strcmp(Failure.Code,"history_changed");
    Work->Busy=!Ok && (Failure.Status==503u || !strcmp(Failure.Code,"session_taken_over"));
    MdoServiceEnd(&T);
    xrtValueRelease(Record);
    xrtValueRelease(Final);
    return Ok;
}

static xvalue* MdoServiceOutput(cstr Id, cstr Text)
{
    char Href[96];
    snprintf(Href,sizeof(Href),"/service/v1/artifacts/%s",Id);
    size_t Size = Text ? strlen(Text) : 0u;
    size_t Preview = Size > 16384u ? 16384u : Size;
    if (Size > Preview) {
        while (Preview && ((unsigned char)Text[Preview] & 0xc0u) == 0x80u) --Preview;
    }
    xvalue* Output=xrtValueObject();
    if (Output && SdkPutUInt(Output,"bytes",Size) &&
        MdoServicePutBool(Output,"truncated",Preview < Size) &&
        xrtValueObjectSetNew(Output,XRT_STR_LITERAL("text"),xrtValueString(xrtStrViewN(Text ? Text : "", Preview))) &&
        (Preview==Size || (SdkPut(Output,"artifact_id",Id) && SdkPut(Output,"href",Href)))) return Output;
    xrtValueRelease(Output);
    return NULL;
}

/* Parse the complete reply before preview truncation. Preserve raw text and
 * usage even if the provider ignored the requested contract. Never resubmit. */
static bool MdoServiceStructured(xvalue* Record, xvalue* Output, cstr Text)
{
    xjsonreadconfig Config;
    xrtJsonReadConfigInit(&Config);
    Config.Duplicate=XJSON_DUPLICATE_REJECT;
    Config.MaxDepth=24u;
    Config.MaxValues=8192u;
    Config.MaxInputBytes=Config.MaxStringBytes=32768u;
    size_t Size=Text ? strlen(Text) : 0;
    xvalue* Object=Size && Size<=Config.MaxInputBytes ? xrtJsonRead(xrtStrViewN(Text,Size),&Config) : NULL;
    bool Valid=xrtValueType(Object)==XVALUE_OBJECT;
    bool Ok=Valid ? xrtValueObjectSet(Output,XRT_STR_LITERAL("json"),Object) :
        SdkPut(Record,"status","failed") && SdkPut(Record,"reason",
            Size>Config.MaxInputBytes ? "structured_output_too_large" : "invalid_structured_output");
    xrtValueRelease(Object);
    if (!Valid) xrtClearError();
    return Ok;
}

bool MdoServiceWorkFinish(const MdoServiceWork* Work, xwork_run_state State,
    const xwork_run_result* Result)
{
    cstr Status = State == XWORK_RUN_SUCCEEDED ? "succeeded" :
        State == XWORK_RUN_CANCELLED ? "cancelled" : "failed";
    xvalue* Record=xrtValueObject(), *Usage=xrtValueObject();
    bool Ok = Usage && Record && SdkPut(Record,"status",Status) &&
        MdoServicePutBool(Record,"terminal",true) && SdkPutUInt(Record,"ended_at",(uint64)MdoUtcUs()) &&
        (!Work->Resumes || SdkPutUInt(Record,"resumes",Work->Resumes)) &&
        SdkPutUInt(Usage,"model_calls",Work->Dispatched > Result->uModelCalls ?
            Work->Dispatched : Result->uModelCalls) &&
        SdkPutUInt(Usage,"tool_calls",Result->uToolCalls) &&
        SdkPutUInt(Usage,"input_tokens",Work->InputTokens) &&
        SdkPutUInt(Usage,"output_tokens",Work->OutputTokens) &&
        xrtValueObjectSet(Record,XRT_STR_LITERAL("usage"),Usage);
    if (Ok && State==XWORK_RUN_SUCCEEDED) {
        xvalue* Output=MdoServiceOutput(Work->Id,Result->sFinalText);
        Ok=Output && (!Work->Json || MdoServiceStructured(Record,Output,Result->sFinalText)) &&
            xrtValueObjectSet(Record,XRT_STR_LITERAL("output"),Output);
        xrtValueRelease(Output);
    }
    bool Complete=Ok;
    bool Artifact=Ok && MdoServiceBool(SdkGet(Record,"output"),"truncated");
    if (Artifact) Ok=MdoResultText(Work->Id,Result->sFinalText,strlen(Result->sFinalText));
    bool NeedText=Artifact && !Ok;
    Ok = Ok && MdoServiceJobWrite(Work->Id,true,Record);
    if (Complete && !Ok) MdoDeferResult(Work,Record,NeedText ? Result->sFinalText : NULL);
    if (Ok) MdoServiceAuditTerminal(Work->Application,Work->Id,Record);
    xrtValueRelease(Record);
    xrtValueRelease(Usage);
    return Ok;
}

#include <stdio.h>
#include "runs.h"
#include "job.h"
#include "../application/image.h"
#include "../application/submission.h"
#include "../../include/mdo/asks.h"

#define MDO_SERVICE_PENDING_LIMIT (128u * 1024u)
static xatomic32 g_MdoServiceWaiting;

static bool MdoServiceJobOwned(const MdoServicePrincipal* P, const xvalue* Job)
{
    cstr App = SdkField(Job,"app_id");
    return App && !strcmp(App,P->Application);
}

static bool MdoServiceJobView(const MdoServicePrincipal* P, cstr Id, const xvalue* Job, xvalue* Result)
{
    cstr Client = SdkField(Job,"client_request_id");
    return SdkPut(Result,"run_id",Id) && SdkPut(Result,"session_id",SdkField(Job,"session_id")) &&
        SdkPut(Result,"agent_id",SdkField(Job,"agent_id") ? SdkField(Job,"agent_id") : "mdo.default") &&
        MdoServicePutBool(Result,"execute",MdoServiceBool(Job,"execute")) &&
        SdkPut(Result,"app_id",P->Application) && SdkPut(Result,"model_id",SdkField(Job,"model_id")) &&
        SdkPutUInt(Result,"created_at",MdoServiceNumber(Job,"created_at")) &&
        (!Client || SdkPut(Result,"client_request_id",Client));
}

static bool MdoServiceHasQuestion(cstr Project, cstr Session, uint64 Native)
{
    size_t Count = 0;
    if (!Native || !MdoAskList(Project,Session,NULL,0,&Count) || !Count) return false;
    MdoAskInfo* Items = xrtCalloc(MDO_ASK_PENDING_MAX,sizeof(*Items));
    bool Found = false;
    if (Items && MdoAskList(Project,Session,Items,MDO_ASK_PENDING_MAX,&Count))
        for (size_t i=0; i<Count; ++i) if (Items[i].RunId == Native) Found=true;
    xrtFree(Items);
    return Found;
}

static bool MdoServiceRunState(const MdoServicePrincipal* P, cstr Session, cstr Id, xvalue* Result,
    uint64* Native, MdoOperationFailure* Failure)
{
    MdoSubmissionReceipt Receipt;
    MdoOperationFailure Check = {0};
    cstr State="reconciling", Reason=NULL;
    if (MdoReadSubmissionReceipt(P->Project,Session,Id,&Receipt,&Check)) {
        MdoRunInfo Info = {.Size=sizeof(Info)};
        bool Known = Receipt.RunId[0] && MdoRunGetInfo(Receipt.RunId,&Info) &&
            !strcmp(Info.SessionId,Session) && !strcmp(Info.ProjectId,P->Project);
        if (!Known || Info.Terminal) {
            MdoRunInfo Active={.Size=sizeof(Active)};
            if (MdoRunGetActive(P->Project,Session,&Active) && !strcmp(Active.Turn.Id,Id)) {
                Info=Active;
                Known=true;
            }
        }
        if (Receipt.Cancelled && (!Known || Info.Terminal)) State="cancelled";
        else if (Known && !Info.Terminal) {
            *Native=Info.AgentRunId;
            if (Info.CancelRequested || Receipt.CancelRequested) State="cancelling";
            else if (MdoServiceHasQuestion(P->Project,Session,*Native)) State="waiting_input";
            else if (Info.ModelWait) State="retrying";
            else if (Info.StorageWait) { State="waiting_service"; Reason="storage"; }
            else State="running";
        } else Reason="pending_confirmation";
    } else if (Check.Status == 404u) {
        MdoSubmissionTarget Target;
        MdoQueue Q;
        if (!MdoSubmissionResolve(xrtStrView(P->Project),xrtStrView(Session),&Target) ||
            !MdoReadSubmissions(&Target,&Q,Failure)) return false;
        size_t Index=MdoQueueFind(&Q,Id);
        if (Index!=SIZE_MAX) {
            State=Q.Paused ? "paused" : "queued";
            if (Q.Paused && Q.Error[0] && !SdkPut(Result,"reason",Q.Error)) {
                MdoQueueRelease(&Q); return false;
            }
        } else Reason="pending_confirmation";
        MdoQueueRelease(&Q);
    } else { *Failure=Check; return false; }
    return SdkPut(Result,"status",State) && MdoServicePutBool(Result,"terminal",!strcmp(State,"cancelled")) &&
        (!Reason || SdkPut(Result,"reason",Reason));
}

bool MdoServiceRunRead(MdoServiceTransaction* T, cstr Id, xvalue** Result,
    uint64* Native, MdoOperationFailure* Failure)
{
    *Native=0;
    const MdoServicePrincipal* P = T->Principal;
    if (!MdoServiceReservedRun(Id)) return MdoServiceMissing(Failure);
    xvalue* Job=NULL;
    if (!MdoServiceJobRead(Id,false,&Job)) return MdoServiceUnavailable(Failure);
    MdoSessionInfo Info;
    bool Ok = MdoServiceJobOwned(P,Job) &&
        MdoServiceFindSession(T,SdkField(Job,"session_id"),&Info,Failure);
    if (!Ok && !Failure->Status) MdoServiceMissing(Failure);
    if (Ok) {
        Ok = MdoServiceJobRead(Id,true,Result);
        if (Ok && !*Result) {
            *Result=xrtValueObject();
            Ok=*Result && MdoServiceRunState(P,Info.Id,Id,*Result,Native,Failure);
            if (Ok && !strcmp(SdkField(*Result,"status"),"queued") && !MdoServiceDispatchOpen(Job))
                Ok=SdkPut(*Result,"status","paused") && SdkPut(*Result,"reason","service_suspended");
        }
        Ok=Ok && MdoServiceJobView(P,Id,Job,*Result);
    }
    xrtValueRelease(Job);
    return Ok;
}

#include "index.inc.c"
#include "control.inc.c"

/* The application stripe protects this plan until publication. Do not
 * persist an admission or advance the index until the job is staged. */
bool MdoServicePreparePending(MdoServiceTransaction* T, cstr Id, MdoOperationFailure* Failure)
{
    const MdoServicePrincipal* P=T->Principal;
    char Path[128];
    snprintf(Path,sizeof(Path),"service/apps/%s/pending.json",P->Application);
    xvalue* Old=NULL, *Pending=xrtValueArray();
    bool Ok=Pending && MdoServiceRead(Path,MDO_SERVICE_PENDING_LIMIT,&Old);
    T->Pending=Pending;
    const xvalue* Previous=SdkGet(Old,"items");
    size_t Count=xrtValueCount(Previous);
    if (Old && (xrtValueType(Previous)!=XVALUE_ARRAY || Count>1000u ||
        !SdkUInt(SdkGet(Old,"total"),&T->PendingTotal) || T->PendingTotal<Count)) Ok=false;
    /* The persisted list overestimates outstanding work. Defer expensive
     * reconciliation until the next batch or any capacity decision, including
     * a reduced limit. Never use a stale entry as evidence of a free slot. */
    bool Sweep=Count>=P->QueueLimit || T->PendingTotal%32u==0u;
    for (size_t i=0; Ok && i<Count; ++i) {
        xvalue* Item=xrtValueArrayGet(Previous,i);
        cstr Other=SdkText(Item);
        if (!MdoServiceHexId(Other,32) || !MdoServiceReservedRun(Other)) { Ok=false; break; }
        if (!strcmp(Id,Other)) { T->PendingIndexed=true; continue; }
        if (!Sweep) {
            Ok=xrtValueArrayAppend(Pending,Item);
            continue;
        }
        xvalue* Final=NULL;
        Ok=MdoServiceJobRead(Other,true,&Final);
        if (Ok && !MdoServiceBool(Final,"terminal")) {
            xvalue* Job=NULL;
            Ok=MdoServiceJobRead(Other,false,&Job) && MdoServiceJobOwned(P,Job);
            if (Ok) {
                cstr Session=SdkField(Job,"session_id");
                if (!MdoServiceHexId(Session,32)) Ok=false;
                else if (Final || !MdoSubmissionCancellationConfirmed(P->Project,Session,Other))
                    Ok=xrtValueArrayAppend(Pending,Item);
            }
            xrtValueRelease(Job);
        }
        xrtValueRelease(Final);
    }
    xrtValueRelease(Old);
    if (!Ok || (!T->PendingIndexed && T->PendingTotal==UINT64_MAX)) return MdoServiceUnavailable(Failure);
    return xrtValueCount(Pending)<P->QueueLimit ||
        MdoOperationFail(Failure,429,"application_busy","Application work limit reached");
}

static bool MdoServicePending(MdoServiceTransaction* T, cstr Id, MdoOperationFailure* Failure)
{
    const MdoServicePrincipal* P=T->Principal;
    char Path[128];
    snprintf(Path,sizeof(Path),"service/apps/%s/pending.json",P->Application);
    xvalue* Next=xrtValueObject(), *Intent=T->Intent;
    /* Do not consume an application slot when callback storage is full.
     * A staged request without an index or a queue item can be retried by
     * its original intent. The outbox worker also checks the app stripe. */
    bool Ok=Next && T->Pending && MdoServiceAllowed(P,MDO_SERVICE_SUBMIT) &&
        MdoServicePutBool(Intent,"staging",true) && MdoServiceJobWrite(Id,false,Intent) &&
        MdoServiceHookRegister(Intent,Failure) && (T->PendingIndexed || MdoServiceIndexInsert(P,T->PendingTotal,Id)) &&
        SdkPutUInt(Next,"total",T->PendingTotal+(T->PendingIndexed?0u:1u)) &&
        xrtValueArrayAppendNew(T->Pending,SdkString(Id)) &&
        xrtValueObjectSet(Next,XRT_STR_LITERAL("items"),T->Pending) &&
        MdoServiceWrite(Path,MDO_SERVICE_PENDING_LIMIT,Next);
    xrtValueRelease(Next);
    return Ok;
}

static bool MdoServicePublishInput(MdoServiceTransaction* T, MdoServiceRequest* R,
    MdoSessionInfo* Info, char Id[33], MdoOperationFailure* Failure)
{
    const MdoServicePrincipal* P=T->Principal;
    cstr Prompt=SdkField(R->Input,"input"), Busy=SdkField(R->Input,"if_busy");
    cstr Client=SdkField(R->Input,"client_request_id");
    cstr Format=SdkField(R->Input,"response_format");
    if (SdkGet(R->Input,"response_format") && (!Format || (strcmp(Format,"text") && strcmp(Format,"json_object"))))
        return MdoServiceInvalid(Failure,"Expected text or json_object");
    cstr Expected=SdkField(R->Input,"expected_revision");
    if (SdkGet(R->Input,"expected_revision") && (!MdoServiceHexId(Expected,64u) || !SdkField(R->Input,"session_id")))
        return MdoServiceInvalid(Failure,"Specify session_id and its history_revision");
    bool Reject=Busy && !strcmp(Busy,"reject");
    if (!Prompt || !MdoQueueText(xrtStrView(Prompt),false) ||
        (SdkGet(R->Input,"if_busy") && (!Busy || (!Reject && strcmp(Busy,"queue")))) ||
        (SdkGet(R->Input,"client_request_id") && !MdoServiceText(Client,128u)))
        return MdoServiceInvalid(Failure,"Expected input, optional client request ID and queue or reject");
    MdoTurnSubmission Input={.Managed=true,.RejectBusy=Reject};
    const xvalue* Images=SdkGet(R->Input,"attachments");
    if (Images && (!SdkField(R->Input,"session_id") ||
        !MdoAttachmentIdsRead(Images,Input.Attachments,&Input.AttachmentCount) || !Input.AttachmentCount))
        return MdoServiceInvalid(Failure,"Specify session_id and one to four distinct attachment IDs");
    if (!MdoServiceIntent(T,R,"submit",Failure)) return false;
    if (T->Repeated) {
        cstr Previous=SdkField(T->Intent,"run_id");
        if (!MdoServiceReservedRun(Previous) || !MdoServiceHexId(Previous,32)) return MdoServiceUnavailable(Failure);
        memcpy(Id,Previous,33);
    } else {
        if (!MdoServiceRandom(Id,16)) return false;
        memcpy(Id,MDO_SERVICE_RUN_PREFIX,sizeof(MDO_SERVICE_RUN_PREFIX)-1);
        if (!SdkPut(T->Intent,"run_id",Id)) return false;
    }
    bool Created=false;
    if (!MdoServiceSelectSession(T,R->Input,Info,&Created,Failure)) return false;
    if (T->Repeated) {
        xvalue* Prior=NULL;
        if (!MdoServiceJobRead(Id,false,&Prior)) return MdoServiceUnavailable(Failure);
        if (Prior) {
            bool Same=MdoServiceJobOwned(P,Prior) && SdkField(Prior,"session_id") &&
                !strcmp(SdkField(Prior,"session_id"),Info->Id);
            bool Staging=MdoServiceBool(Prior,"staging");
            xrtValueRelease(Prior);
            if (!Same) return MdoServiceMissing(Failure);
            xvalue* Final=NULL;
            if (!MdoServiceJobRead(Id,true,&Final)) return MdoServiceUnavailable(Failure);
            if (Final) {
                cstr State=SdkField(Final,"status"), Reason=SdkField(Final,"reason");
                bool Accepted=!State || strcmp(State,"rejected") ||
                    MdoOperationFail(Failure,(uint16)MdoServiceNumber(Final,"http_status"),
                        Reason ? Reason : "rejected","The original submission was rejected");
                xrtValueRelease(Final);
                return Accepted;
            }
            /* Only fill an interrupted pre-publication gap. Queue insertion
             * checks cancellation, withdrawal and prior claims under its lock.
             * Workers seal staging before they can reserve execution. */
            if (!Staging) return true;
        }
        if (P->Policy!=MdoServiceNumber(T->Intent,"policy") ||
            !SdkField(T->Intent,"key_id") || strcmp(P->Key,SdkField(T->Intent,"key_id"))) return MdoServiceMissing(Failure);
    }
    if (Expected && (!MdoServiceHistoryCheck(Info,Expected,NULL,Failure) ||
        !SdkPut(T->Intent,"expected_revision",Expected))) return false;
    if (strcmp(P->Model,Info->ModelId) || !MdoServiceAgentAllowed(P,Info->AgentId))
        return MdoOperationFail(Failure,409,"profile_changed","Session profile no longer matches the application");
    if (!MdoServiceAgentAvailable(Info->AgentId))
        return MdoOperationFail(Failure,409,"agent_unavailable","The authorized main Agent is not available");
    if (Images) {
        if (!MdoServiceImages(P,Info->Id,Input.Attachments,Input.AttachmentCount,false))
            return MdoServiceMissing(Failure);
        if (!MdoImageModelSupported(Info->ModelId))
            return MdoOperationFail(Failure,422,"image_model_unsupported","The model cannot accept images");
        if (!xrtValueObjectSet(T->Intent,XRT_STR_LITERAL("attachments"),Images)) return false;
    }
    MdoSubmissionTarget Target;
    if (!MdoSubmissionResolve(xrtStrView(P->Project),xrtStrView(Info->Id),&Target)) return MdoServiceMissing(Failure);
    if (Reject) {
        MdoRunInfo Active={.Size=sizeof(Active)};
        if (MdoRunGetActive(P->Project,Info->Id,&Active)) return MdoOperationFail(Failure,409,"session_busy","Session is busy");
    }
    char Hash[65];
    /* An interrupted publication still needs a slot. Previously published
     * or terminal requests returned above, even if the application is full. */
    if (T->Repeated && !MdoServicePreparePending(T,Id,Failure)) return false;
    if (!MdoServiceSharedInput(T,Info->Id,Id,&Prompt,Failure)) return false;
    if (Format && !strcmp(Format,"json_object")) {
        static const char Suffix[]="\n\n[Response format] Return only a single valid JSON object. Do not use Markdown fences.";
        size_t Size=strlen(Prompt)+sizeof(Suffix);
        char* Combined=xrtMalloc(Size);
        if (!Combined) return MdoServiceUnavailable(Failure);
        snprintf(Combined,Size,"%s%s",Prompt,Suffix);
        xrtFree(T->Combined);
        Prompt=T->Combined=Combined;
        if (!MdoQueueText(xrtStrView(Prompt),false))
            return MdoServiceInvalid(Failure,"The formatted prompt exceeds the input limit");
        if (!SdkPut(T->Intent,"response_format",Format)) return false;
    }
    if (!MdoServiceDigest(Prompt,strlen(Prompt),Hash) || !SdkPut(T->Intent,"hash",Hash) ||
        !SdkPut(T->Intent,"agent_id",Info->AgentId) || !MdoServicePutBool(T->Intent,"execute",T->Execute) ||
        !SdkPut(T->Intent,"app_id",P->Application) || !SdkPut(T->Intent,"model_id",P->Model) ||
        (Client && !SdkPut(T->Intent,"client_request_id",Client)) ||
        !MdoServicePending(T,Id,Failure)) return false;
    Input.Text=xrtStrView(Prompt);
    memcpy(Input.Id,Id,33);
    MdoQueue Queue;
    bool Inserted=false;
    if (!MdoSubmitTurn(&Target,&Input,&Queue,&Inserted,Failure)) {
        if (!Failure->MayHaveExecuted) {
            xvalue* Rejected=xrtValueObject();
            if (Rejected && SdkPut(Rejected,"status","rejected") &&
                MdoServicePutBool(Rejected,"terminal",true) &&
                SdkPutUInt(Rejected,"http_status",Failure->Status ? Failure->Status : 503u) &&
                SdkPut(Rejected,"reason",Failure->Code))
                (void)MdoServiceJobWrite(Id,true,Rejected);
            xrtValueRelease(Rejected);
        }
        return false;
    }
    MdoQueueRelease(&Queue);
    Failure->MayHaveExecuted=true;
    return MdoServiceSealJob(Id,T->Intent) || MdoServiceUnavailable(Failure);
}

static bool MdoServiceViewRun(const MdoServicePrincipal* P, cstr Id, xvalue** Result, MdoOperationFailure* Failure)
{
    MdoServiceTransaction T;
    uint64 Native;
    if (!MdoServiceBegin(&T,P,MDO_SERVICE_READ,false,false,Failure)) return false;
    bool Ok=MdoServiceRunRead(&T,Id,Result,&Native,Failure);
    MdoServiceEnd(&T);
    return Ok;
}

bool MdoServiceSubmit(MdoServiceRequest* R, uint16* Status, xvalue** Result, MdoOperationFailure* Failure)
{
    uint64 Wait=0;
    if (R->Target.Query.Size || !MdoServiceFields(R->Input,
        "project_id agent_id external_id session_id input attachments expected_revision response_format if_busy client_request_id wait_ms") ||
        (SdkGet(R->Input,"wait_ms") && (!SdkUInt(SdkGet(R->Input,"wait_ms"),&Wait) || Wait>30000u)))
        return MdoServiceInvalid(Failure,"Unexpected run field or wait_ms outside 0..30000");
    MdoServiceTransaction T;
    uint32 Scope=MDO_SERVICE_SUBMIT | (SdkGet(R->Input,"attachments") ? MDO_SERVICE_FILES : 0u);
    if (!MdoServiceBegin(&T,&R->Caller,Scope,true,false,Failure)) return false;
    MdoSessionInfo Info;
    char Id[33];
    bool Ok=MdoServicePublishInput(&T,R,&Info,Id,Failure);
    bool Repeated = T.Repeated, Execute = T.Execute;
    MdoServiceEnd(&T);
    if (!Ok) return false;
    Failure->MayHaveExecuted=true;
    *Status=202u;
    if ((!Wait && !Repeated) || !(R->Caller.Scopes & MDO_SERVICE_READ)) {
        *Result=xrtValueObject();
        return *Result && SdkPut(*Result,"session_id",Info.Id) && SdkPut(*Result,"run_id",Id) &&
            SdkPut(*Result,"agent_id",Info.AgentId) && MdoServicePutBool(*Result,"execute",Execute) &&
            SdkPut(*Result,"status","queued") && MdoServicePutBool(*Result,"terminal",false);
    }
    bool Held=Wait && xrtAtomic32FetchAdd(&g_MdoServiceWaiting,1u,XMEMORY_RELAXED)<2u;
    uint64 Until=MdoDeadlineAfterUs(Wait*1000u);
    for (;;) {
        xrtValueRelease(*Result);
        *Result=NULL;
        Ok=MdoServiceViewRun(&R->Caller,Id,Result,Failure);
        if (!Ok) break;
        if (MdoServiceBool(*Result,"terminal")) {
            *Status=200u;
            break;
        }
        cstr State=SdkField(*Result,"status");
        if (!Held || !State || !strcmp(State,"waiting_input") || !strcmp(State,"paused") ||
            xrtCancelRequested(R->Connection->Stop) || MdoDeadlineExpired(Until)) break;
        xrtSleep(50);
    }
    if (Wait) xrtAtomic32FetchSub(&g_MdoServiceWaiting,1u,XMEMORY_RELAXED);
    return Ok;
}

#include "artifacts.inc.c"
#include "questions.inc.c"
#include "events.inc.c"

bool MdoServiceRunResource(MdoServiceRequest* R, cstr Id, xstrview Tail, uint16* Status,
    xvalue** Result, MdoOperationFailure* Failure)
{
    (void)Status;
    bool Get=R->Head->MethodCode==XHTTP_METHOD_GET;
    if (xrtStrEqual(Tail,XRT_STR_LITERAL("/questions")) ||
        (Tail.Size>=11u && !memcmp(Tail.Data,"/questions/",11u)))
        return MdoServiceQuestionResource(R,Id,Tail,Result,Failure);
    if (Get && !R->Target.Query.Size && xrtStrEqual(Tail,XRT_STR_LITERAL("/events")))
        return MdoServiceEventStream(R,Id,Failure);
    if (!Tail.Size && Get && !R->Target.Query.Size)
        return MdoServiceViewRun(&R->Caller,Id,Result,Failure);
    if (!Get && xrtStrEqual(Tail,XRT_STR_LITERAL("/cancel")) && !R->Target.Query.Size &&
        !xrtValueCount(R->Input)) {
        MdoServiceTransaction T;
        if (!MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_CANCEL,true,true,Failure)) return false;
        uint64 Native;
        MdoSubmissionTarget Target;
        xvalue* View=NULL;
        bool Ok=MdoServiceRunRead(&T,Id,&View,&Native,Failure) &&
            MdoServiceIntent(&T,R,"cancel",Failure) &&
            (T.Repeated || MdoServiceSaveIntent(&T,Failure));
        if (Ok && !MdoServiceBool(View,"terminal")) {
            Ok=MdoSubmissionResolve(xrtStrView(R->Caller.Project),xrtStrView(SdkField(View,"session_id")),&Target) &&
                MdoCancelSubmission(&Target,Id,false,Failure);
        }
        xrtValueRelease(View);
        if (Ok) {
            Ok=MdoServiceRunRead(&T,Id,Result,&Native,Failure);
            if (Ok && !(R->Caller.Scopes & MDO_SERVICE_READ)) {
                xrtValueObjectRemove(*Result,XRT_STR_LITERAL("output"));
                xrtValueObjectRemove(*Result,XRT_STR_LITERAL("usage"));
            }
        }
        MdoServiceEnd(&T);
        return Ok;
    }
    return MdoOperationFail(Failure,404u,"route_not_found","Unknown service endpoint");
}

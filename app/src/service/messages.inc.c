#include "../application/history.h"
#include "job.h"
#include <stdio.h>

/* Opaque, generation-bound cursors. A delta with a stale cursor must fail,
 * even though the UI deliberately falls back to a new base page. */
static bool MdoServiceMessageCursor(cstr Cursor, char Epoch[65], MdoHistoryWindow* Window)
{
    if (!Cursor) return true;
    if (strlen(Cursor)!=81u || (Cursor[64]!='b' && Cursor[64]!='f')) return false;
    memcpy(Epoch,Cursor,64);
    Epoch[64]=0;
    if (!MdoServiceHexId(Epoch,64u) || !MdoServiceHexId(Cursor+65,16u)) return false;
    uint64 Offset=0;
    for (size_t i=65; i<81; ++i) {
        char C=Cursor[i];
        Offset=(Offset<<4)|(uint64)(C>='a' ? C-'a'+10 : C-'0');
    }
    Window->Epoch=Epoch;
    if (Cursor[64]=='b') {
        Window->HasScanBefore=true;
        Window->ScanBefore=Offset;
    } else Window->After=Offset;
    return true;
}

static bool MdoServiceMessageAppend(xvalue* Items, const MdoSessionEventInfo* Event, bool User, cstr Run)
{
    xvalue* Message=xrtValueObject();
    char Id[32];
    snprintf(Id,sizeof(Id),"m%llu",(unsigned long long)Event->EventId);
    bool Ok=Message && SdkPut(Message,"message_id",Id) &&
        SdkPut(Message,"role",User ? "user" : "assistant") &&
        SdkPut(Message,"source",User ? (Run[0] ? "application" : "local") : "assistant") &&
        (!Run[0] || SdkPut(Message,"run_id",Run)) &&
        SdkPutUInt(Message,"created_at",(uint64)Event->OccurredAt) &&
        SdkPut(Message,"text",Event->Text) && MdoServicePutBool(Message,"truncated",Event->TextTruncated) &&
        xrtValueArrayAppend(Items,Message);
    xrtValueRelease(Message);
    return Ok;
}

/* Never serialize a raw event. Publish an assistant message only at a
 * successful root finish, using the final model turn rather than its tools,
 * reasoning, intermediate progress, diagnostics or cancellation reason. */
static bool MdoServiceProjectMessages(MdoServiceTransaction* T, cstr Session,
    const MdoHistoryWindow* Window, xvalue** Result, MdoOperationFailure* Failure)
{
    MdoConversationPageInfo Page={0};
    MdoSessionEventSnapshot* Snapshot=MdoReadMessages(T->Principal->Project,Session,Window,&Page,Failure);
    if (!Snapshot) return false;
    bool Ok=true;
    if (Window->Epoch && (strcmp(Window->Epoch,Page.Epoch) || (!Window->HasScanBefore && !Page.Delta)))
        Ok=MdoOperationFail(Failure,409,"cursor_expired","Read a new conversation page");
    *Result=xrtValueObject();
    xvalue* Items=xrtValueArray();
    Ok=Ok && *Result && Items;
    char Run[33]={0};
    MdoSessionEventInfo Last={0};
    uint64 After=MdoSessionEventSnapshotNextCursor(Snapshot);
    uint64 Pending=0;
    for (size_t i=0; Ok && i<MdoSessionEventSnapshotCount(Snapshot); ++i) {
        MdoSessionEventInfo E={.Size=sizeof(E)};
        if (!MdoSessionEventSnapshotAt(Snapshot,i,&E) || E.AgentDepth) continue;
        if (E.Kind==XWORK_EVENT_AGENT_START && (E.UserMessageSequence || E.SchemaVersion<3u)) {
            Pending=E.EventId;
            Run[0]=0;
            Last.EventId=0;
            if (MdoServiceReservedRun(E.QueueItemId)) {
                xvalue* Job=NULL;
                if (MdoServiceJobRead(E.QueueItemId,false,&Job) && SdkField(Job,"app_id") &&
                    !strcmp(SdkField(Job,"app_id"),T->Principal->Application) &&
                    SdkField(Job,"session_id") && !strcmp(SdkField(Job,"session_id"),Session))
                    memcpy(Run,E.QueueItemId,sizeof(Run));
                xrtValueRelease(Job);
            }
            if (!E.GoalContinuation) Ok=MdoServiceMessageAppend(Items,&E,true,Run);
        } else if (E.Kind==XWORK_EVENT_MODEL_START) Last.EventId=0;
        else if (E.Kind==XWORK_EVENT_MODEL_TEXT_DELTA && E.Text && E.Text[0]) Last=E;
        else if (E.Kind==XWORK_EVENT_AGENT_DONE) {
            if (E.Success && Last.EventId && Last.RunId==E.RunId)
                Ok=MdoServiceMessageAppend(Items,&Last,false,Run);
            Last.EventId=Pending=0;
            Run[0]=0;
        }
    }
    /* Revisit in-progress turns on the next poll. IDs remain stable so a
     * client can merge the previously visible user message by message_id. */
    if (Pending) After=Pending-1u;
    char Cursor[96];
    snprintf(Cursor,sizeof(Cursor),"%sf%016llx",Page.Epoch,(unsigned long long)After);
    Ok=Ok && SdkPut(*Result,"after",Cursor) && MdoServicePutBool(*Result,"incomplete",Page.NoticeCount!=0) &&
        xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Items);
    if (Ok && !Page.Delta && Page.HasMore && Page.HasScanBefore) {
        snprintf(Cursor,sizeof(Cursor),"%sb%016llx",Page.Epoch,(unsigned long long)Page.NextScanBefore);
        Ok=SdkPut(*Result,"before",Cursor);
    }
    xrtValueRelease(Items);
    MdoSessionEventSnapshotRelease(Snapshot);
    return Ok;
}

static bool MdoServiceMessages(MdoServiceRequest* R, cstr Session, xvalue** Result,
    MdoOperationFailure* Failure)
{
    xvalue* Query=MdoServiceQuery(R->Target.Query,"cursor limit",Failure);
    if (!Query) return false;
    MdoHistoryWindow Window={.Limit=4u,.WholeTurns=true};
    char Epoch[65];
    bool Ok=(!SdkGet(Query,"limit") || (MdoServicePageLimit(Query,&Window.Limit,Failure) && Window.Limit<=4u)) &&
        MdoServiceMessageCursor(SdkField(Query,"cursor"),Epoch,&Window);
    xrtValueRelease(Query);
    if (!Ok) return MdoServiceInvalid(Failure,"Expected a conversation cursor and one to four turns");
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_READ,false,false,Failure)) return false;
    MdoSessionInfo Info;
    Ok=MdoServiceFindSession(&T,Session,&Info,Failure) &&
        MdoServiceProjectMessages(&T,Session,&Window,Result,Failure);
    MdoServiceEnd(&T);
    return Ok;
}

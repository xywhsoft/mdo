#include "../application/receipt.inc.c"

static bool MdoQueueStatusReply(MdoApiContext* Context, const char* Project,
    const char* Session, const char* Id)
{
    MdoSubmissionReceipt Receipt;
    MdoOperationFailure Failure = {0};
    if (!MdoReadSubmissionReceipt(Project, Session, Id, &Receipt, &Failure))
        return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    xvalue* Data = xrtValueObject();
    bool Ok = Data && MdoApiValueSetString(Data, "id", Id) &&
        MdoApiValueSetString(Data, "state", Receipt.State) &&
        MdoApiValueSetString(Data, "phase", Receipt.Phase) &&
        MdoApiValueSetBool(Data, "executed", Receipt.Input != 0u) &&
        (!Receipt.Input || MdoApiValueSetUInt(Data, "input_event_id", Receipt.Input)) &&
        MdoApiValueSetBool(Data, "terminal", Receipt.Terminal) &&
        MdoApiValueSetBool(Data, "cancel_requested", Receipt.CancelRequested) &&
        (!Receipt.Cancelled || MdoApiValueSetUInt(Data, "after_event_id", Receipt.Anchor)) &&
        (!Receipt.Cancelled || MdoApiValueSetBool(Data, "retained_input", Receipt.Retained)) &&
        (!Receipt.RunId[0] || MdoApiValueSetString(Data, "run_id", Receipt.RunId));
    if ( !Ok ) { xrtValueRelease(Data); return MdoApiReplyError(Context,
        503u, "queue_unavailable", "The message status could not be built", NULL); }
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

bool MdoApiQueueCancelRoute(MdoApiContext* Context)
{
    MdoSubmissionTarget Target;
    char Id[33];
    if (Context->ParamCount != 3u ||
        !MdoSubmissionResolve(Context->Params[0], Context->Params[1], &Target) ||
        !MdoQueueId(Context->Params[2], Id)) return MdoApiReplyError(Context,
        404u, "session_not_found", "The session does not exist", NULL);
    if (Target.Status != MDO_SESSION_ACTIVE) return MdoApiReplyError(Context,
        409u, "session_state_conflict", "The session must be active", NULL);
    const xhttp1head* Head = Context->Request->head;
    if ( ((Head->Flags & (uint32)XHTTP1_CONTENT_LENGTH) && Head->ContentLength) ||
         (Head->Flags & (uint32)XHTTP1_TRANSFER_ENCODING) )
        return MdoApiReplyError(Context, 400u, "body_not_allowed", "This operation does not accept a body", NULL);
    MdoOperationFailure Failure = {0};
    bool Ok = MdoCancelSubmission(&Target, Id, true, &Failure);
    if (Context->ApplicationResponse)
        Context->ApplicationResponse->MayHaveCompleted = Failure.MayHaveExecuted;
    if (!Ok) return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    return MdoQueueStatusReply(Context, Target.Project, Target.Session, Id);
}

bool MdoApiQueueStageReplacement(MdoApiContext* Context, const char* Id, const xvalue* Input)
{
    /* Store the edited payload before cutting any history. A held staged
     * input cannot be promoted by ordinary queue recovery or another page. */
    const xvalue* Text = xrtValueObjectGet(Input, XRT_STR_LITERAL("text"));
    const xvalue* Images = xrtValueObjectGet(Input, XRT_STR_LITERAL("attachments"));
    const xvalue* Profile = xrtValueObjectGet(Input, XRT_STR_LITERAL("profile"));
    if (xrtValueType(Input) != XVALUE_OBJECT || xrtValueCount(Input) != 3u ||
        xrtValueType(Text) != XVALUE_STRING || !Images || !Profile) return false;
    xvalue* Body = xrtValueObject();
    bool Ok = Body && MdoApiValueSetString(Body, "id", Id) &&
        xrtValueObjectSetNew(Body, XRT_STR_LITERAL("text"), xrtValueClone(Text)) &&
        xrtValueObjectSetNew(Body, XRT_STR_LITERAL("attachments"), xrtValueClone(Images)) &&
        xrtValueObjectSetNew(Body, XRT_STR_LITERAL("profile"), xrtValueClone(Profile)) &&
        MdoApiValueSetBool(Body, "first", true) && MdoApiValueSetBool(Body, "stage", true) &&
        MdoApiValueSetBool(Body, "managed", true) && MdoApiValueSetBool(Body, "hold_for_edit", true);
    MdoApiContext Staged = *Context;
    MdoApplicationResponse Response = {0};
    Staged.ApplicationBody = Body; Staged.ApplicationResponse = &Response;
    if (Ok) (void)MdoApiQueueRoute(&Staged);
    Ok = Ok && (Response.Status == 200u || Response.Status == 201u);
    if (Ok) {
        xvalue* Reply = xrtJsonParse(xrtStrViewN(Response.Body, Response.Bytes));
        const xvalue* Items = xrtValueObjectGet(xrtValueObjectGet(Reply, XRT_STR_LITERAL("data")), XRT_STR_LITERAL("items"));
        bool Held = false;
        for (size_t i = 0u; i < xrtValueCount(Items); ++i) {
            const xvalue* Item = xrtValueArrayGet(Items, i); xstrview Stored;
            if (MdoQueueString(Item, "id", &Stored) && Stored.Size == 32u && !memcmp(Stored.Data, Id, 32u))
                Ok = MdoQueueBool(Item, "hold_for_edit", &Held) && Held;
        }
        Ok = Ok && Held; xrtValueRelease(Reply);
    }
    xrtValueRelease(Body); xrtFree(Response.Body); xrtFree(Response.ContentType); xrtFree(Response.Revision);
    return Ok;
}

bool MdoApiQueueCommitReplacement(const char* Project, const char* Session, const char* Id)
{
    char Path[MDO_SESSION_PATH_CAPACITY]; MdoQueue Queue;
    if (!MdoQueueRunPath(Path, Project, Session)) return false;
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoQueueRead(Path, Project, Session, &Queue);
    if (Ok) {
        size_t Index = MdoQueueFind(&Queue, Id);
        bool Cancelled = false;
        Ok = MdoQueueCancelled(Project, Session, Id, &Cancelled) && !Cancelled;
        if (Ok && Index != SIZE_MAX && Queue.Items[Index].HoldForEdit && Queue.Items[Index].State == MDO_QUEUE_STAGED) {
            Queue.Items[Index].HoldForEdit = false; Queue.Items[Index].State = MDO_QUEUE_PENDING;
            Queue.Managed = true; Queue.Paused = false; Queue.Error[0] = '\0';
            Queue.LastRunId[0] = '\0'; Queue.CancelRunId[0] = '\0';
            Ok = MdoQueueWrite(Path, &Queue);
        } else if (Ok) {
            if (Index != SIZE_MAX) Ok = !Queue.Items[Index].HoldForEdit &&
                (Queue.Items[Index].State == MDO_QUEUE_PENDING || Queue.Items[Index].State == MDO_QUEUE_SENDING);
            else { bool Exists; char Run[MDO_RUN_ID_CAPACITY];
                Ok = MdoQueueReceiptRead(Project, Session, Id, &Exists, Run) && Exists && Run[0]; }
        }
    }
    MdoQueueRelease(&Queue); xrtMutexUnlock(g_MdoQueueLock);
    if (Ok) MdoApiLiveChanged(NULL);
    return Ok;
}

/* Included by the queue storage owner so the entire decision uses the same
 * mutex, sidecar readers, atomic writer and scheduler wake-up. */
#include "submission.h"

bool MdoSubmissionResolve(xstrview Project, xstrview Session, MdoSubmissionTarget* Target)
{
    if (!MdoQueueCaptureId(Project, Target->Project, sizeof(Target->Project)) ||
        !MdoQueueCaptureId(Session, Target->Session, sizeof(Target->Session)) ||
        !MdoQueueRunPath(Target->Path, Target->Project, Target->Session)) return false;
    xwork_error Error = {0};
    MdoSession* Loaded = MdoSessionLoad(Target->Project, Target->Session, &Error);
    if (!Loaded) return false;
    MdoSessionInfo Info = {.Size = sizeof(Info)};
    bool Ok = MdoSessionGetInfo(Loaded, &Info);
    MdoSessionRelease(Loaded);
    if (Ok) Target->Status = Info.Status;
    return Ok;
}

static bool MdoSubmissionUnavailable(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 503u, "queue_unavailable", "The queue could not be read or saved");
}

bool MdoReadSubmissions(const MdoSubmissionTarget* Target, MdoQueue* Snapshot,
    MdoOperationFailure* Failure)
{
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoQueueRead(Target->Path, Target->Project, Target->Session, Snapshot);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Ok) return true;
    MdoQueueRelease(Snapshot);
    return MdoSubmissionUnavailable(Failure);
}

static bool MdoSubmitLocked(const MdoSubmissionTarget* Target, const MdoTurnSubmission* Input,
    cstr Predecessor, MdoQueue* Queue, bool* Created, MdoOperationFailure* Failure)
{
    cstr Project = Target->Project, Session = Target->Session, Id = Input->Id;
    bool Consumed = false;
    if (!MdoQueueRead(Target->Path, Project, Session, Queue) ||
        !MdoQueueCancelled(Project, Session, Id, &Consumed)) return MdoSubmissionUnavailable(Failure);
    size_t Index = MdoQueueFind(Queue, Id);
    if (!Consumed && Index != SIZE_MAX) {
        const MdoQueueItem* Item = &Queue->Items[Index];
        if (Item->TextSize != Input->Text.Size ||
            (Item->TextSize && memcmp(Item->Text, Input->Text.Data, Item->TextSize)) ||
            Item->AttachmentCount != Input->AttachmentCount || Item->Priority != Input->Priority ||
            memcmp(Item->Attachments, Input->Attachments, sizeof(Item->Attachments)) ||
            !MdoComposerProfileEqual(&Item->Profile, &Input->Profile))
            return MdoOperationFail(Failure, 409u, "queue_id_conflict",
                "The queue item ID already has different text");
        return true;
    }
    char Run[MDO_RUN_ID_CAPACITY];
    if ((!Consumed && !MdoQueueReceiptRead(Project, Session, Id, &Consumed, Run)) ||
        (!Consumed && !MdoQueueWithdrawn(Project, Session, Id, &Consumed)))
        return MdoSubmissionUnavailable(Failure);
    if (Consumed) return MdoOperationFail(Failure, 409u, "queue_item_consumed",
        "This queue item already started a run");
    if (Input->RejectBusy && (Predecessor[0] || Queue->Paused || MdoQueueHasWorkItems(Queue)))
        return MdoOperationFail(Failure, 409u, "session_busy", "This session already has pending work");
    if (Queue->Count >= MDO_QUEUE_MAX_ITEMS)
        return MdoOperationFail(Failure, 422u, "queue_full", "The queue has reached its item limit");
    if (Input->Managed && (!Queue->Count || (MdoQueueIdleForGoal(Queue) && !Queue->Paused) ||
        (Input->ResumeStopped && Queue->Paused && !strcmp(Queue->Error, "queue_stopped")))) {
        Queue->Paused = false;
        Queue->Error[0] = 0;
        snprintf(Queue->LastRunId, sizeof(Queue->LastRunId), "%s", Predecessor);
        Queue->CancelRunId[0] = 0;
    }
    Queue->Managed = Queue->Managed || Input->Managed;
    if (!MdoQueueInsert(Queue, Id, Input->Text, Input->Attachments, Input->AttachmentCount,
        Input->First, Input->Priority, Input->Stage ? MDO_QUEUE_STAGED : MDO_QUEUE_PENDING,
        &Input->Profile)) return MdoSubmissionUnavailable(Failure);
    Queue->Items[MdoQueueFind(Queue, Id)].HoldForEdit = Input->HoldForEdit;
    bool TooLarge = false;
    if (!MdoQueueWriteWithLimitStatus(Target->Path, Queue, &TooLarge)) {
        if (TooLarge) return MdoOperationFail(Failure, 413u, "input_document_too_large",
            "Session input storage capacity exceeded");
        return MdoSubmissionUnavailable(Failure);
    }
    *Created = true;
    Failure->MayHaveExecuted = true;
    return true;
}

bool MdoSubmitTurn(const MdoSubmissionTarget* Target, const MdoTurnSubmission* Input,
    MdoQueue* Snapshot, bool* Created, MdoOperationFailure* Failure)
{
    *Created = false;
    memset(Snapshot, 0, sizeof(*Snapshot));
    if (Target->Status != MDO_SESSION_ACTIVE)
        return MdoOperationFail(Failure, 409u, "session_state_conflict",
            "The session must be active before queueing a prompt");
    char Checked[33];
    bool Valid = MdoQueueId(xrtStrView(Input->Id), Checked) &&
        MdoQueueText(Input->Text, Input->AttachmentCount != 0u) && Input->AttachmentCount <= 4u &&
        (!Input->HoldForEdit || Input->Stage) &&
        (!Input->ResumeStopped || (Input->Managed && !Input->Stage));
    bool Locked = false;
    if (Valid && Input->AttachmentCount) {
        Locked = MdoApiAttachmentLock();
        if (!Locked) return MdoOperationFail(Failure, 503u, "attachment_unavailable",
            "Attachment storage is unavailable");
        Valid = MdoAttachmentIdsExist(Target->Project, Target->Session,
            Input->Attachments, Input->AttachmentCount);
    }
    if (!Valid) {
        if (Locked) MdoApiAttachmentUnlock();
        return MdoOperationFail(Failure, 422u, "queue_item_invalid",
            "Expected a bounded prompt, item ID and first flag");
    }
    /* Never acquire the run manager lock while holding the queue lock. */
    MdoRunInfo Active = {.Size = sizeof(Active)};
    bool Busy = (Input->Managed || Input->RejectBusy) &&
        MdoRunGetActive(Target->Project, Target->Session, &Active);
    xrtMutexLock(g_MdoQueueLock);
    bool Ok = MdoSubmitLocked(Target, Input, Busy ? Active.Id : "", Snapshot, Created, Failure);
    xrtMutexUnlock(g_MdoQueueLock);
    if (Locked) MdoApiAttachmentUnlock();
    if (!Ok) MdoQueueRelease(Snapshot);
    /* An immediate finish must survive this activity update. */
    if (*Created) (void)MdoSessionRecordActivity(Target->Project, Target->Session,
        true, MDO_SESSION_OUTCOME_KEEP);
    return Ok;
}

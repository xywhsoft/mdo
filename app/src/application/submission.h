#ifndef MDO_APPLICATION_SUBMISSION_H
#define MDO_APPLICATION_SUBMISSION_H

#include "operation.h"
#include "../sessions/sidecars/queue.h"

typedef struct MdoSubmissionTarget {
    char Project[MDO_PROJECT_ID_CAPACITY];
    char Session[MDO_SESSION_ID_CAPACITY];
    char Path[MDO_SESSION_PATH_CAPACITY];
    MdoSessionStatus Status;
} MdoSubmissionTarget;

typedef struct MdoTurnSubmission {
    char Id[MDO_QUEUE_ID_SIZE + 1u];
    xstrview Text;
    char Attachments[4][33];
    size_t AttachmentCount;
    MdoComposerProfile Profile;
    bool First, Priority, Stage, HoldForEdit, ResumeStopped, Managed;
    bool RejectBusy;
} MdoTurnSubmission;

/* Resolve under the project lease. A successful submit returns a caller-owned
 * snapshot and reports whether this call inserted the item. Never redeliver
 * an ID which has a receipt, a withdrawal or a cancellation fence. */
bool MdoSubmissionResolve(xstrview Project, xstrview Session, MdoSubmissionTarget* Target);
bool MdoSubmitTurn(const MdoSubmissionTarget* Target, const MdoTurnSubmission* Input,
    MdoQueue* Snapshot, bool* Created, MdoOperationFailure* Failure);
bool MdoReadSubmissions(const MdoSubmissionTarget* Target, MdoQueue* Snapshot,
    MdoOperationFailure* Failure);

typedef struct MdoSubmissionReceipt {
    char RunId[MDO_RUN_ID_CAPACITY];
    cstr State, Phase; /* static strings */
    uint64 Anchor, Input;
    bool Cancelled, Retained, CancelRequested, Terminal;
} MdoSubmissionReceipt;

bool MdoReadSubmissionReceipt(cstr Project, cstr Session, cstr Id,
    MdoSubmissionReceipt* Receipt, MdoOperationFailure* Failure);
bool MdoSubmissionCancellationConfirmed(cstr Project, cstr Session, cstr Id);
bool MdoCancelSubmission(const MdoSubmissionTarget* Target, cstr Id,
    bool PauseQueue, MdoOperationFailure* Failure);

bool MdoSubmissionServiceResume(const MdoSubmissionTarget* Target, cstr Id);
bool MdoSubmissionServiceHold(cstr Project, cstr Session, bool Hold);
#endif

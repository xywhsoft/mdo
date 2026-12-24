#include <string.h>

#include "turn_start.h"
#include "image.h"
#include "../../include/mdo/service_identity.h"
#include "../../include/mdo/attachments.h"

static bool MdoTurnStartFailure(MdoOperationFailure* Failure,
    const xwork_error* Error, xerrkind Cause)
{
    if (Error->eCode == XWORK_ERROR_POLICY && !strcmp(Error->sMessage,"history_changed"))
        return MdoOperationFail(Failure, 409u, "history_changed", "The session changed before dispatch");
    if (Error->eCode == XWORK_ERROR_POLICY && !strcmp(Error->sMessage,"service_dispatch_denied"))
        return MdoOperationFail(Failure, 403u, "service_dispatch_denied", "Service access must be reviewed");
    if (Error->eCode == XWORK_ERROR_IO && !strcmp(Error->sMessage,"service_dispatch_storage"))
        return MdoOperationFail(Failure, 503u, "session_read_failed", "The service job could not be verified");
    if (MdoOperationAgentError(Error, Failure)) return false;
    if (Cause == XERR_NOT_FOUND)
        return MdoOperationFail(Failure, 404u, "session_not_found",
            "The requested session does not exist");
    switch (Error->eCode) {
    case XWORK_ERROR_LIMIT:
        return MdoOperationFail(Failure, 429u, "run_limit_reached",
            "The interactive run limit was reached");
    case XWORK_ERROR_CONTEXT:
    case XWORK_ERROR_POLICY:
        return MdoOperationFail(Failure, 409u, "session_busy",
            "The session is unavailable for a new run");
    case XWORK_ERROR_INVALID_ARGUMENT:
        return MdoOperationFail(Failure, 422u, "run_start_invalid",
            "The interactive run request is invalid");
    case XWORK_ERROR_IO:
        return MdoOperationFail(Failure, 500u, "session_read_failed",
            "The session could not be opened");
    case XWORK_ERROR_MODEL:
        return MdoOperationProfileError(&Error->tModelError, "run_service_unavailable", Failure);
    default:
        return MdoOperationFail(Failure, 503u, "run_service_unavailable",
            "The interactive run service is unavailable");
    }
}

static bool MdoTurnQueueFailure(MdoOperationFailure* Failure, MdoApiQueueRunStatus Status)
{
    if (Status == MDO_API_QUEUE_RUN_UNAVAILABLE)
        return MdoOperationFail(Failure, 503u, "queue_unavailable",
            "The queue could not be checked");
    if (Status == MDO_API_QUEUE_RUN_ACCEPTED)
        return MdoOperationFail(Failure, 409u, "queue_run_started",
            "This queue item already started a run");
    if (Status == MDO_API_QUEUE_RUN_STARTING)
        return MdoOperationFail(Failure, 409u, "queue_run_starting",
            "This queue item has a start in progress or needs review");
    return MdoOperationFail(Failure, 409u, "queue_run_conflict",
        "The sending queue item does not match this run");
}

static bool MdoTurnRecordPrepared(void* UserData, cstr RunId, uint64 AgentRunId)
{
    const MdoAcceptedTurn* Turn = UserData;
    return MdoApiQueueRunRecordPrepared(Turn->ProjectId, Turn->SessionId,
        Turn->QueueItemId, RunId, AgentRunId);
}

static bool MdoTurnRecordReserved(void* UserData, cstr RunId, xwork_error* Error)
{
    const MdoAcceptedTurn* Turn = UserData;
    return MdoApiQueueRunRecordReserved(Turn->ProjectId, Turn->SessionId,
        Turn->QueueItemId, RunId, Error);
}

/* Preserve the initial cause before receipt cleanup can replace the thread error. */
static xerrkind MdoTurnTakeCause(void)
{
    const xerror* Cause = xrtGetError();
    xerrkind Kind = Cause ? xrtErrorKind(Cause) : XERR_NONE;
    xrtClearError();
    return Kind;
}

static bool MdoTurnClaimAndStart(const MdoAcceptedTurn* Turn,
    const MdoComposerProfile* Profile, const xllm_message* Message,
    MdoRunInfo* Info, MdoOperationFailure* Failure)
{
    MdoRunStartOptions Options;
    MdoRunStartOptionsInit(&Options);
    Options.Origin = MdoServiceReservedRun(Turn->QueueItemId) ? MDO_ORIGIN_SERVICE : Turn->Origin;
    Options.ProjectId = Turn->ProjectId;
    Options.SessionId = Turn->SessionId;
    Options.Prompt = Turn->Prompt;
    Options.TimeoutMilliseconds = Turn->TimeoutMilliseconds;
    if (Message) {
        Options.UserMessage = Message;
        Options.AttachmentIds = Turn->AttachmentIds;
        Options.AttachmentCount = Turn->AttachmentCount;
    }
    if (Profile->Present) {
        Options.ProfileModelId = Profile->ModelId;
        Options.ProfileReasoningEffort = Profile->ReasoningEffort;
        Options.ProfilePermissionProfile = Profile->PermissionProfile;
    }
    bool Queued = Turn->QueueItemId[0] != 0;
    xstrview Prompt = xrtStrView(Turn->Prompt);
    if (Queued) {
        Options.QueueItemId = Turn->QueueItemId;
        Options.OnPrepared = MdoTurnRecordPrepared;
        Options.OnReserved = MdoTurnRecordReserved;
        Options.PreparedUserData = (void*)Turn;
        MdoApiQueueRunStatus Status = MdoApiQueueRunClaim(Turn->ProjectId, Turn->SessionId,
            Turn->QueueItemId, Prompt, Turn->AttachmentIds, Turn->AttachmentCount, Profile);
        if (Status != MDO_API_QUEUE_RUN_READY) return MdoTurnQueueFailure(Failure, Status);
    }
    xwork_error Error = {0};
    xrtClearError();
    bool Started = MdoRunStartWithOutcome(&Options, Info, &Error, &Failure->MayHaveExecuted);
    if (!Started) {
        xerrkind Cause = MdoTurnTakeCause();
        if (Failure->MayHaveExecuted)
            return MdoOperationFail(Failure, 503u, "run_start_uncertain",
                "The run may have started; review its record before retrying");
        if (Queued && !MdoApiQueueRunReleaseClaim(Turn->ProjectId, Turn->SessionId, Turn->QueueItemId))
            return MdoOperationFail(Failure, 503u, "queue_unavailable",
                "The queue start claim could not be cleared");
        return MdoTurnStartFailure(Failure, &Error, Cause);
    }
    Failure->MayHaveExecuted = true;
    if (Queued && !MdoApiQueueRunBind(Turn->ProjectId, Turn->SessionId, Turn->QueueItemId,
            Prompt, Turn->AttachmentIds, Turn->AttachmentCount, Info->Id))
        return MdoOperationFail(Failure, 503u, "run_receipt_unavailable",
            "The run started but its queue receipt could not be saved");
    return true;
}

bool MdoImageModelSupported(cstr ModelId)
{
    MdoModelCatalog* Catalog = MdoModelCatalogSnapshot();
    MdoModelInfo Model = {.Size = sizeof(Model)};
    bool Valid = Catalog && MdoModelCatalogModelFind(Catalog,
        ModelId, &Model) &&
        (Model.Capabilities & XLLM_CAP_IMAGE_IN) && (Model.Attachments & MDO_MODEL_ATTACHMENT_IMAGE);
    MdoModelCatalogRelease(Catalog);
    return Valid;
}

bool MdoStartAcceptedTurn(const MdoAcceptedTurn* Turn, MdoRunInfo* Info,
    MdoOperationFailure* Failure)
{
    memset(Failure, 0, sizeof(*Failure));
    memset(Info, 0, sizeof(*Info));
    Info->Size = sizeof(*Info);
    if (!Turn->Prompt || (!Turn->Prompt[0] && !Turn->AttachmentCount) ||
        Turn->AttachmentCount > 4u)
        return MdoOperationFail(Failure, 422u, "run_start_invalid",
            "The interactive run document is invalid");
    xwork_error Error = {0};
    xrtClearError();
    MdoSession* Session = MdoSessionLoad(Turn->ProjectId, Turn->SessionId, &Error);
    if (!Session) return MdoTurnStartFailure(Failure, &Error, MdoTurnTakeCause());
    MdoSessionInfo Current = {.Size = sizeof(Current)};
    bool Valid = MdoSessionGetInfo(Session, &Current);
    MdoSessionRelease(Session);
    if (!Valid) return MdoOperationFail(Failure, 500u, "session_read_failed",
        "The session metadata could not be read");

    MdoComposerProfile Profile = {0};
    if (Turn->QueueItemId[0]) {
        MdoApiQueueRunStatus Status = MdoApiQueueRunPrepare(Turn->ProjectId, Turn->SessionId,
            Turn->QueueItemId, xrtStrView(Turn->Prompt), Turn->AttachmentIds,
            Turn->AttachmentCount, &Profile);
        if (Status != MDO_API_QUEUE_RUN_READY) return MdoTurnQueueFailure(Failure, Status);
    }
    if (Current.RuntimeOpen) return MdoOperationFail(Failure, 409u, "session_busy",
        "The session already has an active runtime");
    if (Current.Status != MDO_SESSION_ACTIVE)
        return MdoOperationFail(Failure, 409u, "session_state_conflict",
            "The session must be active before starting a run");
    if (!Turn->AttachmentCount)
        return MdoTurnClaimAndStart(Turn, &Profile, NULL, Info, Failure);

    Valid=MdoImageModelSupported(Profile.Present ? Profile.ModelId : Current.ModelId);
    if (!Valid) return MdoOperationFail(Failure, 422u, "image_model_unsupported",
        "The selected model does not support image input");
    if (!MdoApiAttachmentLock()) return MdoOperationFail(Failure, 503u,
        "attachment_unavailable", "Image storage is unavailable");
    xllm_message Message;
    bool Built = MdoSessionAttachmentBuildMessage(Turn->ProjectId, Turn->SessionId,
        Turn->Prompt, Turn->AttachmentIds, Turn->AttachmentCount, &Message);
    bool Started = Built && MdoTurnClaimAndStart(Turn, &Profile, &Message, Info, Failure);
    MdoApiAttachmentUnlock();
    if (!Built) return MdoOperationFail(Failure, 422u, "attachment_invalid",
        "An image reference is missing, corrupt, or exceeds the limit");
    xllmMessageUnit(&Message);
    return Started;
}

/* Use the established product SDK response shape without serializing a
 * pretend HTTP response. Registry hooks and provenance stay in the broker. */
static bool MdoSdkProductResult(uint16 Status, xvalue* Data, cstr Revision,
    const MdoOperationFailure* Failure, xvalue** Out, mdo_error_v1* Error)
{
    bool Success = !Failure->Status;
    xvalue* Result = xrtValueObject();
    if (!Success) {
        char Id[MDO_API_REQUEST_ID_CAPACITY];
        MdoApiRequestId(Id);
        xvalue* Detail = xrtValueObject();
        xrtValueRelease(Data);
        Data = xrtValueObject();
        Status = Failure->Status;
        bool Built = MdoApiValueSetString(Detail, "code", Failure->Code) &&
            MdoApiValueSetString(Detail, "message", Failure->Message) &&
            MdoApiValueSetUInt(Data, "schema_version", MDO_API_SCHEMA_VERSION) &&
            MdoApiValueSetBool(Data, "ok", false) &&
            MdoApiValueSetString(Data, "request_id", Id) &&
            MdoApiValueSetTake(Data, "error", &Detail);
        xrtValueRelease(Detail);
        MdoApplicationError(Error, Failure->Code, Failure->Message, "service",
            Status, Failure->MayHaveExecuted);
        if (Error && Failure->MayHaveExecuted) Error->Retryable = false;
        if (!Built) goto failed;
    }
    if (!MdoApiValueSetUInt(Result, "status", Status) ||
        !MdoApiValueSetString(Result, "revision", Success && Revision ? Revision : "") ||
        !MdoApiValueSetString(Result, "content_type", "application/json; charset=utf-8") ||
        !MdoApiValueSetString(Result, "transport", "native") ||
        !MdoApiValueSetTake(Result, "data", &Data)) goto failed;
    *Out = Result;
    return Success;
failed:
    xrtValueRelease(Data);
    xrtValueRelease(Result);
    if (!Success) return false;
    return MdoApplicationError(Error, "sdk_service_failed", "Product result unavailable",
        "service", 500, Failure->MayHaveExecuted);
}

static bool MdoSdkMutationEnter(const mdo_sdk_context_v1* Caller, cstr Project, bool Stop,
    MdoMutationGuard* Guard, MdoOperationFailure* Failure)
{
    MdoApplicationInvocation* Invocation = Caller->Opaque;
    MdoWriteProof Proof = {0};
    if (Invocation && Invocation->WriteToken[0]) Proof.Token = xrtStrView(Invocation->WriteToken);
    if (SdkCancelled(Caller)) {
        bool Cancelled = Invocation && Invocation->Cancel && xrtCancelRequested(Invocation->Cancel);
        return MdoOperationFail(Failure, Cancelled ? 499 : 504,
            Cancelled ? "sdk_cancelled" : "sdk_deadline_expired",
            Cancelled ? "Call was cancelled" : "Call deadline expired");
    }
    return MdoMutationEnter(Guard, Proof.Token.Size ? &Proof : NULL, Project, Stop, Failure);
}

bool MdoSdkStartTurn(const mdo_sdk_context_v1* Caller, const xvalue* Params,
    const xvalue* Body, size_t Bytes, xvalue** Out, mdo_error_v1* Error)
{
    if (!g_MdoApiInitialized)
        return MdoApplicationError(Error, "sdk_unavailable", "Product services are not initialized",
            "dispatch", 503u, false);
    const xvalue* Path = SdkGet(Params, "path");
    cstr Project = SdkField(Path, "project");
    cstr Session = SdkField(Path, "session");
    if (!Project) Project = Caller->ProjectId;
    if (!Session) Session = Caller->SessionId;
    char ProjectId[MDO_PROJECT_ID_CAPACITY], SessionId[MDO_SESSION_ID_CAPACITY];
    MdoOperationFailure Failure = {0};
    MdoMutationGuard Guard;
    xvalue* Data = NULL;
    if (!Project || !Session || !MdoProductRunId(xrtStrView(Project), ProjectId, sizeof(ProjectId)) ||
        !MdoProductRunId(xrtStrView(Session), SessionId, sizeof(SessionId))) {
        MdoOperationFail(&Failure, 400u, "invalid_run_path", "The project or session ID is invalid");
    } else if (MdoSdkMutationEnter(Caller, ProjectId, false, &Guard, &Failure)) {
        if (Bytes > MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES)
            MdoOperationFail(&Failure, 413u, "body_too_large", "The run request body exceeds the input limit");
        else (void)MdoProductStartTurn(ProjectId, SessionId, mdoCallOrigin(Caller), Body, &Data, &Failure);
        MdoMutationLeave(&Guard);
        MdoApiLiveChanged(NULL);
    }
    return MdoSdkProductResult(202u, Data, NULL, &Failure, Out, Error);
}

bool MdoSdkRunControl(const mdo_sdk_context_v1* Caller, const xvalue* Params,
    bool Cancel, xvalue** Out, mdo_error_v1* Error)
{
    if (!g_MdoApiInitialized)
        return MdoApplicationError(Error, "sdk_unavailable", "Product services are not initialized",
            "dispatch", 503u, false);
    cstr Run = SdkField(SdkGet(Params, "path"), "run");
    if (!Run) Run = Caller->RunId;
    char RunId[MDO_RUN_ID_CAPACITY];
    MdoOperationFailure Failure = {0};
    MdoMutationGuard Guard;
    xvalue* Data = NULL;
    if (!Run || !MdoProductRunId(xrtStrView(Run), RunId, sizeof(RunId)))
        MdoOperationFail(&Failure, 400u, "invalid_run_path", "The interactive run ID is invalid");
    else if (!Cancel || MdoSdkMutationEnter(Caller, NULL, true, &Guard, &Failure)) {
        (void)MdoProductRunControl(RunId, Cancel, &Data, &Failure);
        if (Cancel) {
            MdoMutationLeave(&Guard);
            MdoApiLiveChanged(NULL);
        }
    }
    return MdoSdkProductResult(200u, Data, NULL, &Failure, Out, Error);
}

bool MdoSdkCreateSession(const mdo_sdk_context_v1* Caller, const xvalue* Body,
    size_t Bytes, xvalue** Out, mdo_error_v1* Error)
{
    if (!g_MdoApiInitialized)
        return MdoApplicationError(Error, "sdk_unavailable", "Product services are not initialized",
            "dispatch", 503u, false);
    MdoOperationFailure Failure = {0};
    MdoMutationGuard Guard;
    bool Replayed = false;
    char Tag[96] = {0};
    xvalue* Data = NULL;
    if (MdoSdkMutationEnter(Caller, NULL, false, &Guard, &Failure)) {
        MdoSessionInfo Info;
        if (Bytes > MDO_API_REQUEST_MAX_BYTES)
            MdoOperationFail(&Failure, 413u, "body_too_large", "The request body exceeds the 256 KiB limit");
        else if (MdoProductCreateSession(Body, &Info, &Replayed, &Failure)) {
            Data = MdoProductSessionView(&Info, Tag);
            if (!Data) MdoOperationFail(&Failure, 500u, "session_result_unavailable",
                "The session result could not be created");
        }
        MdoMutationLeave(&Guard);
        MdoApiLiveChanged(NULL);
    }
    return MdoSdkProductResult(Replayed ? 200u : 201u, Data, Tag, &Failure, Out, Error);
}

bool MdoSdkSubmission(const mdo_sdk_context_v1* Caller, const xvalue* Params,
    const xvalue* Body, size_t Bytes, xvalue** Out, mdo_error_v1* Error)
{
    if (!g_MdoApiInitialized)
        return MdoApplicationError(Error, "sdk_unavailable", "Product services are not initialized",
            "dispatch", 503u, false);
    const xvalue* Path = SdkGet(Params, "path");
    cstr Project = SdkField(Path, "project"), Session = SdkField(Path, "session");
    if (!Project) Project = Caller->ProjectId;
    if (!Session) Session = Caller->SessionId;
    MdoOperationFailure Failure = {0};
    MdoMutationGuard Guard = {0};
    bool Created = false;
    xvalue* Data = NULL;
    if (Body) (void)MdoSdkMutationEnter(Caller, Project, false, &Guard, &Failure);
    else Guard.Project = MdoOperationProjectLease(Project, &Failure);
    MdoSubmissionTarget Target;
    MdoQueue Queue;
    if (Failure.Status == 400u || (!Failure.Status &&
        !MdoSubmissionResolve(xrtStrView(Project), xrtStrView(Session), &Target)))
        MdoOperationFail(&Failure, 404u, "session_not_found", "The requested session does not exist");
    if (!Failure.Status) {
        if (Body && Target.Status != MDO_SESSION_ACTIVE)
            MdoOperationFail(&Failure, 409u, "session_state_conflict",
                "The session must be active before queueing a prompt");
        else if (Bytes > MDO_SESSION_INPUT_DOCUMENT_MAX_BYTES)
            MdoOperationFail(&Failure, 413u, "body_too_large", "The request body exceeds the 256 KiB limit");
        else if (MdoProductSubmission(&Target, Body, &Queue, &Created, &Failure)) {
            Data = MdoQueueValue(&Queue, true);
            MdoQueueRelease(&Queue);
            if (!Data) MdoOperationFail(&Failure, 503u, "queue_unavailable",
                "The queue response could not be created");
        }
    }
    MdoMutationLeave(&Guard);
    if (Body) MdoApiLiveChanged(NULL);
    return MdoSdkProductResult(Created ? 201u : 200u, Data, NULL, &Failure, Out, Error);
}

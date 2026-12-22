/* xllm's transport timeout is absolute. A built-in stream instead has one
 * inactivity window from dispatch, renewed only by decoded model output.
 * The caller's cancellation token and explicit deadline remain independent. */
typedef struct MdoStreamProgress {
    const xllm_stream_callbacks* Next;
    xatomic64 Until;
    uint64 WindowUs;
} MdoStreamProgress;

static bool MdoStreamContent(const char* Bytes, size_t Size)
{
    for (size_t i = 0; Bytes && i < Size; ++i)
        if ((unsigned char)Bytes[i] > 32u) return true;
    return false;
}

static bool MdoStreamFragment(const char* Text)
{
    return Text && MdoStreamContent(Text, strlen(Text));
}

static bool MdoStreamAdvance(void* Data, const xllm_event* Event)
{
    MdoStreamProgress* Progress = Data;
    bool Meaningful = false;
    if (Event->eKind == XLLM_EVENT_TEXT_DELTA || Event->eKind == XLLM_EVENT_REASONING_DELTA)
        Meaningful = MdoStreamContent(Event->as.tText.sData, Event->as.tText.iLen);
    else if (Event->eKind == XLLM_EVENT_TOOL_CALL_DELTA)
        Meaningful = MdoStreamFragment(Event->as.tToolCall.sNameDelta) ||
            MdoStreamFragment(Event->as.tToolCall.sArgumentsDelta);
    if (Meaningful && !MdoDeadlineExpired(xrtAtomic64Load(&Progress->Until, XMEMORY_ACQUIRE)))
        xrtAtomic64Store(&Progress->Until, MdoDeadlineAfterUs(Progress->WindowUs), XMEMORY_RELEASE);
    return !Progress->Next || !Progress->Next->OnEvent ||
        Progress->Next->OnEvent(Progress->Next->pUserData, Event);
}

static xllm_result MdoProgressComplete(xllm_client* Client, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Response, xllm_error* Error,
    uint32 WaitMs)
{
    if (!WaitMs || !Client || !Request || !Response)
        return xllmClientComplete(Client, Request, Callbacks, Response, Error);
    MdoStreamProgress Progress = {0};
    Progress.Next = Callbacks;
    Progress.WindowUs = (uint64)WaitMs * 1000u;
    xrtAtomic64Init(&Progress.Until, MdoDeadlineAfterUs(Progress.WindowUs));
    xllm_stream_callbacks Stream = {&Progress, MdoStreamAdvance};
    xllm_call* Call = xllmClientStart(Client, Request, &Stream, Error);
    if (!Call) return XLLM_RESULT_ERROR;
    xfuture* Future = xllmCallFuture(Call);
    bool Expired = false;
    for (;;) {
        uint64 Until = xrtAtomic64Load(&Progress.Until, XMEMORY_ACQUIRE);
        if (Request->uDeadline < Until) Until = Request->uDeadline;
        xwaitresult Wait = xrtFutureWaitForCancel(Future, MdoDeadlineWaitMs(Until), Request->pCancel);
        if (Wait != XWAIT_TIMEOUT || MdoModelsScope(Request, Error) != XLLM_RESULT_OK) break;
        /* A callback can extend the window while this worker sleeps. */
        if (!MdoDeadlineExpired(xrtAtomic64Load(&Progress.Until, XMEMORY_ACQUIRE))) continue;
        Expired = xllmCallCancel(Call);
        break;
    }
    xllm_result Result = xllmCallWait(Call, Response, Error);
    xllmCallDestroy(Call);
    if (Expired && Result != XLLM_RESULT_OK && MdoModelsScope(Request, Error) == XLLM_RESULT_OK) {
        Error->eCode = XLLM_ERROR_TIMEOUT;
        Error->tDiagnostics.uEffectiveTimeoutMs = WaitMs;
        snprintf(Error->sMessage, sizeof(Error->sMessage), "Model stream made no progress before timeout");
        return XLLM_RESULT_TIMEOUT;
    }
    return Result;
}

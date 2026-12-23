/* Dedicated one-request connections. No control routes, static files,
 * cookies, upgrade or CORS. Deadlines cover the whole message. */
bool MdoServiceSend(MdoServiceConnection* C, const void* Data, size_t Size, uint64 Until)
{
    size_t Limit = xrtNetStreamWriteLimit(C->Tcp);
    if (!Limit) return false;
    for (size_t Offset = 0; Offset < Size;) {
        if (MdoDeadlineExpired(Until) || xrtCancelRequested(C->Stop)) return false;
        size_t Count = Size - Offset;
        if (Count > 16384u) Count = 16384u;
        if (Count > Limit) Count = Limit;
        if (C->Tls) {
            if (!MdoServiceTlsWrite(C,(const char*)Data+Offset,Count,Until)) return false;
            Offset+=Count;
            continue;
        }
        xnetresult Status = xrtNetStreamSend(C->Tcp, (const char*)Data+Offset, Count);
        if (Status != XNET_RESULT_OK && Status != XNET_RESULT_AGAIN) return false;
        if (!xrtNetStreamWait(C->Tcp, XNET_STREAM_WAIT_DRAIN, MdoDeadlineWaitMs(Until), C->Stop)) return false;
        if (Status == XNET_RESULT_OK) Offset += Count;
    }
    return true;
}

static size_t MdoServiceReceive(MdoServiceConnection* C, char* Data, size_t Capacity, uint64 Until)
{
    if (!Capacity || xrtCancelRequested(C->Stop) || MdoDeadlineExpired(Until)) return 0;
    xfuture* Pending=C->Tls ? xrtTlsStreamRecvAsync(C->Tls,Capacity) : NULL;
    xnetbytes* Bytes = C->Tls ? (MdoServiceAwait(Pending,Until,C->Stop) ?
        (xnetbytes*)xrtFutureValue(Pending) : NULL) :
        xrtNetStreamRecv(C->Tcp, Capacity, MdoDeadlineWaitMs(Until), C->Stop);
    xbytesview View = Bytes ? xrtNetBytesView(Bytes) : (xbytesview){0};
    size_t Count = View.Size <= Capacity ? View.Size : 0;
    if (Count) memcpy(Data, View.Data, Count);
    if (Pending) xrtFutureDestroy(Pending);
    else if (Bytes) xrtNetBytesDestroy(Bytes);
    return Count;
}

static bool MdoServiceRespond(MdoServiceRequest* Request, uint16 Status, xvalue* Result,
    const MdoOperationFailure* Failure)
{
    if (Failure->Status) {
        Status = Failure->Status;
        xrtValueRelease(Result);
        Result = xrtValueObject();
        xvalue* Error = xrtValueObject();
        bool Ok = Result && Error && SdkPut(Error, "code", Failure->Code) &&
            SdkPut(Error, "message", Failure->Message) &&
            MdoServicePutBool(Error, "may_have_executed", Failure->MayHaveExecuted) &&
            MdoServicePutBool(Error, "retryable", Status == 429u || Status == 503u) &&
            xrtValueObjectSet(Result, XRT_STR_LITERAL("error"), Error);
        xrtValueRelease(Error);
        if (!Ok) { xrtValueRelease(Result); return false; }
    }
    size_t Bytes = 0;
    char* Json = Result && SdkPut(Result, "request_id", Request->RequestId) ?
        xrtJsonStringify(Result, false, &Bytes) : NULL;
    xrtValueRelease(Result);
    if (!Json) return false;
    char Length[32], Head[1024];
    snprintf(Length, sizeof(Length), "%llu", (unsigned long long)Bytes);
    xhttpfield Fields[8] = {
        { XRT_STR_LITERAL("Content-Type"), XRT_STR_LITERAL("application/json; charset=utf-8") },
        { XRT_STR_LITERAL("Content-Length"), xrtStrView(Length) },
        { XRT_STR_LITERAL("Connection"), XRT_STR_LITERAL("close") },
        { XRT_STR_LITERAL("Cache-Control"), XRT_STR_LITERAL("no-store") },
        { XRT_STR_LITERAL("X-Content-Type-Options"), XRT_STR_LITERAL("nosniff") },
        { XRT_STR_LITERAL("X-Request-Id"), xrtStrView(Request->RequestId) }
    };
    size_t Count = 6u, HeadSize = 0u;
    if (Status == 401u) Fields[Count++] = (xhttpfield){XRT_STR_LITERAL("WWW-Authenticate"), XRT_STR_LITERAL("Bearer")};
    char Retry[16];
    if (Status == 503u || Status == 429u) {
        uint32 Rate=Request->Caller.Rate;
        unsigned Seconds=Rate && !strcmp(Failure->Code,"rate_limited") ? (59u+Rate)/Rate : 2u;
        snprintf(Retry,sizeof(Retry),"%u",Seconds);
        Fields[Count++] = (xhttpfield){XRT_STR_LITERAL("Retry-After"), xrtStrView(Retry)};
    }
    uint64 Until = MdoDeadlineAfterUs(10000000u);
    bool Ok = xrtHttp1ResponseWrite(XHTTP_VERSION_1_1, Status, xrtHttpStatusText(Status),
        Fields, Count, Head, sizeof(Head), &HeadSize) &&
        MdoServiceSend(Request->Connection, Head, HeadSize, Until) &&
        MdoServiceSend(Request->Connection, Json, Bytes, Until);
    xrtFree(Json);
    return Ok;
}

static bool MdoServiceHeader(const xhttp1head* Head, cstr Name, xstrview* Value)
{
    const xhttpfield* Field = NULL;
    if (xrtHttpFieldGetUnique(Head->Fields, Head->FieldCount, xrtStrView(Name), &Field) != XHTTP_NEXT_ITEM ||
        !Field || !Field->Value.Size) return false;
    *Value = Field->Value;
    return true;
}

static bool MdoServiceQuerySafe(xstrview Query)
{
    for (size_t i = 0u; i < Query.Size;) {
        size_t Start = i;
        while (i < Query.Size && Query.Data[i] != '=') {
            char C = Query.Data[i++];
            if (!((C >= 'a' && C <= 'z') || C == '_')) return false;
        }
        if (i == Start || i >= Query.Size) return false;
        xstrview Name = xrtStrViewN(Query.Data+Start, i-Start);
        if (xrtStrEqual(Name, XRT_STR_LITERAL("key")) || xrtStrEqual(Name, XRT_STR_LITERAL("api_key")) ||
            xrtStrEqual(Name, XRT_STR_LITERAL("token")) || xrtStrEqual(Name, XRT_STR_LITERAL("access_token")) ||
            xrtStrEqual(Name, XRT_STR_LITERAL("authorization"))) return false;
        while (i < Query.Size && Query.Data[i] != '&') ++i;
        if (i < Query.Size && ++i == Query.Size) return false;
    }
    return true;
}

static bool MdoServiceParse(MdoServiceRequest* R, const char* Body, size_t Have,
    uint64 Until, MdoOperationFailure* Failure)
{
    const xhttp1head* Head = R->Head;
    xstrview Authorization, Host;
    xhttp1bodyplan Plan;
    if (!MdoServiceHeader(Head, "Host", &Host) || Head->Target.Size > 4096u ||
        !Head->Target.Size || Head->Target.Data[0] != '/' ||
        !xrtHttpTargetParse(Head->Method, Head->Target, &R->Target) ||
        !xrtHttp1RequestBodyPlan(Head, &Plan) ||
        (Plan.Mode != XHTTP1_BODY_NONE && Plan.Mode != XHTTP1_BODY_FIXED))
        return MdoOperationFail(Failure, 400u, "invalid_request", "Expected an HTTP request with a fixed length");
    for (size_t i = 0; i < Head->FieldCount; ++i) {
        xstrview Name = Head->Fields[i].Name;
        if (xrtStrCaseEqual(Name, XRT_STR_LITERAL("Origin")) ||
            xrtStrCaseEqual(Name, XRT_STR_LITERAL("Upgrade")) ||
            xrtStrCaseEqual(Name, XRT_STR_LITERAL("Cookie")))
            return MdoOperationFail(Failure, 403u, "origin_denied", "Browser and upgrade requests are not supported");
        if (xrtStrCaseEqual(Name, XRT_STR_LITERAL("Expect")) ||
            xrtStrCaseEqual(Name, XRT_STR_LITERAL("Content-Encoding")))
            return MdoOperationFail(Failure, 400u, "unsupported_encoding", "Send a plain, bounded request body");
    }
    if (R->Target.Path.Size < 12u || memcmp(R->Target.Path.Data, "/service/v1/", 12u))
        return MdoOperationFail(Failure, 404u, "route_not_found", "Unknown service endpoint");
    if (!MdoServiceQuerySafe(R->Target.Query))
        return MdoOperationFail(Failure, 400u, "invalid_query", "Use supported query fields and header authentication");
    if (!MdoServiceHeader(Head, "Authorization", &Authorization))
        return MdoOperationFail(Failure, 401u, "invalid_key", "A valid service key is required");
    if (!MdoServiceAuthenticate(Authorization, &R->Caller, Failure)) return false;
    if (Head->MethodCode == XHTTP_METHOD_GET)
        return !Have && !Plan.Length ? true : MdoServiceInvalid(Failure, "A GET request has no body");
    if (Head->MethodCode != XHTTP_METHOD_POST)
        return MdoOperationFail(Failure, 405u, "method_not_allowed", "Use a supported service method");
    xstrview Key;
    if (!MdoServiceHeader(Head, "Idempotency-Key", &Key) || Key.Size >= sizeof(R->Idempotency))
        return MdoServiceInvalid(Failure, "A unique Idempotency-Key header is required");
    for (size_t i = 0; i < Key.Size; ++i)
        if ((unsigned char)Key.Data[i] < 33u || (unsigned char)Key.Data[i] > 126u)
            return MdoServiceInvalid(Failure, "Invalid idempotency key");
    memcpy(R->Idempotency, Key.Data, Key.Size);
    bool Upload=xrtStrEqual(R->Target.Path,XRT_STR_LITERAL("/service/v1/attachments"));
    if (Upload && !(R->Caller.Scopes & MDO_SERVICE_FILES))
        return MdoOperationFail(Failure,403u,"scope_required","File access is required");
    if (Plan.Length > (Upload ? 8u*1024u*1024u : MDO_SERVICE_BODY_MAX))
        return MdoOperationFail(Failure, 413u, "body_too_large", "The request exceeds the service limit");
    if (Have > Plan.Length) return MdoServiceInvalid(Failure, "Unexpected trailing data");
    if (!Plan.Length) {
        R->Input = xrtValueObject();
        return R->Input || MdoServiceUnavailable(Failure);
    }
    xstrview Type;
    if (!MdoServiceHeader(Head, "Content-Type", &Type) ||
        !(Upload ? (xrtStrEqual(Type,XRT_STR_LITERAL("image/jpeg")) ||
            xrtStrEqual(Type,XRT_STR_LITERAL("image/png")) || xrtStrEqual(Type,XRT_STR_LITERAL("image/webp"))) :
          xrtStrCaseEqual(Type, XRT_STR_LITERAL("application/json")) ||
          xrtStrCaseEqual(Type, XRT_STR_LITERAL("application/json; charset=utf-8"))))
        return MdoOperationFail(Failure, 415u, "invalid_media_type", Upload ? "Use image/png, image/jpeg or image/webp" : "Use application/json");
    char* Bytes = xrtMalloc((size_t)Plan.Length);
    if (!Bytes) return MdoServiceUnavailable(Failure);
    memcpy(Bytes, Body, Have);
    while (Have < Plan.Length) {
        size_t Got = MdoServiceReceive(R->Connection, Bytes+Have, (size_t)Plan.Length-Have, Until);
        if (!Got) break;
        Have += Got;
    }
    if (Upload && Have==Plan.Length) {
        R->Image=Bytes;
        R->ImageSize=Have;
        R->ImageType=Type;
        return true;
    }
    xjsonreadconfig Config;
    xrtJsonReadConfigInit(&Config);
    Config.MaxInputBytes = Config.MaxStringBytes = MDO_SERVICE_BODY_MAX;
    if (Have == Plan.Length) R->Input = xrtJsonRead(xrtStrViewN(Bytes, Have), &Config);
    xrtSecureZero(Bytes, (size_t)Plan.Length);
    xrtFree(Bytes);
    return xrtValueType(R->Input) == XVALUE_OBJECT ||
        MdoOperationFail(Failure, 400u, "invalid_json", "Expected a complete JSON object");
}

static bool MdoServiceExchange(MdoServiceConnection* C)
{
    uint64 Started=MdoMonotonicUs();
    MdoServiceRequest Request = {.Connection = C};
    char Input[MDO_SERVICE_HEAD_MAX];
    xhttp1head Head;
    xhttpfield Fields[48];
    xhttp1limits Limits;
    xrtHttp1LimitsInit(&Limits);
    Limits.MaxHead = sizeof(Input);
    Limits.MaxFields = 48u;
    size_t Have = 0;
    uint64 Until = MdoDeadlineAfterUs(10000000u);
    xhttp1status Parsed = XHTTP1_MORE;
    while (Parsed == XHTTP1_MORE && Have < sizeof(Input)) {
        size_t Got = MdoServiceReceive(C, Input+Have, sizeof(Input)-Have, Until);
        if (!Got) break;
        Have += Got;
        xrtHttp1HeadInit(&Head, Fields, 48u);
        Parsed = xrtHttp1RequestParse((xbytesview){(const uint8*)Input, Have}, &Head, &Limits, NULL);
    }
    Request.Head = &Head;
    MdoOperationFailure Failure = {0};
    uint16 Status = 200u;
    xvalue* Result = NULL;
    xrtAtomic64FetchAdd(&C->Server->Requests, 1u, XMEMORY_RELAXED);
    xrtAtomic64Store(&C->Server->LastAt, (uint64)MdoUtcUs()/1000000u, XMEMORY_RELAXED);
    bool Ok = MdoServiceRandom(Request.RequestId, 16u) && Have;
    if (Ok) {
        if (Parsed != XHTTP1_READY || Head.Bytes > Have)
            MdoOperationFail(&Failure, 400u, "invalid_request", "Invalid HTTP request");
        else if (MdoServiceParse(&Request, Input + Head.Bytes, Have-Head.Bytes, Until, &Failure) &&
            !xrtCancelRequested(C->Stop) && !MdoServiceDispatch(&Request, &Status, &Result, &Failure) &&
            !Failure.Status) MdoServiceUnavailable(&Failure);
        MdoServiceAuditRequest(&Request,Started,Status,Result,&Failure);
        Ok = Request.Streaming ? Request.Delivered : MdoServiceRespond(&Request, Status, Result, &Failure);
    }
    xrtValueRelease(Request.Input);
    if (Request.Image) { xrtSecureZero(Request.Image,Request.ImageSize); xrtFree(Request.Image); }
    xrtSecureZero(Input, Have);
    return Ok;
}

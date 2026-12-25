#ifndef MDO_TEST_MODEL_PEER_H
#define MDO_TEST_MODEL_PEER_H

/* Offline Chat Completions transport for host tests. No credentials or
 * product request pointers enter this peer. Decode only the final wire JSON,
 * then send each scripted reply back through the normal xllm SSE parser. */
typedef xllm_result (*FixtureReply)(void*,const xllm_request*,
    const xllm_stream_callbacks*,xllm_response**,xllm_error*);
typedef struct FixtureEndpoint {
    FixtureReply Reply;
    void* Data;
    xllm_client* Client;
} FixtureEndpoint;

static xvalue* FixtureField(xvalue* Object,cstr Key)
{
    return Object ? xrtValueObjectGet(Object,xrtStrView(Key)) : NULL;
}

static cstr FixtureString(xvalue* Object,cstr Key)
{
    xstrview Text;
    return xrtValueGetString(FixtureField(Object,Key),&Text) ? Text.Data : NULL;
}

static bool FixtureParse(xvalue* Body,xllm_request* Request)
{
    xvalue* Messages=FixtureField(Body,"messages");
    xvalue* Tools=FixtureField(Body,"tools");
    cstr Effort=FixtureString(Body,"reasoning_effort");
    cstr Model=FixtureString(Body,"model");
    int64 Limit=0;
    if (!Model || !Messages || !xllmRequestSetModel(Request,Model) ||
        (Effort && !xllmRequestSetReasoningEffort(Request,Effort))) return false;
    if (!xrtValueGetInt(FixtureField(Body,"max_completion_tokens"),&Limit))
        xrtValueGetInt(FixtureField(Body,"max_tokens"),&Limit);
    Request->uMaxOutputTokens=(uint32)Limit;
    Request->bHasTemperature=xrtValueGetFloat(FixtureField(Body,"temperature"),&Request->fTemperature);
    Request->bHasTopP=xrtValueGetFloat(FixtureField(Body,"top_p"),&Request->fTopP);
    xrtValueGetBool(FixtureField(Body,"parallel_tool_calls"),&Request->bParallelToolCalls);
    for (size_t i=0;i<xrtValueCount(Messages);++i) {
        xvalue* Message=xrtValueArrayGet(Messages,i);
        cstr Role=FixtureString(Message,"role");
        cstr Text=FixtureString(Message,"content");
        xvalue* Parts=FixtureField(Message,"content");
        char* Json=NULL;
        if (!Role) return false;
        if (!Text && Parts && xrtValueIs(Parts,XVALUE_ARRAY))
            Text=Json=xrtJsonStringify(Parts,false,NULL);
        bool Ok=!strcmp(Role,"tool") ?
            xllmRequestAddToolResult(Request,FixtureString(Message,"tool_call_id"),Text) :
            xllmRequestAddTextMessage(Request,!strcmp(Role,"user") ? XLLM_ROLE_USER :
                !strcmp(Role,"assistant") ? XLLM_ROLE_ASSISTANT : XLLM_ROLE_SYSTEM,Text ? Text : "");
        xrtFree(Json);
        if (!Ok) return false;
        xvalue* Calls=FixtureField(Message,"tool_calls");
        for (size_t j=0;Calls && j<xrtValueCount(Calls);++j) {
            xvalue* Call=xrtValueArrayGet(Calls,j);
            xvalue* Fn=FixtureField(Call,"function");
            if (!xllmMessageAddToolCall(&Request->pMessages[i],FixtureString(Call,"id"),
                FixtureString(Fn,"name"),FixtureString(Fn,"arguments"))) return false;
        }
    }
    for (size_t i=0;Tools && i<xrtValueCount(Tools);++i) {
        xvalue* Fn=FixtureField(xrtValueArrayGet(Tools,i),"function");
        char* Schema=xrtJsonStringify(FixtureField(Fn,"parameters"),false,NULL);
        bool Ok=Schema && xllmRequestAddTool(Request,FixtureString(Fn,"name"),
            FixtureString(Fn,"description"),Schema,false);
        xrtFree(Schema);
        if (!Ok) return false;
    }
    return true;
}

static bool FixtureEncode(const xllm_response* Reply,xllm_exchange_response* Response)
{
    xvalue* Frame=xrtJsonParse(XRT_STR_LITERAL("{\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"tool_calls\":[]}}]}"));
    xvalue* Choice=xrtValueArrayGet(FixtureField(Frame,"choices"),0u);
    xvalue* Delta=FixtureField(Choice,"delta");
    xvalue* Calls=FixtureField(Delta,"tool_calls");
    cstr Finish=Reply->iToolCallCount?"tool_calls":Reply->sFinishReason?Reply->sFinishReason:"stop";
    bool Ok=Calls && xrtValueObjectSetNew(Frame,XRT_STR_LITERAL("id"),xrtValueString(XRT_STR_LITERAL("fixture"))) &&
        xrtValueObjectSetNew(Frame,XRT_STR_LITERAL("model"),xrtValueString(xrtStrView(Reply->sModel?Reply->sModel:"fixture"))) &&
        xrtValueObjectSetNew(Choice,XRT_STR_LITERAL("finish_reason"),xrtValueString(xrtStrView(Finish))) &&
        xrtValueObjectSetNew(Delta,XRT_STR_LITERAL("content"),xrtValueString(xrtStrView(Reply->sContent?Reply->sContent:"")));
    for (size_t i=0;Ok && i<Reply->iToolCallCount;++i) {
        const xllm_tool_call* Source=&Reply->pToolCalls[i];
        xvalue* Item=xrtJsonParse(XRT_STR_LITERAL("{\"type\":\"function\",\"function\":{}}"));
        xvalue* Fn=FixtureField(Item,"function");
        Ok=Fn && xrtValueObjectSetNew(Item,XRT_STR_LITERAL("index"),xrtValueUInt(i)) &&
            xrtValueObjectSetNew(Item,XRT_STR_LITERAL("id"),xrtValueString(xrtStrView(Source->sId))) &&
            xrtValueObjectSetNew(Fn,XRT_STR_LITERAL("name"),xrtValueString(xrtStrView(Source->sName))) &&
            xrtValueObjectSetNew(Fn,XRT_STR_LITERAL("arguments"),xrtValueString(xrtStrView(Source->sArgumentsJson))) &&
            xrtValueArrayAppend(Calls,Item);
        xrtValueRelease(Item);
    }
    const xllm_usage* U=&Reply->tUsage;
    if (Ok && (U->uInputTokens || U->uOutputTokens || U->uTotalTokens || U->uReported)) {
        xvalue* Usage=xrtValueObject();
        uint32 Mask=U->uReported?U->uReported:XLLM_USAGE_INPUT|XLLM_USAGE_OUTPUT|XLLM_USAGE_TOTAL;
        Ok=Usage!=NULL;
        if (Ok && (Mask&XLLM_USAGE_INPUT))
            Ok=xrtValueObjectSetNew(Usage,XRT_STR_LITERAL("prompt_tokens"),xrtValueUInt(U->uInputTokens));
        if (Ok && (Mask&XLLM_USAGE_OUTPUT))
            Ok=xrtValueObjectSetNew(Usage,XRT_STR_LITERAL("completion_tokens"),xrtValueUInt(U->uOutputTokens));
        if (Ok && (Mask&XLLM_USAGE_TOTAL))
            Ok=xrtValueObjectSetNew(Usage,XRT_STR_LITERAL("total_tokens"),xrtValueUInt(U->uTotalTokens));
        if (Ok && ((Mask&XLLM_USAGE_CACHE_READ)||U->uCachedInputTokens)) {
            xvalue* Cache=xrtValueObject();
            Ok=Cache && xrtValueObjectSetNew(Cache,XRT_STR_LITERAL("cached_tokens"),xrtValueUInt(U->uCachedInputTokens)) &&
                xrtValueObjectSetTake(Usage,XRT_STR_LITERAL("prompt_tokens_details"),&Cache);
            xrtValueRelease(Cache);
        }
        Ok=Ok && xrtValueObjectSetTake(Frame,XRT_STR_LITERAL("usage"),&Usage);
        xrtValueRelease(Usage);
    }
    char* Json=Ok?xrtJsonStringify(Frame,false,NULL):NULL;
    char* Text=Json?xrtFormat("data: %s\n\ndata: [DONE]\n\n",Json):NULL;
    Response->sBody=Text?strdup(Text):NULL;
    if (Response->sBody) Response->iBodySize=strlen(Response->sBody);
    Response->uHttpStatus=200;
    snprintf(Response->sRequestId,sizeof(Response->sRequestId),"%s",Reply->sRequestId?Reply->sRequestId:"fixture");
    xrtFree(Text);xrtFree(Json);xrtValueRelease(Frame);
    return Response->sBody!=NULL;
}

static bool FixtureExchange(void* Data,const xllm_exchange_request* Wire,
    xllm_exchange_response* Response,xllm_error* Error)
{
    FixtureEndpoint* Peer=Data;
    xllm_request Request;
    xllm_response* Reply=NULL;
    xllmRequestInit(&Request);
    Request.pCancel=Wire->pCancel;
    Request.uDeadline=Wire->uDeadline;
    xvalue* Body=xrtJsonParse(xrtStrViewN(Wire->sBody,Wire->iBodySize));
    bool Ok=Body && FixtureParse(Body,&Request);
    xrtValueRelease(Body);
    if (Ok) {
        xllm_result Result=Peer->Reply(Peer->Data,&Request,NULL,&Reply,Error);
        Ok=Result==XLLM_RESULT_OK && Reply && FixtureEncode(Reply,Response);
        if (Result==XLLM_RESULT_ERROR && Error->iHttpStatus>=400) {
            xvalue* Body=xrtValueObject();
            xvalue* Failure=xrtValueObject();
            Ok=Body && Failure &&
                xrtValueObjectSetNew(Failure,XRT_STR_LITERAL("message"),xrtValueString(xrtStrView(Error->sMessage))) &&
                xrtValueObjectSetNew(Failure,XRT_STR_LITERAL("code"),xrtValueString(xrtStrView(Error->sProviderCode))) &&
                xrtValueObjectSetTake(Body,XRT_STR_LITERAL("error"),&Failure);
            char* Json=Ok?xrtJsonStringify(Body,false,NULL):NULL;
            Response->sBody=Json?strdup(Json):NULL;
            Ok=Response->sBody!=NULL;
            if (Ok) {
                Response->iBodySize=strlen(Response->sBody);
                Response->uHttpStatus=(uint32)Error->iHttpStatus;
                xllmErrorInit(Error);
            }
            xrtFree(Json);xrtValueRelease(Failure);xrtValueRelease(Body);
        }
        if (Result==XLLM_RESULT_CANCELLED) Error->eCode=XLLM_ERROR_CANCELLED;
        if (Result==XLLM_RESULT_TIMEOUT) Error->eCode=XLLM_ERROR_TIMEOUT;
    }
    xllmResponseDestroy(Reply);
    xllmRequestUnit(&Request);
    return Ok;
}

static void FixtureRelease(void* Data,xllm_result Result,const xllm_usage* Usage,uint64_t EstimatedOutput,const xllm_error* Error)
{
    FixtureEndpoint* Peer=Data;
    (void)Result;(void)Usage;(void)EstimatedOutput;(void)Error;
    xllmClientDestroy(Peer->Client);
    free(Peer);
}

static bool FixtureAcquire(FixtureReply Reply,void* Data,const xwork_model_attempt* Attempt,
    xwork_model_route* Route,xllm_error* Error)
{
    FixtureEndpoint* Peer=calloc(1,sizeof(*Peer));
    xllm_client_config Config;
    if (!Peer) return false;
    Peer->Data=Data;Peer->Reply=Reply;
    xllmClientConfigInit(&Config);
    Config.sBaseUrl="http://127.0.0.1:1/v1";
    Config.sApiKey="test-only";
    Config.sModel=Attempt->sModel ? Attempt->sModel : "fixture";
    Config.eProvider=XLLM_PROVIDER_OPENAI_COMPAT;
    Config.uMaxOutputTokens=131072;
    Config.uTimeoutMs=0;
    Config.OnExchange=FixtureExchange;
    Config.pExchangeData=Peer;
    Route->pClient=Peer->Client=xllmClientCreate(&Config,Error);
    if (!Peer->Client) { free(Peer);return false; }
    Route->bAllowOptionalControls=true;
    Route->pLease=Peer;
    Route->Release=FixtureRelease;
    return true;
}

#define MDO_TEST_PEER(Name) \
    static xllm_result Name(void*,const xllm_request*,const xllm_stream_callbacks*,xllm_response**,xllm_error*); \
    static bool Acquire##Name(void* Data,const xwork_model_attempt* Attempt,xwork_model_route* Route,xllm_error* Error) \
    { return FixtureAcquire(Name,Data,Attempt,Route,Error); }
#endif

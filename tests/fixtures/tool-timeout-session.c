/* Full agent/session probe; the model callback is deterministic and offline. */
static unsigned ProbeMode, ProbeModelCalls, ProbeToolDone, ProbeToolFailed;
static char ProbeWire[140];
static bool ProbeInstallMcp(const char* Name)
{
    char Json[384], Error[512]={0}, Ref[97], Id[97];
    snprintf(Json,sizeof(Json),"{\"kind\":\"mcp\",\"id\":\"%s\",\"archive\":\"data/%s.zip\","
        "\"action\":\"install\",\"expected_revision\":\"\",\"trust_code\":true}",Name,Name);
    xvalue* Input=xrtJsonParse(xrtStrView(Json)), *Result=NULL;
    bool Ok=Input && MdoExtensionsManage(Input,NULL,NULL,&Result,Error);
    xrtValueRelease(Input); xrtValueRelease(Result);
    snprintf(Ref,sizeof(Ref),"mcp:qa.%s",Name);
    if (!Ok || !McpDefaultId(Ref,Id)) {printf("install failed: %s\n",Error);return false;}
    uint64 Until=MdoDeadlineAfterUs(7000000u);
    do {
        MdoMcpServerStatus S={0}; S.Size=sizeof(S);
        if(MdoMcpManagerGetStatus(Id,&S)&&S.Connected&&S.ToolsDiscovered&&S.DiscoveredToolCount==1) return true;
        xrtSleep(25);
    }while(!MdoDeadlineExpired(Until));
    printf("MCP did not discover %s\n",Name);return false;
}
static xcancel* ProbeCancel;
static xthread* ProbeStopThread;
static const char* ProbeNames[] = {"page-recover", "page-exhausted", "exec-timeout",
    "mcp-timeout", "nine-failures", "ten-failures", "failure-reset", "task-deadline", "user-stop", "mcp-http-timeout"};

static char* ProbeCopy(const char* Text)
{
    size_t Size=strlen(Text)+1u; char* Copy=(char*)malloc(Size);
    if (Copy) memcpy(Copy,Text,Size); return Copy;
}
static int32 ProbeStop(void* Data) { xrtSleep(50u); xrtCancelRequest((xcancel*)Data); return 0; }
static bool ProbeEvent(void* Data, const xwork_event* Event)
{
    (void)Data;
    if (Event->eKind == XWORK_EVENT_TOOL_DONE) { ++ProbeToolDone; if (!Event->bSuccess) ++ProbeToolFailed; }
    if ((ProbeMode==3u || ProbeMode==9u) && Event->eKind==XWORK_EVENT_TOOL_DONE && Event->sText)
        (void)sscanf(Event->sText,"loaded=%139s",ProbeWire);
    if ((ProbeMode==3u || ProbeMode==9u) && Event->eKind==XWORK_EVENT_TOOL_DONE)
        printf("http_tool=%s success:%d text:%.500s\n",Event->sToolName,Event->bSuccess,Event->sText?Event->sText:"");
    if (Event->eKind == XWORK_EVENT_TOOL_START && ProbeMode == 8u)
        ProbeStopThread = xrtThreadCreate(ProbeStop, ProbeCancel, 0u);
    return true;
}
#include "model-peer.h"
MDO_TEST_PEER(ProbeModel)
static xllm_result ProbeModel(void* Data, const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks, xllm_response** Output, xllm_error* Error)
{
    unsigned Step = ProbeModelCalls++, Repeats = (ProbeMode == 3u || ProbeMode == 9u) ? 2u : ProbeMode == 4u ? 9u :
        ProbeMode == 5u ? 10u : ProbeMode == 6u ? 19u : 1u;
    const char* Tool = "web_open"; char Arguments[2048], Id[64];
    xllm_response* Reply = (xllm_response*)calloc(1u, sizeof(*Reply));
    (void)Data; (void)Request; (void)Callbacks; (void)Error;
    if (!Reply || Step > 24u) { free(Reply); return XLLM_RESULT_ERROR; }
    bool Final = Step >= Repeats;
    if (ProbeMode >= 4u && ProbeMode <= 6u) {
        Tool = "read";
        snprintf(Arguments,sizeof(Arguments),"{\"path\":\"%s\"}",ProbeMode == 6u && Step == 9u ? "input.txt" : "missing.txt");
    } else if (ProbeMode == 2u) {
        Tool = "exec"; snprintf(Arguments,sizeof(Arguments),"{\"argv\":[%s,\"-c\",\"import time; time.sleep(1)\"],\"timeout_ms\":100}", PROBE_PYTHON_JSON);
    } else if (ProbeMode == 3u || ProbeMode == 9u) {
        char Server[97]; McpDefaultId(ProbeMode==9u ? "mcp:qa.httptimeout" : "mcp:qa.timeout",Server);
        Tool = Step ? ProbeWire : "load";
        if (Step) snprintf(Arguments,sizeof(Arguments),"{\"text\":\"probe\"}");
        else snprintf(Arguments,sizeof(Arguments),"{\"server\":\"%s\",\"tool\":\"echo\"}",Server);
    } else {
        snprintf(Arguments,sizeof(Arguments),"{\"url\":\"%s/%s\"}",PROBE_PAGE_ORIGIN,
            ProbeMode == 0u ? "recover" : ProbeMode == 7u ? "deadline" : ProbeMode == 8u ? "cancel" : "slow");
    }
    Reply->sContent = ProbeCopy(Final ? "Tool failure recovered" : "");
    Reply->sModel = ProbeCopy("offline-timeout-probe");
    Reply->sFinishReason = ProbeCopy(Final ? "stop" : "tool_calls");
    Reply->eFinish = Final ? XLLM_FINISH_STOP : XLLM_FINISH_TOOL_CALLS;
    if (!Reply->sContent || !Reply->sModel || !Reply->sFinishReason) goto failed;
    if (!Final) {
        Reply->pToolCalls = (xllm_tool_call*)calloc(1u,sizeof(xllm_tool_call));
        if (!Reply->pToolCalls) goto failed;
        Reply->iToolCallCount = 1u;
        snprintf(Id,sizeof(Id),"call-%u-%u",ProbeMode,Step);
        Reply->pToolCalls[0].sId = ProbeCopy(Id);
        Reply->pToolCalls[0].sName = ProbeCopy(Tool);
        Reply->pToolCalls[0].sArgumentsJson = ProbeCopy(Arguments);
        if (!Reply->pToolCalls[0].sId || !Reply->pToolCalls[0].sName || !Reply->pToolCalls[0].sArgumentsJson) goto failed;
    }
    *Output=Reply; return XLLM_RESULT_OK;
failed:
    xllmResponseDestroy(Reply); return XLLM_RESULT_ERROR;
}
void ServiceInit(XS_HostInfo* Host)
{
    bool Ok = true;
    ProbeProductInit(Host);
    /* Test-only authorization in this disposable translation unit. */
    xrtMutexLock(g_MdoAccount.Lock);
    strcpy(g_MdoAccount.Tokens.Access,"probe-secret");
    g_MdoAccount.Tokens.Expires=MdoDeadlineAfterUs(600000000u);
    g_MdoAccount.Tokens.MemberId=1;
    xrtMutexUnlock(g_MdoAccount.Lock);
    if (!MdoWebManagerReload()) { printf("probe_web_init_failed=1\n"); fflush(stdout); exit(1); }
    if(!ProbeInstallMcp("httptimeout") || (PROBE_FIRST_MODE==0 && !ProbeInstallMcp("timeout"))) {fflush(stdout);exit(1);}
    for (ProbeMode=PROBE_FIRST_MODE;ProbeMode<10u;++ProbeMode) {
        MdoSessionCreateOptions Create; MdoAgentRunOptions Options;
        MdoSession* Session=NULL; MdoAgentSession* Agent=NULL; MdoAgentRun* Run=NULL;
        xwork_run_result Result={0}; xwork_error Error={0}; xwork_result Outcome=XWORK_RESULT_ERROR;
        ProbeWire[0]=0; ProbeModelCalls=ProbeToolDone=ProbeToolFailed=0u;
        ProbeCancel=xrtCancelCreate(); ProbeStopThread=NULL;
        MdoSessionCreateOptionsInit(&Create);
        Create.ProjectId="default"; Create.RequestedId=ProbeNames[ProbeMode]; Create.Title=ProbeNames[ProbeMode];
        Create.Agent.WorkspaceRoot=PROBE_WORKSPACE; Create.Agent.AgentId="mdo.default";
        Create.Agent.ModelId="ornith-1.5-35b"; Create.Agent.Protocol=MDO_MODEL_PROTOCOL_OPENAI_RESPONSES;
        Create.Agent.ReasoningEffort="medium"; Create.Agent.PermissionProfile="full-access";
        Create.Agent.OnAcquireModel=AcquireProbeModel; Create.Agent.OnEvent=ProbeEvent;
        Session=MdoSessionCreate(&Create,&Error); Agent=Session?MdoSessionAgentRef(Session):NULL;
        MdoAgentRunOptionsInit(&Options); Options.Prompt=ProbeNames[ProbeMode]; Options.Cancel=ProbeCancel;
        if (ProbeMode==7u) Options.Deadline=MdoDeadlineAfterUs(100000u);
        Run=Agent?MdoAgentRunCreate(Agent,&Options,&Error):NULL;
        if (Run && MdoAgentRunStart(Run,&Error))
            Outcome=MdoAgentRunWait(Run,MdoDeadlineAfterUs(35000000u),&Result,&Error);
        if (ProbeStopThread) { xrtThreadWait(ProbeStopThread); xrtThreadDestroy(ProbeStopThread); }
        bool Pass=ProbeMode==7u ? (Outcome==XWORK_RESULT_TIMEOUT || Outcome==XWORK_RESULT_ERROR) && Error.eCode==XWORK_ERROR_TIMEOUT :
            ProbeMode==8u ? Outcome==XWORK_RESULT_CANCELLED && xrtCancelRequested(ProbeCancel) :
            Outcome==XWORK_RESULT_OK && Result.sFinalText && !strcmp(Result.sFinalText,"Tool failure recovered");
        if (ProbeMode==0u) Pass=Pass && ProbeToolDone==1u && ProbeToolFailed==0u;
        if (ProbeMode==1u || ProbeMode==2u || ProbeMode==3u || ProbeMode==9u) Pass=Pass && ProbeToolFailed==1u;
        if (ProbeMode==3u || ProbeMode==9u) Pass=Pass && ProbeWire[0] && ProbeToolDone==2u;
        if (ProbeMode==4u) Pass=Pass && ProbeToolFailed==9u;
        if (ProbeMode==5u) Pass=Pass && ProbeToolDone==10u && ProbeToolFailed==10u;
        if (ProbeMode==6u) Pass=Pass && ProbeToolFailed==18u;
        printf("session_case=%s pass:%d outcome:%d error:%d models:%u tools:%u failures:%u message:%s\n",
            ProbeNames[ProbeMode],Pass,Outcome,Error.eCode,ProbeModelCalls,ProbeToolDone,ProbeToolFailed,Error.sMessage);
        Ok=Ok && Pass;
        xworkRunResultUnit(&Result); MdoAgentRunDestroy(Run); MdoAgentSessionRelease(Agent);
        MdoSessionRelease(Session); xrtCancelDestroy(ProbeCancel); fflush(stdout);
    }
    ServiceUnit(Host);
    printf("timeout_sessions_ok=%d\n",Ok); fflush(stdout); exit(Ok?0:1);
}

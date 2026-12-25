#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xsbase.h>
#include <xwork.h>

static char Payload[40001];
static const unsigned char ImageBytes[]={
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,
    0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,
    0x08,0x04,0x00,0x00,0x00,0xb5,0x1c,0x0c,0x02,0x00,0x00,0x00,
    0x0b,0x49,0x44,0x41,0x54,0x78,0xda,0x63,0xfc,0xff,0x1f,0x00,
    0x03,0x03,0x02,0x00,0xef,0xbf,0x97,0xdb,0x00,0x00,0x00,0x00,
    0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82,
};
static xwork_result Large(void* Data, const xwork_tool_context* Context,
    const char* Json, xwork_tool_result_writer* Writer, xwork_error* Error) {
    xwork_artifact_info Info; (void)Json;
    xworkArtifactInfoInit(&Info);
    if (!xworkToolResultWriterSetSuccess(Writer, true) ||
        !xworkToolResultWriterWriteText(Writer, Payload) ||
        !xworkToolResultWriterSaveArtifact(Writer, Context, Payload,
            strlen(Payload), "text/plain", &Info, Error)) return XWORK_RESULT_ERROR;
    if (Data) {
        if (!xworkToolResultWriterSetImage(Writer,ImageBytes,sizeof(ImageBytes),"image/png"))
            return XWORK_RESULT_ERROR;
    }
    return XWORK_RESULT_OK;
}
static void Run(bool Image) {
    xllm_session_config SC; xwork_agent_config AC; xwork_error Error;
    xwork_tool_definition Tool={0};xwork_executor Executor={0};
    xwork_executor_ctx Context={0};xwork_executor_result Result={0};
    xllm_tool_call Call={0};xllm_message Assistant;
    xllmSessionConfigInit(&SC);
    xllm_session* Session=xllmSessionCreate(&SC,NULL);
    xworkAgentConfigInit(&AC);AC.pSession=Session;AC.sWorkspaceRoot=".";
    AC.sArtifactDirectory=".build/computer-use/result-cap-artifacts";
    AC.ResultLimits.OtherBytes=12u*1024u;AC.bRegisterBuiltinTools=false;
    xwork_agent* Agent=xworkAgentCreate(&AC,&Error);
    Tool.sName="large_result";Tool.sDescription="Large typed result";
    Tool.sParametersJson="{\"type\":\"object\"}";Tool.uEffects=XWORK_TOOL_EFFECT_READ;
    Tool.OnExecuteV2=Large;Tool.pUserData=Image?(void*)1:NULL;
    if(!Agent||!xworkAgentRegisterTool(Agent,&Tool,&Error)||
        !xworkExecutorBind(&Executor,Agent,&Error))exit(2);
    Context.uTurn=xllmSessionBeginTurn(Session);
    Call.sId=Image?"large-image":"large-text";Call.sName="large_result";Call.sArgumentsJson="{}";
    xllmMessageInit(&Assistant,XLLM_ROLE_ASSISTANT);
    if(!xllmMessageAddToolCall(&Assistant,Call.sId,Call.sName,"{}")||
       !xllmSessionAddMessage(Session,Context.uTurn,&Assistant,0))exit(3);
    xllmMessageUnit(&Assistant);
    if(!Executor.pExecute(Executor.pUserData,&Call,&Context,&Result)||!Result.bSuccess){
        printf("failed image=%d %.160s\n",(int)Image,Result.sContent?Result.sContent:"");exit(4);
    }
    printf("inline_bytes=%zu image=%d\n",strlen(Result.sContent),(int)Image);
    if(strlen(Result.sContent)>AC.ResultLimits.OtherBytes){puts("typed_result_exceeded_first_delivery_limit");exit(17);}
    if(Image && (!Result.pImageBytes||Result.iImageSize!=sizeof(ImageBytes)||
        memcmp(Result.pImageBytes,ImageBytes,sizeof(ImageBytes))))exit(6);
    bool Added=Image?xllmSessionAddToolResultWithImage(Session,Context.uTurn,Call.sId,
        Result.sContent,Result.pImageBytes,Result.iImageSize,Result.sImageMime,NULL):
        xllmSessionAddToolResult(Session,Context.uTurn,Call.sId,Result.sContent,NULL);
    if(!Added||!strstr(Result.sContent,"full output saved as artifact"))exit(5);
    xworkExecutorUnbind(&Executor);xworkAgentDestroy(Agent);xllmSessionDestroy(Session);
}
void ServiceInit(XS_HostInfo* Host){
    (void)Host;memset(Payload,'a',sizeof(Payload)-1);Payload[sizeof(Payload)-1]=0;
    Run(false);Run(true);puts("typed_result_cap=PASS");fflush(stdout);exit(0);
}
void ServiceUnit(XS_HostInfo* Host){(void)Host;}

"""Exercise host capture, SDK callbacks and request-only projection with the locked xs."""
import argparse
from pathlib import Path
import tempfile
from test_session_runtime import ROOT, PROBE_SOURCE, run_probe, write_site

PROBE = PROBE_SOURCE.split("typedef struct Probe")[0] + r"""
static unsigned Captures,Renders,Pairs;
static mdo_result Capture(void* U,const mdo_context_record_v1* R,mdo_context_writer_v1* W)
{
    (void)U;++Captures;
    return R->ResultText && W->SetMetadataJson(W->Context,"{\"count\":9}") &&
        W->SetSummary(W->Context,"summary nine") && W->SetResourceKey(W->Context,"resource") &&
        W->SetArgumentsJson(W->Context,"{\"body\":\"short\"}")?MDO_RESULT_OK:MDO_RESULT_ERROR;
}
static mdo_result Render(void* U,const mdo_context_record_v1* R,mdo_context_level L,mdo_context_writer_v1* W)
{
    (void)U;++Renders;
    return R->MetadataJson && W->SetResultText(W->Context,L==MDO_CONTEXT_SUMMARY?"summary nine":"compact nine")?MDO_RESULT_OK:MDO_RESULT_ERROR;
}
static int Compare(void* U,const mdo_context_record_v1* A,const mdo_context_record_v1* B)
{
    (void)U;++Pairs;
    return A->MetadataJson && B->MetadataJson && !A->ResultText && !B->ArgumentsJson?1:-1;
}
static mdo_result Merge(void* U,const mdo_context_record_v1* A,const mdo_context_record_v1* B,mdo_context_writer_v1* W)
{
    (void)U;(void)A;(void)B;
    return W->SetResultText(W->Context,"merged nine")?MDO_RESULT_OK:MDO_RESULT_ERROR;
}
static bool Add(xllm_request* Q,cstr Id,cstr Name,cstr Args,cstr Text)
{
    xllm_message M;xllmMessageInit(&M,XLLM_ROLE_ASSISTANT);
    bool Ok=xllmMessageAddToolCall(&M,Id,Name,Args) && xllmRequestAddMessage(Q,&M) && xllmRequestAddToolResult(Q,Id,Text);
    xllmMessageUnit(&M);return Ok;
}
#define CHECK(F) do{if(!(F)){printf("check_failed=%d\n",__LINE__);return false;}}while(0)
static bool Run(void)
{
    CHECK(MdoHomeInit());
    MdoModuleGeneration G={0};MdoModuleToolBinding T={0};T.Id="qa";T.Owner=&G;
    G.Tools=&T;G.ToolCount=1;strcpy(G.SourceHash,"source");
    MdoModuleRegistrarContext Reg={0};Reg.Generation=&G;
    mdo_tool_context_policy_v1 Policy={MDO_V1_HEADER(mdo_tool_context_policy_v1),"other",MDO_CONTEXT_CUSTOM,4,1,0,NULL,Capture,Render,NULL,NULL};
    char Error[512]={0};
    CHECK(MdoModulesRegistrarAddToolPolicy(&Reg,&Policy,Error,sizeof(Error))==MDO_RESULT_ERROR);
    Reg.Failed=false;Policy.ToolId="qa";
    CHECK(MdoModulesRegistrarAddToolPolicy(&Reg,&Policy,Error,sizeof(Error))==MDO_RESULT_OK);
    CHECK(MdoModulesRegistrarAddToolPolicy(&Reg,&Policy,Error,sizeof(Error))==MDO_RESULT_ERROR);
    MdoModuleCatalog Catalog={0};MdoModuleToolBinding* List[]={&T};Catalog.Tools=List;Catalog.ToolCount=1;
    MdoAgentOwner Owner={0};strcpy(Owner.ProductProject,"default");strcpy(Owner.ProductSession,"qc");Owner.Modules=&Catalog;
    mdo_sdk_context_v1 App={0};App.SessionId="qc";App.ProjectId="default";
    mdo_tool_context_v1 Tool={0};Tool.Application=&App;
    char Huge[3100];memset(Huge,'a',3000);Huge[3000]=0;
    char* Args=xrtFormat("{\"body\":\"%s\"}",Huge);
    char* Full=xrtFormat("status: success\ntool: qa\n%s",Huge);
    xllm_request Q;xllmRequestInit(&Q);
    CHECK(xllmRequestAddTool(&Q,"read","Read","{}",false));
    CHECK(xllmRequestAddTool(&Q,"qa","QA","{\"type\":\"object\",\"required\":[\"body\"],\"properties\":{\"body\":{\"type\":\"string\"}}}",false));
    for(int I=0;I<7;I++){
        char Id[20];snprintf(Id,sizeof(Id),"call-%d",I);Tool.ToolCallId=Id;
        MdoCapture C={0};C.Fields=xrtValueObject();C.Size=3000;C.Text=Huge;
        if(I==1)CHECK(MdoCaptureRetention(&C,MDO_CONTEXT_PIN));
        MdoCaptureFinish(&C,&T,&Tool,Args);xrtValueRelease(C.Fields);
        CHECK(Add(&Q,Id,"qa",Args,I==2?"status: error\ntool: qa\nfailed":Full));
    }
    CHECK(Captures==7 && Renders==14);
    MdoAgentInstance I={0};I.Model.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context\":{\"mode\":\"compact\",\"allow_arguments\":true}}}"));
    CHECK(MdoAgentConfigValidate(I.Configuration,Error,sizeof(Error)));
    for(int Round=0;Round<3;Round++){
        xllm_request Copy;CHECK(MdoAgentsRequestCopy(&Q,&Copy));
        MdoContextPrepare(&Owner,&I,&Copy,24576);
        cstr Result=Copy.pMessages[1].sContent;
        CHECK(strstr(Result,"compact nine") && strstr(Result,"Full result: read @results/") && strstr(Result,"Original arguments: read @results/"));
        CHECK(!strcmp(Copy.pMessages[0].pToolCalls[0].sArgumentsJson,"{\"body\":\"short\"}"));
        CHECK(!strcmp(Copy.pMessages[3].sContent,Full) && strstr(Copy.pMessages[5].sContent,"failed"));
        for(unsigned K=7;K<14;K+=2)CHECK(!strcmp(Copy.pMessages[K].sContent,Full));
        CHECK(!strcmp(Q.pMessages[1].sContent,Full) && !strcmp(Q.pMessages[0].pToolCalls[0].sArgumentsJson,Args));
        CHECK(Captures==7 && Renders==14);
        xllmRequestUnit(&Copy);
        if(Round==1){MdoContextCacheFree(I.ContextCache);I.ContextCache=NULL;}
    }
    xrtValueRelease(I.Configuration);
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context\":{\"mode\":\"full\"},\"tool_context_overrides\":{\"qa\":{\"mode\":\"summary\"}}}}"));
    xllm_request Copy;CHECK(MdoAgentsRequestCopy(&Q,&Copy));
    MdoContextPrepare(&Owner,&I,&Copy,24576);
    CHECK(strstr(Copy.pMessages[1].sContent,"summary nine") && !strcmp(Copy.pMessages[0].pToolCalls[0].sArgumentsJson,Args));
    xllmRequestUnit(&Copy);
    CHECK(MdoAgentsRequestCopy(&Q,&Copy));strcpy(G.SourceHash,"changed");
    MdoContextPrepare(&Owner,&I,&Copy,24576);CHECK(!strcmp(Copy.pMessages[1].sContent,Full));xllmRequestUnit(&Copy);
    strcpy(G.SourceHash,"source");T.History.Compare=Compare;T.History.Merge=Merge;
    xrtValueRelease(I.Configuration);
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context\":{\"mode\":\"compact\"}}}"));
    for(int J=0;J<2;J++){
        CHECK(MdoAgentsRequestCopy(&Q,&Copy));
        MdoContextPrepare(&Owner,&I,&Copy,24576);CHECK(strstr(Copy.pMessages[1].sContent,"merged nine"));xllmRequestUnit(&Copy);
    }
    printf("pairs=%u\n",Pairs);
    CHECK(Pairs==1);
    MdoCapture Invalid={0};Invalid.Fields=xrtValueObject();
    CHECK(!MdoCaptureMetadata(&Invalid,"[]") && Invalid.Disabled);xrtValueRelease(Invalid.Fields);
    CHECK(!MdoContextArguments(MdoContextTool(&Q,"qa"),Args,"{\"missing\":1}"));
    xrtValueRelease(I.Configuration);xllmRequestUnit(&Q);
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context_overrides\":{\"write\":{\"mode\":\"compact\",\"allow_arguments\":true,\"argument_fields\":[\"body\"]}}}}"));
    CHECK(MdoAgentConfigValidate(I.Configuration,Error,sizeof(Error)));
    xllmRequestInit(&Q);
    CHECK(xllmRequestAddTool(&Q,"write","Write","{\"type\":\"object\",\"properties\":{\"body\":{\"type\":\"string\"}}}",false));
    CHECK(xllmRequestAddTool(&Q,"read","Read","{}",false));
    CHECK(Add(&Q,"write1","write",Args,"status: success\ntool: write\nOK"));
    for(int J=0;J<4;J++)CHECK(xllmRequestAddTextMessage(&Q,XLLM_ROLE_ASSISTANT,"later"));
    I.Model.Protocol=MDO_MODEL_PROTOCOL_OPENAI_RESPONSES;
    MdoContextPrepare(&Owner,&I,&Q,24576);
    CHECK(!strcmp(Q.pMessages[0].pToolCalls[0].sArgumentsJson,Args));
    I.Model.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    MdoContextPrepare(&Owner,&I,&Q,24576);
    CHECK(strstr(Q.pMessages[0].pToolCalls[0].sArgumentsJson,"omitted 3000 bytes") &&
        strstr(Q.pMessages[1].sContent,"Original arguments: read @results/"));
    xrtValueRelease(I.Configuration);xllmRequestUnit(&Q);
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context_overrides\":{\"mcp__*\":{\"strategy\":\"structured\",\"allow_reference\":false,\"fields\":[\"total\"],\"mode\":\"compact\"}}}}"));
    CHECK(MdoAgentConfigValidate(I.Configuration,Error,sizeof(Error)));
    xllmRequestInit(&Q);
    char* Row=xrtFormat("status: success\ntool: mcp__qa\n{\"total\":7,\"data\":\"%s\"}",Huge);
    CHECK(Add(&Q,"mcp1","mcp__qa","{}",Row));
    for(int J=0;J<4;J++)CHECK(xllmRequestAddTextMessage(&Q,XLLM_ROLE_ASSISTANT,"response"));
    MdoContextPrepare(&Owner,&I,&Q,24576);
    CHECK(strstr(Q.pMessages[1].sContent,"\"total\":7") && !strstr(Q.pMessages[1].sContent,"data"));
    xrtFree(Row);xrtValueRelease(I.Configuration);xllmRequestUnit(&Q);
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_result_max_bytes\":8}}"));
    xllm_message Failure;xllmMessageInit(&Failure,XLLM_ROLE_TOOL);
    CHECK(xllmMessageSetContent(&Failure,"status: error\ntool: read\nread_failure: reason=not_found"));
    CHECK(MdoAgentsHistoryMessage(NULL,0,0,0,&Failure,&I)==XLLM_RENDER_KEEP);
    CHECK(strstr(Failure.sContent,"reason=not_found"));xllmMessageUnit(&Failure);
    xrtValueRelease(I.Configuration);
    const char* Modes[]={"dedup","delta","latest","progress"};
    const char* Labels[]={"Same result as tool call b","Earlier version of b","Earlier state","Earlier progress"};
    for(int K=0;K<4;K++){
        char* Config=xrtFormat("{\"history\":{\"tool_context_overrides\":{\"qa_state\":{\"strategy\":\"%s\",\"mode\":\"compact\",\"allow_reference\":false,\"resource_field\":\"resource\"}}}}",Modes[K]);
        I.Configuration=xrtJsonParse(xrtStrView(Config));xrtFree(Config);
        CHECK(MdoAgentConfigValidate(I.Configuration,Error,sizeof(Error)));
        xllmRequestInit(&Q);
        char* Old=xrtFormat("status: success\ntool: qa_state\n{\"resource\":\"X\",\"data\":\"%s甲\"}",Huge);
        char* New=xrtFormat("status: success\ntool: qa_state\n{\"resource\":\"X\",\"data\":\"%s乙\"}",Huge);
        CHECK(Add(&Q,"a","qa_state","{}",Old) && Add(&Q,"b","qa_state","{}",K?New:Old));
        for(int J=0;J<5;J++)CHECK(xllmRequestAddTextMessage(&Q,XLLM_ROLE_ASSISTANT,"later"));
        MdoContextPrepare(&Owner,&I,&Q,24576);
        CHECK(strstr(Q.pMessages[1].sContent,Labels[K]) && !strcmp(Q.pMessages[3].sContent,K?New:Old));
        xrtFree(Old);xrtFree(New);xrtValueRelease(I.Configuration);xllmRequestUnit(&Q);
    }
    I.Configuration=xrtJsonParse(xrtStrView("{\"history\":{\"tool_context\":{\"mode\":\"reference\"}}}"));
    xllmRequestInit(&Q);
    CHECK(Add(&Q,"call-0","qa",Args,Full));
    for(int J=0;J<5;J++)CHECK(xllmRequestAddTextMessage(&Q,XLLM_ROLE_ASSISTANT,"later"));
    MdoContextPrepare(&Owner,&I,&Q,24576);
    CHECK(!strcmp(Q.pMessages[1].sContent,Full)); /* read unavailable */
    CHECK(xllmRequestAddTool(&Q,"read","Read","{}",false));
    MdoContextPrepare(&Owner,&I,&Q,24576);
    CHECK(strstr(Q.pMessages[1].sContent,"Full result: read @results/"));
    xrtValueRelease(I.Configuration);MdoContextCacheFree(I.ContextCache);
    xllmRequestUnit(&Q);xrtFree(Args);xrtFree(Full);
    MdoHomeUnit();return true;
}
void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;printf("tool_context=%d\n",Run());printf("probe_done=1\n");
}
"""

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT/"xs.exe")
    host = parser.parse_args().host.resolve()
    with tempfile.TemporaryDirectory(dir=ROOT/".build", prefix="tool-context-") as raw:
        base = Path(raw)
        site, home = base/"site", base/"home"
        write_site(site)
        (site/"probe.c").write_text(PROBE, encoding="utf-8")
        text = run_probe(host, site, home)
        if "check_failed=" in text:
            line = int(text.split("check_failed=")[1].splitlines()[0])
            raise AssertionError(PROBE.splitlines()[line-1] + "\n" + text[-800:])
        assert "tool_context=1" in text, text[-1500:]
        data = list((home/"sessions/default/qc/artifacts").rglob("*-history-*.txt"))
        assert sorted(len(p.read_bytes()) for p in data) == [3000, 3011]
        print("Tool context: PASS")

if __name__ == "__main__":
    main()

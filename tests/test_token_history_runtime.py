"""Exercise the real render-time history policy through the locked xs runtime."""
import argparse
import tempfile
from pathlib import Path
from test_session_runtime import ROOT, PROBE_SOURCE, run_probe, write_site

PROBE = PROBE_SOURCE.split('typedef struct Probe')[0] + r"""
static bool AddBatch(xllm_request* Q,unsigned Index,const char* Name,const char* Text)
{
    char Id[32];snprintf(Id,sizeof(Id),"call-%u",Index);
    xllm_message M;xllmMessageInit(&M,XLLM_ROLE_ASSISTANT);
    bool Ok=xllmMessageAddToolCall(&M,Id,Name,"{}") && xllmRequestAddMessage(Q,&M) &&
        xllmRequestAddToolResult(Q,Id,Text);
    xllmMessageUnit(&M);return Ok;
}
static uint64 EstimateResults(const xllm_request* Q)
{
    uint64 Tokens=0;
    for(size_t I=0;I<Q->iMessageCount;I++)
        if(Q->pMessages[I].eRole==XLLM_ROLE_TOOL)Tokens+=xllmEstimateMessageTokens(&Q->pMessages[I]);
    return Tokens;
}
static bool SameResults(const xllm_request* A,const xllm_request* B)
{
    if(A->iMessageCount!=B->iMessageCount)return false;
    for(size_t I=0;I<A->iMessageCount;I++){
        const xllm_message* M=&A->pMessages[I];
        const xllm_message* N=&B->pMessages[I];
        if(M->eRole!=N->eRole)return false;
        if(M->eRole==XLLM_ROLE_TOOL && (strcmp(M->sToolCallId,N->sToolCallId) ||
           strcmp(M->sContent,N->sContent)))return false;
    }
    return true;
}
static bool SameDigest(MdoHistoryDigestCache* Cache,const char* Text,const char* Expected)
{
    xllm_message M;
    xllmMessageInit(&M,XLLM_ROLE_TOOL);
    bool Ok=xllmMessageSetContent(&M,Text);
    if(Ok){
        MdoHistoryDigestMessage(Cache,&M,true);
        Ok=!strcmp(M.sContent,Expected);
    }
    xllmMessageUnit(&M);
    return Ok;
}
void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    xllm_request Ledger,View;
    xllmRequestInit(&Ledger);
    char Text[3008]="HEAD-";
    for(unsigned I=0;I<990;I++)strcat(Text,"中");
    strcat(Text,"-TAIL");
    bool Ok=xllmRequestAddTextMessage(&Ledger,XLLM_ROLE_USER,"KEEP TASK") &&
        AddBatch(&Ledger,0,"goal",Text);
    for(unsigned I=1;I<42;I++)Ok=Ok&&AddBatch(&Ledger,I,"read",Text);
    Ok=Ok&&MdoAgentsRequestCopy(&Ledger,&View);
    if(!Ok){printf("setup_failed\nprobe_done=1\n");return;}
    MdoAgentInstance Work={0};
    MdoHistoryWorkingSet(&Work,&View,838928u);
    Ok=!strcmp(View.pMessages[4].sContent,Text);
    MdoHistoryWorkingSet(&Work,&View,24576u);
    unsigned Reduced=0;
    for(unsigned I=0;I<42;I++){
        size_t Index=2u+2u*I;
        xllm_message* M=&View.pMessages[Index];
        Ok=Ok&&!strcmp(Ledger.pMessages[Index].sContent,Text)&&
            !strcmp(M->sToolCallId,View.pMessages[Index-1].pToolCalls[0].sId);
        if(!I||I>=38)Ok=Ok&&!strcmp(M->sContent,Text);
        if(strstr(M->sContent,"older tool excerpts")){
            ++Reduced;
            Ok=Ok&&strstr(M->sContent,"HEAD-")&&strstr(M->sContent,"-TAIL")&&strlen(M->sContent)<960;
        }
    }
    Ok=Ok&&Reduced>0&&!strcmp(View.pMessages[0].sContent,"KEEP TASK")&&View.iMessageCount==Ledger.iMessageCount;
    MdoHistoryDigestRelease(Work.HistoryDigests);
    Work.HistoryDigests=NULL;
    /* Warm a new instance one block ahead, then compare to the cold request. */
    xllm_request Next;
    if(!MdoAgentsRequestCopy(&Ledger,&Next)){printf("copy_error\nprobe_done=1\n");return;}
    MdoHistoryWorkingSet(&Work,&Next,180000u);
    Ok=Ok&&SameResults(&Ledger,&Next);
    xllmRequestUnit(&Next);
    if(!Work.HistoryDigests || !Work.HistoryDigests->Thread){printf("no_worker\nprobe_done=1\n");return;}
    /* Rendering before collecting the worker must already give the final bytes. */
    Ok=Ok&&SameDigest(Work.HistoryDigests,Text,View.pMessages[4].sContent);
    for(unsigned I=0;I<300 && !xrtAtomic32Load(&Work.HistoryDigests->Ready,XMEMORY_ACQUIRE);I++)
        xrtSleep(5);
    Ok=Ok&&xrtAtomic32Load(&Work.HistoryDigests->Ready,XMEMORY_ACQUIRE)&&
        Work.HistoryDigests->Count==1&&!strcmp(Work.HistoryDigests->Pending[0].Result.Summary,View.pMessages[4].sContent);
    if(!MdoAgentsRequestCopy(&Ledger,&Next)){printf("copy_error\nprobe_done=1\n");return;}
    MdoHistoryWorkingSet(&Work,&Next,24576u);
    uint64 Full=EstimateResults(&Ledger),Cold=EstimateResults(&View),Warm=EstimateResults(&Next);
    Ok=Ok&&SameResults(&View,&Next)&&Warm==Cold&&Warm<Full/2u;
    printf("history_results full=%llu cold=%llu warm=%llu\n",
           (unsigned long long)Full,(unsigned long long)Cold,(unsigned long long)Warm);
    xllmRequestUnit(&Next);
    if(!MdoAgentsRequestCopy(&Ledger,&Next)){printf("copy_error\nprobe_done=1\n");return;}
    /* An old worker result must not replace new text at the same call ID. */
    char* Changed=xrtFormat("NEW-%s",Text);
    Ok=Ok&&Changed&&xllmMessageSetContent(&Next.pMessages[6],Changed);
    xrtFree(Changed);
    MdoHistoryWorkingSet(&Work,&Next,24576u);
    Ok=Ok&&!strncmp(Next.pMessages[6].sContent,"NEW-HEAD-",9)&&
        !strcmp(Ledger.pMessages[6].sContent,Text);
    Ok=Ok&&strstr(Next.pMessages[4].sContent,"older tool excerpts")&&
        !strcmp(Next.pMessages[2].sContent,Text)&&!strcmp(Next.pMessages[84].sContent,Text)&&
        !strcmp(Ledger.pMessages[4].sContent,Text);
    xllmRequestUnit(&Next);
    MdoHistoryDigestRelease(Work.HistoryDigests);
    Work.HistoryDigests=NULL;
    /* A cold resume must reproduce the previously sent bytes. */
    if(!MdoAgentsRequestCopy(&Ledger,&Next)){printf("copy_error\nprobe_done=1\n");return;}
    MdoHistoryWorkingSet(&Work,&Next,24576u);
    Ok=Ok&&SameResults(&View,&Next)&&
        !strcmp(Next.pMessages[84].sContent,Text);
    xllmRequestUnit(&Next);
    /* A missing cache and a table filled with unrelated entries must agree. */
    Ok=Ok&&SameDigest(NULL,Text,View.pMessages[4].sContent);
    if(Work.HistoryDigests){
        memset(Work.HistoryDigests->Saved,0,sizeof(Work.HistoryDigests->Saved));
        for(size_t I=0;I<MDO_DIGEST_SLOTS;I++)Work.HistoryDigests->Saved[I].Summary[0]='x';
        Ok=Ok&&SameDigest(Work.HistoryDigests,Text,View.pMessages[4].sContent);
    }else Ok=false;
    MdoHistoryDigestRelease(Work.HistoryDigests);
    MdoAgentOwner Owner={0};
    MdoAgentInstance Role={0};
    Owner.ReadBatchWidth=4;
    Ledger.bParallelToolCalls=true;
    Ok=Ok&&MdoAgentsReadBatch(&Owner,&Role,&Ledger)==0;
    Role.Model.Info.Capabilities=XLLM_CAP_PARALLEL_TOOL_CALL;
    Ok=Ok&&MdoAgentsReadBatch(&Owner,&Role,&Ledger)==4;
    Role.Configuration=xrtJsonParse(XRT_STR_LITERAL("{\"model_options\":{\"parallel_tool_calls\":false}}"));
    Ok=Ok&&Role.Configuration&&MdoAgentsReadBatch(&Owner,&Role,&Ledger)==0;
    xrtValueRelease(Role.Configuration);
    xllm_request Batch;
    if(!xllmRequestAddTool(&Ledger,"read","Read file","{}",false) ||
       !MdoAgentsPrepareCopy(&Ledger,&Batch,4,true))Ok=false;
    else {
        Ok=Ok&&strstr(Batch.pTools[0].sDescription,"up to 4 read calls")&&
            !strcmp(Ledger.pTools[0].sDescription,"Read file");
        xllmRequestUnit(&Batch);
    }
    Ok=Ok&&!MdoHistoryPayload("status: error\ntool: read\ninvalid","read")&&
        !MdoHistoryPayload("status: success\ntool: load\nok","read")&&
        !strcmp(MdoHistoryPayload("status: success\ntool: read\nok","read"),"ok");
    xllm_request Pages;
    xllmRequestInit(&Pages);
    for(unsigned I=0;I<5;I++){
        char File[4096];
        snprintf(File,sizeof(File),"status: success\ntool: read\nfile: source (3000 bytes)\n1: %s\n2: %s\n3: %s\n\n[complete: end of file at line 3; eof=true]\n",
            "start",I==2?"changed":"original",Text);
        char Key[20];snprintf(Key,sizeof(Key),"page_%u",I);
        xllm_message Answer;xllmMessageInit(&Answer,XLLM_ROLE_ASSISTANT);
        bool Added=xllmMessageAddToolCall(&Answer,Key,"read",I==3?"{\"path\":\"source\",\"offset\":0}":
            I==4?"{\"path\":\"different\"}":"{\"path\":\"source\"}") &&
            xllmRequestAddMessage(&Pages,&Answer)&&xllmRequestAddToolResult(&Pages,Key,File);
        xllmMessageUnit(&Answer);
        if(!Added){printf("fixture_error\nprobe_done=1\n");return;}
    }
    MdoHistoryReadVersions(NULL,&Pages);
    Ok=Ok&&strstr(Pages.pMessages[1].sContent,"3: HEAD-")&&
        strstr(Pages.pMessages[3].sContent,"Unchanged since full read call page_0")&&
        strstr(Pages.pMessages[5].sContent,"2: changed")&&!strstr(Pages.pMessages[5].sContent,"3: HEAD-")&&
        strstr(Pages.pMessages[7].sContent,"3: HEAD-")&&strstr(Pages.pMessages[9].sContent,"3: HEAD-");
    xllmRequestUnit(&Pages);
    MdoAgentOwner GoalOwner={.GoalRequired=true,.GoalToolInstalled=true,.GoalSchema="{}",.GoalDescription="native"};
    xwork_tool_info Definition={.sSource="mdo-goals",.sSerialGroup="mdo.goal",.uEffects=XWORK_TOOL_EFFECT_SCHEDULE,
        .sDescription="native",.sParametersJson="{}"};
    xllm_request GoalRequest;xllmRequestInit(&GoalRequest);
    Ok=Ok&&MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true)&&
        xllmRequestAddTool(&GoalRequest,"goal","native","{}",false)&&
        !MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true)&&
        MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,false);
    Definition.sSource="other";Ok=Ok&&MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true);
    Definition.sSource="mdo-goals";GoalRequest.pTools[0].sParametersJson[0]='[';
    Ok=Ok&&MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true);
    GoalRequest.pTools[0].sParametersJson[0]='{';GoalRequest.eToolChoice=XLLM_TOOL_CHOICE_NONE;
    Ok=Ok&&MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true);
    GoalRequest.eToolChoice=XLLM_TOOL_CHOICE_AUTO;
    Ok=Ok&&xllmRequestAddTool(&GoalRequest,"goal","native","{}",false)&&
        MdoAgentsGoalContract(&GoalOwner,&GoalRequest,&Definition,true);
    xllmRequestUnit(&GoalRequest);
    char Large[5200];memset(Large,' ',5000);strcpy(Large+5000,"{}");
    xllm_request Schemas,ToolView;
    xllmRequestInit(&Schemas);
    xllmRequestAddTool(&Schemas,"tools","Find","{}",false);
    xllmRequestAddTool(&Schemas,"mcp__qa__large","QA",Large,false);
    xllmRequestAddTool(&Schemas,"load","Load","{}",false);
    xllmRequestAddTool(&Schemas,"mcp__qa__small","Small","{}",false);
    Ok=Ok&&MdoAgentsPrepareCopy(&Schemas,&ToolView,0,true);
    if(Ok){
        Ok=ToolView.iToolCount==3&&!strcmp(ToolView.pTools[0].sName,"load")&&
            !strcmp(ToolView.pTools[2].sName,"mcp__qa__small");
        xllmRequestUnit(&ToolView);
    }
    MdoAgentInstance Scoped={0};
    Scoped.RevokedTools=xrtValueObject();
    Ok=Ok&&xrtValueObjectSetNew(Scoped.RevokedTools,XRT_STR_LITERAL("load"),xrtValueBool(true))&&
        MdoAgentsPrepareToolView(&Schemas,&ToolView,0,true,&Scoped,NULL);
    if(Ok){
        Ok=ToolView.iToolCount==3 && !strcmp(ToolView.pTools[0].sName,"tools") &&
            !strcmp(ToolView.pTools[1].sName,"mcp__qa__large") && Schemas.iToolCount==4;
        xllmRequestUnit(&ToolView);
    }
    xrtValueRelease(Scoped.RevokedTools);
    char* Report=xrtFormat("status: success\ntool: load\nloaded=mcp__qa__large\nserver=qa\nremote_tool=large\ninput_schema=%s",Large);
    if(Ok&&AddBatch(&Schemas,45,"load",Report)&&MdoAgentsPrepareCopy(&Schemas,&ToolView,0,true)){
        MdoAgentsSchemaReceipts(&ToolView);
        Ok=ToolView.iToolCount==4&&!strcmp(ToolView.pTools[2].sName,"mcp__qa__large")&&
            !strcmp(ToolView.pMessages[1].sContent,"status: success\ntool: load\nloaded=mcp__qa__large\nserver=qa\nremote_tool=large")&&
            strstr(Schemas.pMessages[1].sContent,"input_schema=");
        xllmRequestUnit(&ToolView);
    }else Ok=false;
    xvalue* Loaded=xrtValueObject(),*Row=xrtValueObject();
    char Fingerprint[65];
    Ok=Ok&&MdoExtensionHash(Large,Fingerprint)&&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("schema"),xrtValueString(xrtStrView(Fingerprint)))&&
        xrtValueObjectSetNew(Loaded,XRT_STR_LITERAL("mcp__qa__large"),Row);
    xllm_request Summary;xllmRequestInit(&Summary);
    xllmRequestAddTool(&Summary,"tools","Find","{}",false);
    xllmRequestAddTool(&Summary,"load","Load","{}",false);
    xllmRequestAddTool(&Summary,"mcp__qa__large","QA",Large,false);
    Ok=Ok&&MdoAgentsPrepareToolView(&Summary,&ToolView,0,true,NULL,Loaded)&&ToolView.iToolCount==3;
    xllmRequestUnit(&ToolView);
    Summary.pTools[2].sParametersJson[0]='\t';
    Ok=Ok&&MdoAgentsPrepareToolView(&Summary,&ToolView,0,true,NULL,Loaded)&&ToolView.iToolCount==2;
    xllmRequestUnit(&ToolView);xllmRequestUnit(&Summary);xrtValueRelease(Loaded);
    xrtFree(Report);xllmRequestUnit(&Schemas);
    printf("history=%d reduced=%u\n",Ok,Reduced);
    xllmRequestUnit(&View);xllmRequestUnit(&Ledger);
    printf("probe_done=1\n");
}
"""

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host",type=Path,default=ROOT/".build/host/xs.exe")
    host=parser.parse_args().host.resolve()
    (ROOT/".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".build",prefix="token-history-") as raw:
        base=Path(raw)
        site=base/"site"
        write_site(site)
        (site/"probe.c").write_text(PROBE,encoding="utf-8")
        text=run_probe(host,site,base/"home")
        assert "history=1" in text and "probe_done=1" in text,text
        print(next(line for line in text.splitlines() if line.startswith("history_results ")))
        print("Token history: PASS")

if __name__=="__main__":
    main()

"""Check the immutable session prefix across old pressure thresholds and a restart."""
import argparse
import tempfile
from pathlib import Path
from test_session_runtime import ROOT, PROBE_SOURCE, run_probe, write_site

PROBE = PROBE_SOURCE.split('typedef struct Probe')[0] + r"""
#define REQUIRE(X) do { if(!(X)){printf("history_failure=%d %s\n",__LINE__,Error.sMessage);goto done;} } while (0)

static bool Prefix(const xllm_request* Old,const xllm_request* New)
{
    if (Old->iMessageCount>New->iMessageCount) return false;
    for (size_t i=0;i<Old->iMessageCount;i++) {
        const xllm_message* A=&Old->pMessages[i],*B=&New->pMessages[i];
        if (A->eRole!=B->eRole || A->iToolCallCount!=B->iToolCallCount ||
            strcmp(A->sContent?A->sContent:"",B->sContent?B->sContent:"") ||
            strcmp(A->sToolCallId?A->sToolCallId:"",B->sToolCallId?B->sToolCallId:"")) return false;
        for(size_t j=0;j<A->iToolCallCount;j++) {
            const xllm_tool_call* X=&A->pToolCalls[j],*Y=&B->pToolCalls[j];
            if (strcmp(X->sId,Y->sId)||strcmp(X->sName,Y->sName)||strcmp(X->sArgumentsJson,Y->sArgumentsJson))
                return false;
        }
    }
    return true;
}

static bool Run(void)
{
    xllm_session_config Config;
    xllm_session_stats Stats={0};
    xllm_error Error={0};
    xllm_session* Session=NULL;
    xllm_request Last,Current,View;
    xllmRequestInit(&Last);xllmRequestInit(&Current);xllmRequestInit(&View);
    xllmSessionConfigInit(&Config);
    Config.uContextWindowTokens=180000;
    Config.uMaxOutputTokens=4096;
    Config.fCompactTrigger=0.95;
    Session=xllmSessionCreate(&Config,&Error);
    bool Ok=false,Restarted=false;
    size_t Bodies=0,Bytes=0;
    REQUIRE(Session && xllmSessionSetSystemPrompt(Session,"keep this pinned",&Error));
    uint64 Turn=xllmSessionBeginTurn(Session);
    REQUIRE(Turn && xllmSessionAddText(Session,Turn,XLLM_ROLE_USER,"inspect all batches",0));
    REQUIRE(xllmSessionGetStats(Session,&Stats));
    uint64 Generation=Stats.uWindowGeneration;
    for (unsigned i=0;i<160;i++) {
        xllm_response Reply={0};xllm_tool_call Calls[2]={{0}};
        char Id[2][32],Body[2][4097];
        for (unsigned j=0;j<2;j++) {
            snprintf(Id[j],sizeof(Id[j]),"call-%u-%u",i,j);
            Calls[j].sId=Id[j];Calls[j].sName=j?"exec":"read";
            Calls[j].sArgumentsJson=j?"{\"command\":\"check\"}":"{\"path\":\"doc\"}";
            memset(Body[j],'a'+(i+j)%26,4096);
            snprintf(Body[j]+4064,33,"end-of-report-%u-%u",i,j);
        }
        Reply.eFinish=XLLM_FINISH_TOOL_CALLS;Reply.pToolCalls=Calls;Reply.iToolCallCount=2;
        REQUIRE(xllmSessionBeginModelCall(Session,&Error) && xllmSessionAddAssistantResponse(Session,Turn,&Reply));
        for (unsigned j=0;j<2;j++) {
            REQUIRE(xllmSessionAddToolResult(Session,Turn,Id[j],Body[j],NULL));
            ++Bodies;Bytes+=strlen(Body[j]);
        }
        REQUIRE(xllmSessionBuildRequest(Session,&Current,&Error));
        REQUIRE(xllmSessionBuildRequestView(Session,&View,&Error));
        REQUIRE(Current.iMessageCount==View.iMessageCount && Current.iMessageCount>=3 &&
            View.iStableMessages==View.iMessageCount && Prefix(&Current,&View) && Prefix(&Last,&Current));
        if (i) REQUIRE(Current.iMessageCount==Last.iMessageCount+3);
        for (unsigned j=0;j<2;j++) {
            const xllm_message* M=&Current.pMessages[Current.iMessageCount-2+j];
            REQUIRE(M->eRole==XLLM_ROLE_TOOL && !strcmp(M->sToolCallId,Id[j]) && !strcmp(M->sContent,Body[j]));
        }
        REQUIRE(xllmSessionGetStats(Session,&Stats) && Stats.uWindowGeneration==Generation &&
            Stats.uCompactionCount==0 && Stats.uDemandTokens==Stats.uActiveTokens && !Stats.bCacheReadReported);
        xllmRequestUnit(&View);xllmRequestInit(&View);
        xllmRequestUnit(&Last);Last=Current;xllmRequestInit(&Current);
        if (!Restarted && Stats.uDemandTokens*4>=Stats.uInputBudgetTokens*3) {
            REQUIRE(xllmSessionSave(Session,"prefix-checkpoint.json",&Error));
            xllmSessionDestroy(Session);
            Session=xllmSessionLoad("prefix-checkpoint.json",&Error);
            REQUIRE(Session && xllmSessionBuildRequest(Session,&Current,&Error));
            REQUIRE(Last.iMessageCount==Current.iMessageCount && Prefix(&Last,&Current));
            xllmRequestUnit(&Current);xllmRequestInit(&Current);
            Restarted=true;
        } else if (Restarted && Stats.uDemandTokens*5>=Stats.uInputBudgetTokens*4) break;
    }
    REQUIRE(Restarted && Bytes>98304u && Stats.uDemandTokens*5>=Stats.uInputBudgetTokens*4 &&
        Stats.uDemandTokens<Stats.uCompactThresholdTokens);
    printf("history_results bodies=%zu bytes=%zu demand=%llu budget=%llu restart=1 rewrites=0\n",Bodies,Bytes,
        (unsigned long long)Stats.uDemandTokens,(unsigned long long)Stats.uInputBudgetTokens);
    Ok=true;
done:
    xllmRequestUnit(&Last);xllmRequestUnit(&Current);xllmRequestUnit(&View);
    xllmSessionDestroy(Session);
    return Ok;
}

void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    printf("history=%d\nprobe_done=1\n",Run());fflush(stdout);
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

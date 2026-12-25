"""Exercise the managed tool loop through serialized Chat Completions calls."""
from __future__ import annotations

import json
from pathlib import Path

from test_agent_runtime import PROBE_SOURCE, run_probe, write_site


PROBE = PROBE_SOURCE.split("static const char sSkillV1")[0] + r'''
static unsigned Calls,Failures;
#define CHECK(X) do { if(!(X)) {++Failures;printf("failed %u: %s\n",__LINE__,#X);fflush(stdout);} } while(0)
typedef struct Action { cstr Name, Args; } Action;
static const Action Script[]={SCRIPT_ACTIONS};
#define COUNT (sizeof(Script)/sizeof(Script[0]))
static char* Results[COUNT];
MDO_TEST_PEER(ToolScript)
static xllm_result ToolScript(void* Data,const xllm_request* Q,const xllm_stream_callbacks* Callbacks,
                              xllm_response** Out,xllm_error* Error)
{
    (void)Data;(void)Callbacks;(void)Error;
    size_t n=Calls++, seen=0;
    for (size_t i=0;i<Q->iMessageCount;++i) {
        const xllm_message* M=&Q->pMessages[i];
        if (M->eRole!=XLLM_ROLE_TOOL) continue;
        if (seen>=COUNT || !i || !M->sContent) return XLLM_RESULT_ERROR;
        char id[32];snprintf(id,sizeof(id),"script-%zu",seen);
        const xllm_message* A=&Q->pMessages[i-1];
        CHECK(A->eRole==XLLM_ROLE_ASSISTANT && A->iToolCallCount==1 &&
              !strcmp(A->pToolCalls[0].sId,id) && !strcmp(A->pToolCalls[0].sName,Script[seen].Name) &&
              !strcmp(A->pToolCalls[0].sArgumentsJson,Script[seen].Args));
        CHECK(M->sToolCallId && !strcmp(M->sToolCallId,id));
        if (Results[seen]) CHECK(!strcmp(Results[seen],M->sContent));
        else {
            Results[seen]=xrtStrDup(M->sContent);
            char name[64];snprintf(name,sizeof(name),"wire-%zu.txt",seen);
            CHECK(MdoHomeAtomicWrite(name,M->sContent,strlen(M->sContent),false));
        }
        ++seen;
    }
    CHECK(seen==(n>COUNT?COUNT:n));
    BEFORE_REPLY
    bool Tool=n<COUNT;
    xllm_response* R=calloc(1,sizeof(*R));if(!R)return XLLM_RESULT_ERROR;
    R->sContent=strdup(Tool?"":"done");R->sModel=strdup("fixture");R->uHttpStatus=200;
    R->sFinishReason=strdup(Tool?"tool_calls":"stop");R->eFinish=Tool?XLLM_FINISH_TOOL_CALLS:XLLM_FINISH_STOP;
    if(Tool){
        char id[32];snprintf(id,sizeof(id),"script-%zu",n);
        R->iToolCallCount=1;R->pToolCalls=calloc(1,sizeof(*R->pToolCalls));
        R->pToolCalls[0].sId=strdup(id);R->pToolCalls[0].sName=strdup(Script[n].Name);
        R->pToolCalls[0].sArgumentsJson=strdup(Script[n].Args);
    }
    *Out=R;return XLLM_RESULT_OK;
}

void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    char Why[512]={0};xwork_error E={0};xwork_runtime_config RC;
    CHECK(MdoHomeInit() && MdoExtensionsInit() && MdoExtensionsSeedBuiltins(Why) &&
          MdoProjectLifecycleInit() && MdoConfigInit() && MdoModelManagerInit() && MdoSkillManagerInit());
    xworkRuntimeConfigInit(&RC);
    xwork_runtime* Runtime=xworkRuntimeCreate(&RC,&E);
    CHECK(Runtime && MdoMemoryManagerInit(Runtime) && MdoModuleManagerInit(Runtime));
    for (unsigned pass=0;!Failures && pass<2;++pass) {
        MdoAgentSessionOptions O;MdoAgentSessionOptionsInit(&O);
        O.WorkspaceRoot=".";O.ProjectId="default";O.ProductSessionId="script";
        O.SessionPath="sessions/default/script/snapshot.json";
        O.JournalPath="sessions/default/script/journal.jsonl";
        O.ArtifactDirectory="sessions/default/script/artifacts";
        O.PermissionProfile="full-access";O.OnAcquireModel=AcquireToolScript;O.Recover=pass!=0;
        MdoAgentSession* S=MdoAgentSessionCreateWithRuntime(Runtime,&O,&E);
        CHECK(S!=NULL);if(!S)break;
        MdoAgentRunOptions Options;MdoAgentRunOptionsInit(&Options);
        Options.Prompt=pass?"Verify the previous results":"Run the tool script";
        MdoAgentRun* Run=MdoAgentRunCreate(S,&Options,&E);
        xwork_run_result Result={0};
        CHECK(Run&&MdoAgentRunStart(Run,&E)&&
              MdoAgentRunWait(Run,MdoDeadlineAfterUs(12000000),&Result,&E)==XWORK_RESULT_OK);
        CHECK(Calls==COUNT+1+pass);
        if(!Failures)CHECK(MdoAgentSessionCheckpoint(S,&E));
        xworkRunResultUnit(&Result);MdoAgentRunDestroy(Run);MdoAgentSessionRelease(S);
    }
    if(Failures)printf("error=%s %s\n",E.sMessage,Why);
    for(size_t i=0;i<COUNT;++i)xrtFree(Results[i]);
    MdoModuleManagerUnit();MdoMemoryManagerUnit();MdoSkillManagerUnit();
    MdoModelManagerUnit();MdoConfigUnit();MdoProjectLifecycleUnit();MdoHomeUnit();xworkRuntimeRelease(Runtime);
    printf("script_failures=%u\nprobe_done=1\n",Failures);fflush(stdout);
}
'''


def execute(host: Path, base: Path, actions, before_reply=""):
    site, home = base/"site", base/"home"
    write_site(site)
    script = ",\n".join("{" + json.dumps(name) + "," + json.dumps(json.dumps(args, separators=(",", ":"))) + "}"
                         for name, args in actions)
    source = PROBE.replace("SCRIPT_ACTIONS", script).replace("BEFORE_REPLY", before_reply)
    (site/"probe.c").write_text(source, encoding="utf-8")
    output = run_probe(host, site, home)
    assert "script_failures=0" in output and "probe_done=1" in output, output[-2000:]
    return [(home/f"wire-{i}.txt").read_text(encoding="utf-8") for i in range(len(actions))]

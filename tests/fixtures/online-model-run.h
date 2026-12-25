/* Exercise the real model route and its owner. The peer is loopback only. */
#include <stdio.h>
#include <string.h>
#include <xsbase.h>
#define ServiceInit FixtureProductServiceInit
#define ServiceUnit FixtureProductServiceUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit

typedef struct OnlineObservation {
    unsigned Retries, Deltas, Waits;
    bool Stop;
} OnlineObservation;

static bool OnlineObserve(void* Data,const xwork_event* Event)
{
    OnlineObservation* O=Data;
    if(Event->eKind==MDO_AGENT_EVENT_MODEL_RETRY && Event->tDiagnostics.uRetryAfterMs){
        if(O->Stop)return false;
        if(Event->sFinishReason && !strcmp(Event->sFinishReason,"waiting_account"))++O->Waits;
        ++O->Retries;
    }
    if(Event->eKind==XWORK_EVENT_MODEL_TEXT_DELTA)++O->Deltas;
    return true;
}

static MdoAgentSession* OnlineSession(void)
{
    xwork_error E={0};
    MdoAgentSessionOptions Opt;MdoAgentSessionOptionsInit(&Opt);
    Opt.WorkspaceRoot=".";Opt.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    Opt.ModelId="mdo-online.ornith-1.5-35b";Opt.MaxOutputTokens=128;
    Opt.PermissionProfile="read-only";Opt.ReasoningEffort="none";
    MdoAgentSession* S=MdoAgentSessionCreateWithRuntime(MdoBootstrapRuntime(),&Opt,&E);
    if(!S)printf("client_failed=%s\n",E.sMessage);
    return S;
}

static int OnlineRun(MdoAgentSession* S,cstr Name,xcancel* Cancel,uint64 Deadline,
                     OnlineObservation* O,unsigned* Calls,xllm_error* Error)
{
    xwork_error E={0};
    MdoAgentRunOptions Opt;MdoAgentRunOptionsInit(&Opt);
    Opt.Prompt=Name;Opt.OnEvent=OnlineObserve;Opt.EventUserData=O;
    Opt.Cancel=Cancel;Opt.Deadline=Deadline;
    MdoAgentRun* Run=S?MdoAgentRunCreate(S,&Opt,&E):NULL;
    xwork_run_result R={0};
    int Result=Run && MdoAgentRunStart(Run,&E)?
        MdoAgentRunWait(Run,MdoDeadlineAfterUs(12000000u),&R,&E):XWORK_RESULT_ERROR;
    *Error=E.tModelError;*Calls=(unsigned)R.uModelCalls;
    if(R.uToolCalls || (Result==XWORK_RESULT_OK && (!R.sFinalText || !strstr(R.sFinalText,"completed"))))
        printf("bad_result=1\n");
    xworkRunResultUnit(&R);
    MdoAgentRunDestroy(Run);
    return Result;
}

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
#ifdef MDO_STREAM_FIXTURE
    MdoModelFailureInfo Failure;
    unsigned Restarts;
#endif
} OnlineObservation;

static bool OnlineObserve(void* Data,const xwork_event* Event)
{
    OnlineObservation* O=Data;
#ifdef MDO_STREAM_FIXTURE
    if(Event->eKind==XWORK_EVENT_MODEL_START && Event->sText && !strcmp(Event->sText,"stream_restart"))++O->Restarts;
    if(Event->eKind==XWORK_EVENT_ERROR || (Event->eKind==MDO_AGENT_EVENT_MODEL_RETRY && Event->tDiagnostics.uRetryAfterMs)){
        MdoSessionEventBridge B={0};
        strcpy(B.ProjectId,"project-test");strcpy(B.SessionId,"0123456789abcdef0123456789abcdef");
        size_t Size=0;
        char* Json=MdoEventsRecord(&B,1,Event,"fixture",1000,NULL,&Size);
        MdoSessionEventOwned Entry={0};
        if(!Json || !MdoEventsParse(B.ProjectId,B.SessionId,xrtStrViewN(Json,Size),&Entry) ||
           strstr(Json,"expired-fixture-token") || strstr(Json,"unsafe id") || strstr(Json,"hidden-argument"))
            printf("bad_result=1\n");
        O->Failure=Entry.Info.ModelFailure;
        MdoEventsOwnedUnit(&Entry);xrtFree(Json);
    }
#endif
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
#ifdef MDO_RECONNECT_FIXTURE
    Opt.WorkspaceRoot=getenv("MDO_RECONNECT_ROOT");
#endif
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
#ifdef MDO_STREAM_FIXTURE
    MdoTurnRecovery T={0};
    if(!strcmp(Name,"resumed")) {
        strcpy(T.Id,"t");strcpy(T.Attempt,"a");strcpy(T.State,"running");strcpy(T.Action,"none");strcpy(T.Reason,"none");
        T.StreamRetries=MdoStreamRetryLimit();
        char Buf[1024]={0};
        if(!MdoTurnEncode(&T,Buf))printf("bad_result=1\n");
        xvalue* Saved=xrtJsonParse(xrtStrView(Buf));
        if(!Saved || !MdoTurnDecode(Saved,&T) || T.StreamRetries!=MdoStreamRetryLimit())printf("bad_result=1\n");
        xrtValueRelease(Saved);
        Opt.Turn=&T;
    }
#endif
    MdoAgentRun* Run=S?MdoAgentRunCreate(S,&Opt,&E):NULL;
    xwork_run_result R={0};
    int Result=Run && MdoAgentRunStart(Run,&E)?
        MdoAgentRunWait(Run,MdoDeadlineAfterUs(12000000u),&R,&E):XWORK_RESULT_ERROR;
    *Error=E.tModelError;*Calls=(unsigned)R.uModelCalls;
#ifdef MDO_STREAM_FIXTURE
    T=S->Owner->Turn;
    MdoTurnDecide(&T,Result==XWORK_RESULT_OK?XWORK_RUN_SUCCEEDED:XWORK_RUN_FAILED,&E,false,true,true,NULL);
    MdoModelFailureInfo* F=&O->Failure;
    printf("draft=%s streams=%u ordinary=%u resets=%u tools=%u reason=%s cause=%s receipt=%s status=%u transport=%d phase=%s error=%s progress=%s last=%llu total=%llu timeout=%llu\n",
        Name,T.StreamRetries,T.Retries,O->Restarts,(unsigned)R.uToolCalls,T.Reason,F->Reason,F->RequestId,
        F->ResponseStatus,F->TransportStatus,F->Phase,F->TransportError,F->Progress,
        (unsigned long long)F->LastProgressMs,(unsigned long long)F->DurationMs,(unsigned long long)F->TimeoutMs);
#endif
    if(R.uToolCalls!=((!strcmp(Name,"tool") || !strcmp(Name,"split-batch"))?1u:0u) ||
       (Result==XWORK_RESULT_OK && (!R.sFinalText || !strstr(R.sFinalText,"completed"))))
        printf("bad_result=1\n");
    xworkRunResultUnit(&R);
    MdoAgentRunDestroy(Run);
    return Result;
}

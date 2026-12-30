"""Production Agent retry, journal and API on an isolated loopback endpoint."""
import shutil
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parents[1]
PROBE = r'''
#define ServiceInit MdoProductServiceInit
#define ServiceUnit MdoProductServiceUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit
typedef struct Seen {
    unsigned Waiting, Connecting, Replayed, Api;
    bool Bad, CancelOnRetry;
    const char* ExpectedKind;
    uint64 Agent, Run;
    xcancel* Cancel;

} Seen;
static bool Collect(void* Data,const xwork_event* Event) {
    Seen* S=Data;
    if(Event->eKind==XWORK_EVENT_AGENT_START) { S->Run=Event->uRunId; S->Agent=Event->uAgentId; }
    if(Event->eKind!=MDO_AGENT_EVENT_MODEL_RETRY)return true;
    S->Bad|=!S->Run || !S->Agent || Event->uAgentId!=S->Agent||Event->uRunId!=S->Run||!Event->uAgentTurn;
    if(Event->tDiagnostics.uRetryAfterMs)++S->Waiting;else ++S->Connecting;
    MdoSessionEventBridge Bridge={0};
    strcpy(Bridge.ProjectId,"default");strcpy(Bridge.SessionId,"0123456789abcdef0123456789abcdef");
    size_t Size=0;char* Json=MdoEventsRecord(&Bridge,1,Event,"fixture",1000,NULL,&Size);
    MdoSessionEventOwned Parsed={0};
    bool Good=Json&&MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    S->Bad|=!Good||strstr(Json?Json:"","private-provider-secret")!=NULL;
    if(Good){
        ++S->Replayed;
        S->Bad|=strcmp(Parsed.Info.ModelRequestId,"fixture-retry") ||
            strcmp(Parsed.Info.ModelWaitKind,"waiting_rate_limit") ||
            Parsed.Info.ModelAttempts!=S->Waiting;
        S->Bad|=Parsed.Info.ModelHttpStatus!=429||
            strcmp(Parsed.Info.ModelErrorKind,S->ExpectedKind?S->ExpectedKind:"rate_limited")||
            strcmp(Parsed.Info.ModelRequestId,Event->sProviderRequestId?Event->sProviderRequestId:"")||
            strcmp(Parsed.Info.ModelWaitKind,Event->sFinishReason?Event->sFinishReason:"")||
            Parsed.Info.ModelRetryAfterMs!=Event->tDiagnostics.uRetryAfterMs||
            Parsed.Info.ModelAttempts!=Event->tDiagnostics.uAttemptCount;
        xvalue* Api=NULL;
        if(MdoApiSessionEventValueLimit(&Parsed.Info,Bridge.ProjectId,Bridge.SessionId,4096,&Api)){
            xstrview Kind={0};xrtValueGetString(xrtValueObjectGet(Api,XRT_STR_LITERAL("kind")),&Kind);
            if(Kind.Size==11&&!memcmp(Kind.Data,"model_retry",11))++S->Api;
        }
        xrtValueRelease(Api);
    }
    MdoEventsOwnedUnit(&Parsed);
    if(Json){
        xvalue* Root=xrtJsonParse(xrtStrViewN(Json,Size));xrtFree(Json);
        xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_retry_after_ms"));
        Json=xrtJsonStringify(Root,false,&Size);
        S->Bad|=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
        MdoEventsOwnedUnit(&Parsed);xrtFree(Json);xrtValueRelease(Root);
    }
    if(S->CancelOnRetry&&S->Cancel)xrtCancelRequest(S->Cancel);
    return true;
}
static bool Pin(xcancel* Cancel,MdoModelOnlineAccess* Out){
    Out->MemberId=1;Out->Cancel=xrtCancelChild(Cancel);return Out->Cancel!=NULL;
}
static bool Access(xcancel* Cancel,uint64 Deadline,MdoModelOnlineAccess* Out){
    (void)Deadline;Out->Token="fixture-only-key";return Pin(Cancel,Out);
}
static void ReleaseAccess(MdoModelOnlineAccess* Out,int Status){(void)Status;xrtCancelDestroy(Out->Cancel);}
static MdoModelLoginState State(void){return MDO_MODEL_LOGIN_READY;}
static bool RunCase(cstr Name,cstr Model,bool Cancel){
    xwork_error E={0};
    MdoAgentSessionOptions Opt;MdoAgentSessionOptionsInit(&Opt);
    Opt.WorkspaceRoot=".";Opt.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    Opt.ModelId=Model;Opt.MaxOutputTokens=128;Opt.PermissionProfile="read-only";Opt.ReasoningEffort="none";
    MdoAgentSession* Session=MdoAgentSessionCreateWithRuntime(MdoBootstrapRuntime(),&Opt,&E);
    if(!Session){printf("session_error=%s\n",E.sMessage);return false;}
    Seen S={.ExpectedKind="upstream_rate_limited",.CancelOnRetry=Cancel,.Cancel=xrtCancelCreate()};
    MdoAgentRunOptions Run;MdoAgentRunOptionsInit(&Run);
    Run.Prompt=Name;Run.Cancel=S.Cancel;Run.OnEvent=Collect;Run.EventUserData=&S;
    Run.Deadline=MdoDeadlineAfterUs(8000000u);
    MdoAgentRun* Active=MdoAgentRunCreate(Session,&Run,&E);
    xwork_run_result R={0};
    int Status=Active&&MdoAgentRunStart(Active,&E)?
        MdoAgentRunWait(Active,MdoDeadlineAfterUs(10000000u),&R,&E):XWORK_RESULT_ERROR;
    bool Ok=!S.Bad&&!Session->Owner->ModelWait&&!R.uToolCalls&&
        (Cancel?Status==XWORK_RESULT_CANCELLED&&R.uModelCalls==1&&S.Waiting==1&&!S.Connecting:
        Status==XWORK_RESULT_OK&&R.uModelCalls==3&&R.uModelRetries==2&&S.Waiting==2&&
        S.Connecting==2&&R.sFinalText&&!strcmp(R.sFinalText,"OK"))&&
        S.Api==S.Waiting+S.Connecting&&S.Replayed==S.Api;
    printf("http_%s=%d waiting=%u connecting=%u replay=%u api=%u bad=%u status=%d kind=%s\n",
        Name,Ok,S.Waiting,S.Connecting,S.Replayed,S.Api,S.Bad,Status,MdoModelErrorKind(&E.tModelError));
    xworkRunResultUnit(&R);MdoAgentRunDestroy(Active);MdoAgentSessionRelease(Session);xrtCancelDestroy(S.Cancel);
    return Ok;
}
void ServiceInit(XS_HostInfo* Host){
    if(!MdoBootstrapInit(Host)){printf("init_failed=1\nprobe_done=1\n");return;}
    /* A child wait cannot replace its parent's active wait. */
    MdoAgentOwner Owner={0};Owner.InstanceLock=xrtMutexCreate();Owner.ModelWait="waiting_account";
    xwork_event Child={0};Child.eKind=XWORK_EVENT_RECOVERY_WAIT;Child.uAgentDepth=1;
    Child.uHttpStatus=429;Child.tDiagnostics.uRetryAfterMs=30;
    bool Independent=MdoAgentsForwardEvent(&Owner,NULL,NULL,&Child)&&Owner.ModelWait&&!strcmp(Owner.ModelWait,"waiting_account");
    MdoAgentInstance One={0},Two={0};
    Owner.Instances=&One;One.Next=&Two;One.ModelAgentId=11;Two.ModelAgentId=12;
    One.RetryStreak=1;One.StreamRetries=2;
    MdoAgentModelLease Parent={.Owner=&Owner,.Root=true},A={.Owner=&Owner,.Instance=&One},B={.Owner=&Owner,.Instance=&Two};
    MdoTurnRecovery* T=&Owner.Turn;
    strcpy(T->Id,"t");strcpy(T->Attempt,"a");strcpy(T->State,"running");strcpy(T->Action,"none");strcpy(T->Reason,"none");
    T->Retries=4;T->RetryBase=4;T->Automatic=T->Resumes=2;T->AutomaticBase=2;
    T->StreamRetries=T->ChildStreams=2;
    bool Budgets=MdoAgentsCanRetry(&Parent,1) && !MdoAgentsCanRetry(&A,1) && MdoAgentsCanRetry(&B,1) &&
        !MdoAgentsCanRetry(&B,0) && MdoAgentsStreamUsed(&A)==2 && !MdoAgentsStreamUsed(&B) && !MdoAgentsStreamUsed(&Parent);
    ++T->Retries; ++T->StreamRetries;
    Child.eKind=XWORK_EVENT_MODEL_DONE;Child.bSuccess=true;Child.uAgentId=11;
    Budgets=Budgets && MdoAgentsForwardEvent(&Owner,NULL,NULL,&Child) && MdoAgentsCanRetry(&A,1) &&
        !MdoAgentsCanRetry(&Parent,1) && !MdoAgentsStreamUsed(&A) && MdoAgentsStreamUsed(&Parent)==1;
    char Buf[1024];MdoTurnRecovery Copy={0};
    xvalue* V=MdoTurnPortable(T,Buf)?xrtJsonParse(xrtStrView(Buf)):NULL;
    Budgets=Budgets && V && MdoTurnDecode(V,&Copy) && !MdoTurnCanRetry(&Copy,1) &&
        MdoTurnCanRetry(&Copy,2) && Copy.ChildStreams==2 && MdoTurnStreamStreak(&Copy)==1 && Copy.Retries==5 && Copy.Automatic==2;
    xrtValueObjectSetNew(V,XRT_STR_LITERAL("stream_base"),xrtValueUInt(2));
    Budgets=Budgets && !MdoTurnDecode(V,&Copy);
    xrtValueObjectRemove(V,XRT_STR_LITERAL("stream_base"));
    xrtValueObjectSetNew(V,XRT_STR_LITERAL("child_streams"),xrtValueUInt(4));
    Budgets=Budgets && !MdoTurnDecode(V,&Copy);
    xrtValueObjectRemove(V,XRT_STR_LITERAL("child_streams"));
    xrtValueObjectRemove(V,XRT_STR_LITERAL("retry_base"));
    xrtValueObjectRemove(V,XRT_STR_LITERAL("automatic_base"));
    Budgets=Budgets && MdoTurnDecode(V,&Copy) && MdoTurnRetryStreak(&Copy)==7;
    xrtValueRelease(V);
    Child.uAgentDepth=0;Child.bSuccess=false;
    Budgets=Budgets && MdoAgentsForwardEvent(&Owner,NULL,NULL,&Child) && !MdoAgentsCanRetry(&Parent,1);
    Child.bSuccess=true;
    Budgets=Budgets && MdoAgentsForwardEvent(&Owner,NULL,NULL,&Child) && MdoAgentsCanRetry(&Parent,1)
        && T->Retries==5 && T->Automatic==2 && !MdoTurnCanRetry(T,0)
        && T->StreamRetries==3 && !MdoAgentsStreamUsed(&Parent);
    V=MdoTurnPortable(T,Buf)?xrtJsonParse(xrtStrView(Buf)):NULL;
    Budgets=Budgets && V && MdoTurnDecode(V,&Copy) && Copy.StreamRetries==3 && !MdoTurnStreamStreak(&Copy);
    xrtValueRelease(V);
    printf("durable_budgets=%d\n",Budgets);
    xrtMutexDestroy(Owner.InstanceLock);
    printf("isolation=%d\n",Independent);
    MdoSessionEventBridge Bridge={0};strcpy(Bridge.ProjectId,"default");strcpy(Bridge.SessionId,"0123456789abcdef0123456789abcdef");
    xwork_event Plain={0};Plain.eKind=XWORK_EVENT_MODEL_START;size_t Size=0;
    char* Json=MdoEventsRecord(&Bridge,1,&Plain,"fixture",1000,NULL,&Size);
    xvalue* Root=xrtJsonParse(xrtStrViewN(Json,Size));xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(8));
    Json=xrtJsonStringify(Root,false,&Size);MdoSessionEventOwned Parsed={0};
    printf("reject_schema8=%u\n",!MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed));
    MdoEventsOwnedUnit(&Parsed);xrtFree(Json);xrtValueRelease(Root);
    Plain.eKind=XWORK_EVENT_MODEL_DONE;Plain.sProviderRequestId="timing-request";Plain.sFinishReason="stop";
    Plain.tUsage.uReported=XLLM_USAGE_INPUT|XLLM_USAGE_CACHE_READ;Plain.tUsage.uInputTokens=100u; Plain.tUsage.uCachedInputTokens=67u;
    Plain.tDiagnostics.uTimeToFirstByteMs=123;Plain.tDiagnostics.uFirstTokenMs=456;Plain.tDiagnostics.uTotalDurationMs=789;
    Json=MdoEventsRecord(&Bridge,2,&Plain,"fixture",1000,NULL,&Size);
    bool TimingOk=Json&&MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    xvalue* ApiTiming=NULL;
    TimingOk=TimingOk&&Parsed.Info.ModelFirstByteMs==123&&Parsed.Info.ModelFirstTokenMs==456&&Parsed.Info.ModelRequestDurationMs==789&&
        MdoApiSessionEventValueLimit(&Parsed.Info,Bridge.ProjectId,Bridge.SessionId,4096,&ApiTiming)&&
        xrtValueObjectGet(ApiTiming,XRT_STR_LITERAL("model_timing"));
    uint64 Read=0,NonCached=0;
    const xvalue* Usage=xrtValueObjectGet(ApiTiming,XRT_STR_LITERAL("model_usage"));
    TimingOk=TimingOk&&Usage&&MdoEventsValueUInt(Usage,"cached_input_tokens",&Read)&&Read==67u&&
        MdoEventsValueUInt(Usage,"non_cached_input_tokens",&NonCached)&&NonCached==33u;
    xrtValueRelease(ApiTiming); MdoEventsOwnedUnit(&Parsed);
    Root=xrtJsonParse(xrtStrViewN(Json,Size));xrtFree(Json);
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_usage"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_timing"));
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(9));
    Json=xrtJsonStringify(Root,false,&Size);
    TimingOk=TimingOk&&!MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    MdoEventsOwnedUnit(&Parsed);xrtFree(Json);xrtValueRelease(Root);
    printf("timing_and_schema=%d\n",TimingOk);
    RunCase("configured","retry-fixture",false);
    RunCase("cancel","retry-fixture",true);
    MdoModelOnlineAuthority Authority={getenv("MDO_RETRY_TEST_ORIGIN"),Access,ReleaseAccess,State,Pin};
    MdoModelManagerSetOnlineAuthority(&Authority);
    xvalue* Catalog=xrtJsonParse(xrtStrView("{\"version\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"models\":[{\"id\":\"retry-online\",\"title\":\"Fixture\",\"available\":true,\"member_only\":true,\"free\":false,\"vision\":false,\"output_limit_field\":\"max_tokens\",\"tool_calling\":true,\"context_window\":240128,\"max_output\":16384,\"reasoning_efforts\":\"none\",\"default_protocol\":\"chat\",\"protocols\":[\"chat\"]}]}"));
    MdoModelManagerSetOnlineCatalog(Catalog);xrtValueRelease(Catalog);
    RunCase("online","mdo-online.retry-online",false);
    printf("probe_done=1\n");fflush(stdout);
}
'''


class Model(BaseHTTPRequestHandler):
    calls = {}
    def log_message(self, *_): pass
    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        name=body['messages'][-1]['content']
        self.calls[name]=self.calls.get(name,0)+1
        if self.calls[name]<3:
            data=json.dumps({'error':{'code':'rate_limit_exceeded','message':'private-provider-secret'}}).encode()
            status,media=429,'application/json'
        else:
            chunks=[{'id':'progress-fixture','model':'ornith-1.5-35b','choices':[{'index':0,'delta':{'content':'OK'},'finish_reason':None}]},
                {'id':'progress-fixture','choices':[{'index':0,'delta':{},'finish_reason':'stop'}],'usage':{'prompt_tokens':3,'completion_tokens':1,'total_tokens':4}}]
            data=(''.join('data: '+json.dumps(x)+'\n\n' for x in chunks)+'data: [DONE]\n\n').encode()
            status,media=200,'text/event-stream'
        self.send_response(status);self.send_header('Content-Type',media)
        self.send_header('X-Request-Id','fixture-retry')
        self.send_header('Content-Length',str(len(data)));self.send_header('Connection','close')
        self.end_headers();self.wfile.write(data);self.close_connection=True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, default=ROOT / '.build/host/xs.exe')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='model-retry-progress-', dir=ROOT / '.build') as raw:
        base = Path(raw)
        site=base/'site';shutil.copytree(ROOT/'app',site)
        probe=site/'generated/model_retry_progress_test.c';config=site/'xs.model-retry-progress-test.json'

        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0)); port = sock.getsockname()[1]
        probe.write_text(PROBE, encoding='utf-8')
        config.write_text(json.dumps({'services': [{'enabled': True, 'class': 'http',
            'ip': '127.0.0.1', 'port': port, 'name': 'retry-progress',
            'host_default': {'enabled': True, 'name': 'mdo', 'path': 'web',
                'devlang': 'c', 'devfile': 'generated/model_retry_progress_test.c'}}]}))
        proc = None
        Model.calls={};server=ThreadingHTTPServer(('127.0.0.1',0),Model)
        worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
        origin=f'http://127.0.0.1:{server.server_port}'
        from model_fixture import model_catalog
        catalog=model_catalog('retry-fixture',origin+'/v1/chat/completions')
        catalog['providers'][0]['credential']={'secret_ref':'env:MDO_ORNITH_API_KEY'}
        home=base/'home';(home/'config').mkdir(parents=True)
        (home/'config/models.json').write_text(json.dumps({'schema_version':1,'patch':catalog}),encoding='utf-8')
        try:
            log = base / 'runtime.log'
            with log.open('wb') as output:
                proc = subprocess.Popen([str(args.host.resolve()), str(config)], cwd=site,
                    stdout=output, stderr=output, env={**os.environ, 'MDO_HOME': str(base / 'home'),
                        'MDO_ORNITH_API_KEY':'fixture-only-key','MDO_RETRY_TEST_ORIGIN':origin,
                        'MDO_ORNITH_CHAT_COMPLETIONS_URL':origin+'/v1/chat/completions'},
                    creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
                import time
                until = time.monotonic() + 35
                while time.monotonic() < until and proc.poll() is None:
                    if 'probe_done=1' in log.read_text(errors='replace'): break
                    time.sleep(.1)
            text = log.read_text(errors='replace')
            for expected in ['isolation=1','durable_budgets=1','reject_schema8=1','timing_and_schema=1','probe_done=1',
                             'http_cancel=1 waiting=1 connecting=0 replay=1 api=1 bad=0',
                             'http_configured=1 waiting=2 connecting=2 replay=4 api=4 bad=0',
                             'http_online=1 waiting=2 connecting=2 replay=4 api=4 bad=0']:
                assert expected in text, text[-2400:]
            assert Model.calls=={'configured':3,'online':3,'cancel':1},Model.calls
            print('PASS configured and online retry waits, cancellation, child isolation, journal replay, timing and old schema rejection')
        finally:
            if proc and proc.poll() is None:
                if os.name == 'nt': subprocess.run(['taskkill', '/PID', str(proc.pid), '/T', '/F'], capture_output=True)
                else: proc.terminate()
                proc.wait(timeout=8)
            server.shutdown();server.server_close();worker.join(timeout=3)
            probe.unlink(missing_ok=True); config.unlink(missing_ok=True)


if __name__ == '__main__':
    import sys
    sys.path.insert(0, str(ROOT))
    main()

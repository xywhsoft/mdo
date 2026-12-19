"""Native retry -> Agent sink -> journal -> API contract, in the project itself.

Uses the existing xs host and a bounded fake model attempt. No app copy,
external model, account, SDK change, or mutation of the normal app config.
"""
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
#define MDO_MODEL_RETRY_BASE_MS 20u
#define MDO_MODEL_RETRY_MAX_MS 80u
#define ServiceInit MdoProductServiceInit
#include "generated/mdo_unity.c"
#undef ServiceInit
typedef struct Seen {
    unsigned Waiting, Connecting, Replayed, Api, Attempts, Hooks;
    bool Bad, CancelOnRetry;
    const char* ExpectedKind;
    uint64 Agent, Run;
    xcancel* Cancel;
    xllm_response Response;
} Seen;
static bool Collect(void* Data,const xwork_event* Event) {
    Seen* S=Data;
    if(Event->eKind!=MDO_AGENT_EVENT_MODEL_RETRY)return true;
    S->Bad|=Event->uAgentId!=S->Agent||Event->uRunId!=S->Run||Event->uAgentTurn!=7;
    if(Event->tDiagnostics.uRetryAfterMs)++S->Waiting;else ++S->Connecting;
    MdoSessionEventBridge Bridge={0};
    strcpy(Bridge.ProjectId,"default");strcpy(Bridge.SessionId,"0123456789abcdef0123456789abcdef");
    size_t Size=0;char* Json=MdoEventsRecord(&Bridge,1,Event,"fixture",1000,NULL,&Size);
    MdoSessionEventOwned Parsed={0};
    bool Good=Json&&MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    S->Bad|=!Good||strstr(Json?Json:"","private-provider-secret")!=NULL;
    if(Good){
        ++S->Replayed;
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
static bool RetryHook(xllm_client* C,const xllm_diagnostics* D,uint32 Next,void* Data){
    (void)C;Seen* S=Data;++S->Hooks;return Next==D->uAttemptCount+1;
}
static xllm_result Attempt(void* Data,xllm_client** Client,const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks,xllm_response** Response,xllm_error* Error){
    (void)Client;(void)Request;(void)Callbacks;Seen* S=Data;++S->Attempts;xllmErrorInit(Error);
    if(S->Attempts<3){Error->eCode=XLLM_ERROR_RATE_LIMIT;Error->iHttpStatus=429;
        strcpy(Error->sMessage,"private-provider-secret");strcpy(Error->sRequestId,"fixture-retry");
        return XLLM_RESULT_ERROR;}
    S->Response.sContent="OK";*Response=&S->Response;return XLLM_RESULT_OK;
}
static xllm_result Refusal(void* Data,xllm_client** Client,const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks,xllm_response** Response,xllm_error* Error){
    (void)Client;(void)Request;(void)Response;
    if(Data){
        xllm_event Event={0};Event.eKind=XLLM_EVENT_TEXT_DELTA;
        Callbacks->OnEvent(Callbacks->pUserData,&Event);
    }
    xllmErrorInit(Error);Error->eCode=XLLM_ERROR_UPSTREAM;Error->iHttpStatus=502;
    strcpy(Error->sProviderCode,"upstream_configuration_error");
    return XLLM_RESULT_ERROR;
}
static bool Access(xcancel* Cancel,uint64 Deadline,MdoModelOnlineAccess* Out){
    (void)Deadline;Out->Token="fixture-only-key";Out->Cancel=Cancel;return true;
}
static void ReleaseAccess(MdoModelOnlineAccess* Out,int Status){(void)Out;(void)Status;}
void ServiceInit(XS_HostInfo* Host){
    (void)Host;MdoAgentOwner Owner={0};Owner.RouteLock=xrtMutexCreate();Owner.InstanceLock=xrtMutexCreate();
    Seen S={0};S.Agent=11;S.Run=21;Owner.ExternalEvent=Collect;Owner.ExternalEventData=&S;
    xwork_event Start={0};Start.eKind=XWORK_EVENT_MODEL_START;Start.uAgentId=11;
    Start.uRunId=21;Start.uAgentTurn=7;
    MdoAgentsProgressOwnerEvent(&Owner,&Start);
    MdoAgentRouteRecovery Recovery={.Owner=&Owner,.TrackWait=true};
    MdoAgentsProgressSnapshot(&Owner,&Recovery.Progress);
    MdoModelRetryObserver Observer={MdoAgentsRetryProgress,&Recovery};
    xllm_request Request;xllmRequestInit(&Request);xllm_error Error;xllm_response* Response=NULL;
    xllm_hooks Hooks={0};Hooks.pOnRetry=RetryHook;Hooks.pUserData=&S;Request.pHooks=&Hooks;
    xllm_result Result=MdoModelsComplete(NULL,&Request,NULL,&Response,&Error,true,Attempt,&S,&Observer,NULL,0);
    printf("recovery=%u attempts=%u waiting=%u connecting=%u replay=%u api=%u hooks=%u bad=%u\n",
        Result==XLLM_RESULT_OK,S.Attempts,S.Waiting,S.Connecting,S.Replayed,S.Api,S.Hooks,S.Bad);
    bool Rejected=false;
    MdoModelRetryObserver Guard={.DeferRejected=true,.RejectedWithoutDelivery=&Rejected};
    xllm_stream_callbacks Stream={0};
    Result=MdoModelsComplete(NULL,&Request,&Stream,&Response,&Error,true,Refusal,NULL,&Guard,NULL,0);
    bool Eligible=Rejected && Result==XLLM_RESULT_ERROR;
    Result=MdoModelsComplete(NULL,&Request,&Stream,&Response,&Error,true,Refusal,&S,&Guard,NULL,0);
    printf("delivery_fence=%u\n",Eligible&&!Rejected&&Result==XLLM_RESULT_ERROR);
    /* A second run's sink must never receive the first run's status. */
    MdoAgentSession Session={0};Session.Owner=&Owner;
    Seen Other={0};Other.Agent=12;Other.Run=22;
    MdoAgentRun Run={0};Run.Session=&Session;Run.ExternalEvent=Collect;Run.ExternalEventData=&Other;
    Start.uAgentId=12;Start.uRunId=22;MdoAgentsProgressRunEvent(&Run,&Start);
    MdoAgentRouteRecovery Child={.Owner=&Owner};
    MdoAgentsProgressSnapshot(&Owner,&Child.Progress);
    xllmErrorInit(&Error);Error.eCode=XLLM_ERROR_RATE_LIMIT;Error.iHttpStatus=429;
    MdoAgentsRetryProgress(&Child,&Error,NULL,2,20);
    printf("isolation=%u\n",Other.Waiting==1&&!Other.Bad&&S.Waiting==2&&!Owner.ModelWait);
    Start.eKind=XWORK_EVENT_MODEL_DONE;MdoAgentsProgressRunEvent(&Run,&Start);
    MdoAgentsProgressSnapshot(&Owner,&Child.Progress);
    printf("nested_restore=%u\n",Child.Progress.Identity.uAgentId==11);
    /* Stop during the waiting notice must not announce or run a next attempt. */
    S.Attempts=S.Waiting=S.Connecting=S.Replayed=S.Api=S.Hooks=0;
    S.Cancel=xrtCancelCreate();S.CancelOnRetry=true;Request.pCancel=S.Cancel;
    Result=MdoModelsComplete(NULL,&Request,NULL,&Response,&Error,true,Attempt,&S,&Observer,NULL,0);
    printf("cancel=%u attempts=%u waiting=%u connecting=%u\n",
        Result==XLLM_RESULT_CANCELLED,S.Attempts,S.Waiting,S.Connecting);
    xrtCancelDestroy(S.Cancel);Request.pCancel=NULL;
    /* Ordinary schema-8 journals are still readable after adding progress. */
    MdoSessionEventBridge Bridge={0};strcpy(Bridge.ProjectId,"default");strcpy(Bridge.SessionId,"0123456789abcdef0123456789abcdef");
    xwork_event Plain={0};Plain.eKind=XWORK_EVENT_MODEL_START;size_t Size=0;
    char* Json=MdoEventsRecord(&Bridge,1,&Plain,"fixture",1000,NULL,&Size);
    xvalue* Root=xrtJsonParse(xrtStrViewN(Json,Size));xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(8));
    Json=xrtJsonStringify(Root,false,&Size);MdoSessionEventOwned Parsed={0};
    printf("schema8=%u\n",MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed));
    MdoEventsOwnedUnit(&Parsed);xrtFree(Json);xrtValueRelease(Root);
    Plain.eKind=XWORK_EVENT_MODEL_DONE;Plain.sProviderRequestId="timing-request";Plain.sFinishReason="stop";
    Plain.tUsage.uInputTokens=100u; Plain.tUsage.uCachedInputTokens=67u;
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
    TimingOk=TimingOk&&MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed)&&!Parsed.Info.ModelFirstByteMs;
    MdoEventsOwnedUnit(&Parsed);xrtFree(Json);xrtValueRelease(Root);
    if(!TimingOk){fprintf(stderr,"Timing journal/API compatibility failed\n");abort();}
    /* Exercise the actual configured and online Agent route adapters over HTTP. */
    bool Ready=MdoHomeInit()&&MdoConfigInit()&&MdoModelManagerInit();
    Owner.Models=Ready?MdoModelCatalogSnapshot():NULL;
    MdoAgentRoute Route={0};Route.ModelId="retry-fixture";
    Route.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;Route.MaxOutputTokens=128;
    for(unsigned Online=0;Online<2&&Owner.Models;Online++){
        S.Attempts=S.Waiting=S.Connecting=S.Replayed=S.Api=S.Hooks=0;S.CancelOnRetry=false;
        S.ExpectedKind="upstream_rate_limited";
        xllmRequestUnit(&Request);xllmRequestInit(&Request);
        xllmRequestAddTextMessage(&Request,XLLM_ROLE_USER,Online?"online":"configured");
        if(Online){
            char* Origin=xrtEnvGet("MDO_RETRY_TEST_ORIGIN");
            MdoModelOnlineAuthority Authority={0};Authority.Origin=Origin;
            Authority.Acquire=Access;Authority.Release=ReleaseAccess;
            MdoModelManagerSetOnlineAuthority(&Authority);
            xvalue* OnlineConfig=xrtJsonParse(xrtStrView("{\"models\": [{\"id\": \"retry-online\", \"title\": \"Retry online\", \"reasoning_efforts\": \"none\", \"output_limit_field\": \"max_tokens\", \"default_protocol\": \"chat\", \"context_window\": 64000, \"max_output\": 8192, \"available\": true, \"member_only\": false, \"free\": false, \"tool_calling\": true, \"vision\": false, \"protocols\": [\"chat\"]}]}"));
            MdoModelManagerSetOnlineCatalog(OnlineConfig);xrtValueRelease(OnlineConfig);
            MdoModelCatalogRelease(Owner.Models);Owner.Models=MdoModelCatalogSnapshot();Route.ModelId="mdo-online.retry-online";
        }
        Response=NULL;
        Result=MdoAgentsRouteComplete(&Owner,&Route,&Request,NULL,&Response,&Error,&Observer);
        printf("http_%s=%u waiting=%u connecting=%u replay=%u api=%u bad=%u\n",
            Online?"online":"configured",Result==XLLM_RESULT_OK,S.Waiting,S.Connecting,S.Replayed,S.Api,S.Bad);
        if(Result!=XLLM_RESULT_OK)printf("http_error=%s kind=%s\n",Error.sMessage,MdoModelErrorKind(&Error));
        xllmResponseDestroy(Response);
    }
    MdoModelManagerSetOnlineAuthority(NULL);xllmClientDestroy(Route.Client);
    MdoModelCatalogRelease(Owner.Models);if(Ready){MdoModelManagerUnit();MdoConfigUnit();MdoHomeUnit();}
    MdoAgentsProgressUnit(&Owner);xrtMutexDestroy(Owner.RouteLock);xrtMutexDestroy(Owner.InstanceLock);xllmRequestUnit(&Request);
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
            data=json.dumps({'error':{'code':'rate_limit_exceeded','message':'fixture rate limit'}}).encode()
            status,media=429,'application/json'
        else:
            chunks=[{'id':'progress-fixture','model':'ornith-1.5-35b','choices':[{'index':0,'delta':{'content':'OK'},'finish_reason':None}]},
                {'id':'progress-fixture','choices':[{'index':0,'delta':{},'finish_reason':'stop'}],'usage':{'prompt_tokens':3,'completion_tokens':1,'total_tokens':4}}]
            data=(''.join('data: '+json.dumps(x)+'\n\n' for x in chunks)+'data: [DONE]\n\n').encode()
            status,media=200,'text/event-stream'
        self.send_response(status);self.send_header('Content-Type',media)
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
            for expected in ['recovery=1 attempts=3 waiting=2 connecting=2 replay=4 api=4 hooks=2 bad=0',
                             'delivery_fence=1', 'isolation=1', 'nested_restore=1', 'cancel=1 attempts=1 waiting=1 connecting=0', 'schema8=1',
                             'http_configured=1 waiting=2 connecting=2 replay=4 api=4 bad=0',
                             'http_online=1 waiting=2 connecting=2 replay=4 api=4 bad=0', 'probe_done=1']:
                assert expected in text, text[-16000:]
            assert Model.calls=={'configured':3,'online':3},Model.calls
            print('Native retry progress, sink isolation, journal/API replay, cancellation and legacy compatibility: PASS')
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

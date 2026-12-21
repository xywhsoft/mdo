"""Check configured provider recovery against real loopback HTTP failures."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
import threading
from test_model_runtime import ROOT, run_probe, write_site, personal_catalog

PROBE=r'''
#include <stdio.h>
#include <xsbase.h>
#include "model-plugin-free.h"
#define MDO_RECOVERY_WAIT_MS 150u
#define MDO_MODEL_RETRY_BASE_MS 10u
#define MDO_MODEL_RETRY_MAX_MS 80u
#include "src/storage/home.c"
#include "src/config/config.c"
#include "src/security/secrets.c"
#include "src/models/catalog.c"
static unsigned Retries, Waits;
static xthread* Repair;
static xcancel* Cancel;
static char* Case;
static uint64 ExpectedRetryAt;
static bool IsCase(const char* Name){return Case&&!strcmp(Case,Name);}
static int32 FixRoute(void* Data){
 (void)Data;
 xrtSleep(120);
 char* Json=xrtEnvGet("MDO_FIXED_FIXTURE_CONFIG");
 bool Ok=Json&&MdoConfigImport(MDO_CONFIG_MODELS,xrtStrView(Json))&&MdoModelManagerReload();
 xrtFree(Json);return Ok?0:1;
}
static bool StartRepair(void){
 /* An unrelated settings revision must not wake a waiting model call. */
 if(!MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"max_turns\":99}}}")))return false;
 Repair=xrtThreadCreate(FixRoute,NULL,0);
 return Repair!=NULL;
}
static bool Notify(void* D,const xllm_error* E,const char* WaitKind,uint32 N,uint32 Delay){
 (void)D;
 if(!Delay){
  if(ExpectedRetryAt&&MdoMonotonicUs()<ExpectedRetryAt)return false;
  ExpectedRetryAt=0;
  return true;
 }
 if(IsCase("retained-429")||IsCase("retained-503")){
  const char* Stage=IsCase("retained-429")?"waiting_rate_limit":"waiting_network";
  return WaitKind&&!strcmp(WaitKind,Stage)&&Delay>=MDO_RECOVERY_WAIT_MS&&N==++Waits+1u;
 }
 bool ResponseCase=IsCase("invalid-zero")||IsCase("invalid-exhausted")||IsCase("invalid-cancel")||IsCase("empty-zero")||IsCase("broken-json")||IsCase("output-zero");
 const char* Kind=ResponseCase?(IsCase("empty-zero")?"empty_response":IsCase("output-zero")?"output_limit":"invalid_response"):
     IsCase("transient-403")?"permission_denied":"authentication_failed";
 if(strcmp(MdoModelErrorKind(E),Kind))return false;
 if(!WaitKind){
  if((!ResponseCase && E->iHttpStatus!=403) || N!=++Retries+1u || Retries>MdoRecoveryRetryLimit())return false;
 }else if(!strcmp(WaitKind,"waiting_response")){
  if(!ResponseCase || N!=MdoRecoveryRetryLimit()+ ++Waits+1u || Delay<MDO_RECOVERY_WAIT_MS)return false;
  if(IsCase("invalid-cancel"))xrtCancelRequest(Cancel);
  ExpectedRetryAt=MdoMonotonicUs()+(uint64)(Delay-5u)*1000u;
 }else if(!strcmp(WaitKind,"waiting_model")){
  return E->iHttpStatus==401 && ++Waits==1 && N==2u && StartRepair();
 }else if(!strcmp(WaitKind,"waiting_forbidden")){
  if(E->iHttpStatus!=403 || N!=MdoRecoveryRetryLimit()+ ++Waits+1u || Delay<MDO_RECOVERY_WAIT_MS)return false;
  if(IsCase("route-403"))return Delay>=4000u&&Waits==1&&StartRepair();
  if(IsCase("retry-after-403")&&Delay<1000u)return false;
  ExpectedRetryAt=MdoMonotonicUs()+(uint64)(Delay-5u)*1000u;
 }else return false;
 return true;
}
void ServiceInit(XS_HostInfo* H){
 (void)H;bool Ok=MdoHomeInit()&&MdoConfigInit()&&MdoModelManagerInit();
 char* Settings=xrtEnvGet("MDO_RECOVERY_FIXTURE_SETTINGS");
 Ok=Ok&&Settings&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(Settings));
 xrtFree(Settings);
 Case=xrtEnvGet("MDO_RECOVERY_FIXTURE_CASE");
 bool Membership=IsCase("membership-403");
 bool RouteChange=IsCase("route-403");
 MdoModelCatalog* Pinned=MdoModelCatalogSnapshot();
 MdoModelClientOptions O;MdoModelClientOptionsInit(&O);
 O.ModelId="fixture-model";O.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;O.MaxOutputTokens=64;
 O.RestartableStream=IsCase("invalid-zero")||IsCase("invalid-exhausted")||IsCase("invalid-cancel")||IsCase("empty-zero")||IsCase("broken-json")||IsCase("output-zero");
 MdoModelRetryObserver Observer={Notify,NULL,true};O.RetryObserver=&Observer;
 bool Rejected=false;
 if(O.RestartableStream||IsCase("retained-429")||IsCase("retained-503")||IsCase("zero-403")||
    IsCase("persistent-403")||IsCase("membership-403")){
  O.RestartableStream=true;Observer.DeferRejected=true;Observer.RejectedWithoutDelivery=&Rejected;
 }
 xllm_error E;xllm_client* Old=MdoModelClientCreate(Pinned,&O,NULL,&E);
 xllm_request R;xllmRequestInit(&R);R.uMaxOutputTokens=64;R.bStream=false;
 R.bStream=IsCase("invalid-zero")||IsCase("invalid-exhausted")||IsCase("invalid-cancel")||IsCase("output-zero");
 if(IsCase("invalid-cancel")){Cancel=xrtCancelCreate();xllmRequestSetCancel(&R,Cancel);}
 R.uDeadline=MdoDeadlineAfterUs(30000000u);
 xllmRequestAddTextMessage(&R,XLLM_ROLE_USER,"Fixture greeting");
 for(unsigned I=0;I<2;I++){
  xllm_response* Out=NULL;
  uint64 Start=MdoMonotonicUs();
  xllm_result Code=MdoModelConfiguredComplete(Pinned,Old,&O,&R,NULL,&Out,&E);
  Ok=Ok&&!Rejected;
  if(IsCase("invalid-cancel"))Ok=Ok&&Code==XLLM_RESULT_CANCELLED&&!Out;
  else if(Membership)Ok=Ok&&Code!=XLLM_RESULT_OK&&E.iHttpStatus==403&&
      !strcmp(MdoModelErrorKind(&E),"membership_required");
  else Ok=Ok&&Code==XLLM_RESULT_OK&&Out&&Out->sContent&&!strcmp(Out->sContent,"fixture ok");
  if(RouteChange&&I==0)Ok=Ok&&MdoMonotonicUs()-Start<4000000u;
  xllmResponseDestroy(Out);
  if(!IsCase("credential-401")&&!RouteChange)break;
 }
 if(Repair){xrtThreadWait(Repair);xrtThreadDestroy(Repair);}
 xrtFree(Case);
 xllmRequestUnit(&R);if(Cancel)xrtCancelDestroy(Cancel);xllmClientDestroy(Old);MdoModelCatalogRelease(Pinned);
 MdoModelManagerUnit();MdoConfigUnit();MdoHomeUnit();
 printf("configured_recovery_passed=%d retries=%u waits=%u\nprobe_done=1\n",Ok,Retries,Waits);
}
'''

class Service(BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        self.rfile.read(int(self.headers.get('Content-Length',0)))
        fixed=self.headers.get('Authorization')=='Bearer fixed-fixture-only'
        self.server.calls.append(fixed)
        status=self.server.status
        recover_after={'transient-403':2,'persistent-403':4,'zero-403':1,'retry-after-403':1,
                       'retained-429':2,'retained-503':2,
                       'invalid-zero':1,'invalid-exhausted':4,'invalid-cancel':1,'empty-zero':1,'broken-json':1,'output-zero':1}
        if self.server.case in recover_after:
            fixed=len(self.server.calls)>recover_after[self.server.case]
        code='membership_required' if self.server.case == 'membership-403' else 'invalid_api_key'
        if self.server.case.startswith('retained-'):code='rate_limited' if status==429 else 'server_error'
        data=({'id':'fixture','model':'fixture-model','choices':[{'index':0,'message':{'role':'assistant','content':'fixture ok'},'finish_reason':'stop'}]}
              if fixed else {'error':{'code':code,'message':'Fixture rejection'}})
        html_denial = not fixed and self.server.case == 'transient-403'
        if self.server.case.startswith(('invalid-','output-')):
            if fixed:
                event={'choices':[{'index':0,'delta':{'content':'fixture ok'},'finish_reason':None}]}
                end={'choices':[{'index':0,'delta':{},'finish_reason':'stop'}]}
                payload=('data: '+json.dumps(event)+'\n\ndata: '+json.dumps(end)+'\n\ndata: [DONE]\n\n').encode()
            else:
                event={'choices':[{'index':0,'delta':{'tool_calls':[{'index':0,'id':'draft',
                    'function':{'name':'write','arguments':'{"content":"unfinished'}}]},'finish_reason':'length' if self.server.case=='output-zero' else 'tool_calls'}]}
                payload=('data: '+json.dumps(event)+'\n\ndata: [DONE]\n\n').encode()
        elif not fixed and self.server.case=='broken-json':
            payload=b'{"choices":[{"message":'
        elif not fixed and self.server.case=='empty-zero':
            payload=json.dumps({'id':'fixture','model':'fixture-model','choices':[{'index':0,'message':{'role':'assistant','content':''},'finish_reason':'stop'}]}).encode()
        else:
            payload=b'<html><title>Access denied</title></html>' if html_denial else json.dumps(data).encode()
        self.send_response(200 if fixed else status)
        if not fixed and self.server.case in ('route-403','retry-after-403'):
            self.send_header('Retry-After', '4' if self.server.case=='route-403' else '1')
        self.send_header('Content-Type','text/event-stream' if self.server.case.startswith(('invalid-','output-')) else 'text/html' if html_denial else 'application/json')
        self.send_header('Content-Length',str(len(payload)))
        self.end_headers();self.wfile.write(payload)

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--host',type=Path,default=ROOT/'.build/host/xs.exe');args=parser.parse_args()
    server=ThreadingHTTPServer(('127.0.0.1',0),Service);worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix='configured-recovery-',dir=ROOT/'.build') as raw:
            base=Path(raw);site=base/'site';write_site(site)
            catalog=personal_catalog();provider=catalog['providers'][0]
            provider['endpoints']['chat_completions']=f'http://127.0.0.1:{server.server_port}/v1/chat/completions'
            defaults=site/'default-home/config/defaults.json';data=json.loads(defaults.read_text(encoding='utf-8'));data['models']=catalog
            defaults.write_text(json.dumps(data),encoding='utf-8')
            provider['credential']['secret_ref']='env:MDO_FIXED_FIXTURE_KEY'
            (site/'probe.c').write_text(PROBE,encoding='utf-8')
            for case, status, limit, retries, waits, calls in (
                ('credential-401', 401, 2, 0, 1, [False, True, True]),
                ('transient-403', 403, 2, 2, 0, [False, False, False]),
                ('persistent-403', 403, 2, 2, 2, [False, False, False, False, False]),
                ('zero-403', 403, 0, 0, 1, [False, False]),
                ('retry-after-403', 403, 0, 0, 1, [False, False]),
                ('route-403', 403, 0, 0, 1, [False, True, True]),
                ('membership-403', 403, 2, 0, 0, [False]),
                ('retained-429', 429, 0, 0, 2, [False]*3),
                ('retained-503', 503, 0, 0, 2, [False]*3),
                ('invalid-zero', 200, 0, 0, 1, [False, False]),
                ('invalid-exhausted', 200, 2, 2, 2, [False, False, False, False, False]),
                ('invalid-cancel', 200, 0, 0, 1, [False]),
                ('empty-zero', 200, 0, 0, 1, [False, False]),
                ('broken-json', 200, 0, 0, 1, [False, False]),
                ('output-zero', 200, 0, 0, 1, [False, False]),
            ):
                server.case,server.status,server.calls=case,status,[]
                settings={'schema_version':1,'patch':{'agent':{'recovery_retries':limit}}}
                output=run_probe(args.host.resolve(),site,base/case,{
                    'MDO_FIXED_FIXTURE_KEY':'fixed-fixture-only',
                    'MDO_FIXED_FIXTURE_CONFIG':json.dumps({'schema_version':1,'patch':catalog}),
                    'MDO_RECOVERY_FIXTURE_SETTINGS':json.dumps(settings),
                    'MDO_RECOVERY_FIXTURE_CASE':case,
                }, timeout_seconds=60)
                assert f'configured_recovery_passed=1 retries={retries} waits={waits}' in output,(case,output)
                assert server.calls==calls,(case,server.calls)
                print(f'PASS {case}: {len(calls)} HTTP requests, {retries} immediate retries, {waits} recovery waits')
    finally:server.shutdown();server.server_close();worker.join(timeout=3)

if __name__=='__main__':main()

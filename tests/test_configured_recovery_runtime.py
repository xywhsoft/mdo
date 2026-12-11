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
#define MDO_RECOVERY_WAIT_MS 4u
#define MDO_MODEL_RETRY_BASE_MS 10u
#define MDO_MODEL_RETRY_MAX_MS 80u
static uint64 FixtureWaitBudget = UINT64_C(600000000);
#define MDO_MODEL_RECOVERY_BUDGET_US FixtureWaitBudget
#include "src/storage/home.c"
#include "src/config/config.c"
#include "src/security/secrets.c"
#include "src/models/catalog.c"
static unsigned Retries, Waits, BudgetPauses;
static xthread* Repair;
static int32 FixRoute(void* Data){
 (void)Data;
 xrtSleep(1250);
 char* Json=xrtEnvGet("MDO_FIXED_FIXTURE_CONFIG");
 bool Ok=Json&&MdoConfigImport(MDO_CONFIG_MODELS,xrtStrView(Json))&&MdoModelManagerReload();
 xrtFree(Json);return Ok?0:1;
}
static bool Notify(void* D,const xllm_error* E,const char* WaitKind,uint32 N,uint32 Delay){
 (void)D;
 bool BudgetPause=WaitKind&&!strcmp(WaitKind,"waiting_retry_limit");
 if(!Delay&&!BudgetPause)return true;
 if(strcmp(MdoModelErrorKind(E),"authentication_failed"))return false;
 if(!WaitKind){
  if(E->iHttpStatus!=403 || N!=++Retries+1u || Retries>MdoRecoveryRetryLimit())return false;
 }else if(BudgetPause||!strcmp(WaitKind,"waiting_model")){
  if(BudgetPause){
   if(Delay||E->iHttpStatus!=403||N!=2u||++BudgetPauses!=1)return false;
  }else if(N!=(E->iHttpStatus==403 ? MdoRecoveryRetryLimit()+2u : 2u))return false;
  if(++Waits!=1)return false;
  /* A change unrelated to the model must leave the exhausted call waiting. */
  if(!MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"max_turns\":99}}}")))return false;
  Repair=xrtThreadCreate(FixRoute,NULL,0);
  return Repair!=NULL;
 }else return false;
 return true;
}
void ServiceInit(XS_HostInfo* H){
 (void)H;bool Ok=MdoHomeInit()&&MdoConfigInit()&&MdoModelManagerInit();
 char* Settings=xrtEnvGet("MDO_RECOVERY_FIXTURE_SETTINGS");
 Ok=Ok&&Settings&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(Settings));
 xrtFree(Settings);
 char* Case=xrtEnvGet("MDO_RECOVERY_FIXTURE_CASE");
 bool Membership=Case&&!strcmp(Case,"membership-403");
 bool Transient=Case&&!strcmp(Case,"transient-403");
 if(Case&&!strcmp(Case,"budget-403"))FixtureWaitBudget=20000u;
 xrtFree(Case);
 MdoModelCatalog* Pinned=MdoModelCatalogSnapshot();
 MdoModelClientOptions O;MdoModelClientOptionsInit(&O);
 O.ModelId="fixture-model";O.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;O.MaxOutputTokens=64;
 MdoModelRetryObserver Observer={Notify,NULL,true};O.RetryObserver=&Observer;
 xllm_error E;xllm_client* Old=MdoModelClientCreate(Pinned,&O,NULL,&E);
 xllm_request R;xllmRequestInit(&R);R.uMaxOutputTokens=64;R.bStream=false;
 R.uDeadline=MdoDeadlineAfterUs(8000000u);
 xllmRequestAddTextMessage(&R,XLLM_ROLE_USER,"Fixture greeting");
 for(unsigned I=0;I<2;I++){
  xllm_response* Out=NULL;
  xllm_result Code=MdoModelConfiguredComplete(Pinned,Old,&O,&R,NULL,&Out,&E);
  if(Membership)Ok=Ok&&Code!=XLLM_RESULT_OK&&E.iHttpStatus==403&&
      !strcmp(MdoModelErrorKind(&E),"membership_required");
  else Ok=Ok&&Code==XLLM_RESULT_OK&&Out&&Out->sContent&&!strcmp(Out->sContent,"fixture ok");
  xllmResponseDestroy(Out);
  if(Membership || Transient)break;
 }
 if(Repair){xrtThreadWait(Repair);xrtThreadDestroy(Repair);}
 xllmRequestUnit(&R);xllmClientDestroy(Old);MdoModelCatalogRelease(Pinned);
 MdoModelManagerUnit();MdoConfigUnit();MdoHomeUnit();
 printf("configured_recovery_passed=%d retries=%u waits=%u budget_pauses=%u\nprobe_done=1\n",Ok,Retries,Waits,BudgetPauses);
}
'''

class Service(BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        self.rfile.read(int(self.headers.get('Content-Length',0)))
        fixed=self.headers.get('Authorization')=='Bearer fixed-fixture-only'
        self.server.calls.append(fixed)
        status=self.server.status
        if status == 403 and self.server.case == 'transient-403':
            fixed=len(self.server.calls)>2
        code='membership_required' if self.server.case == 'membership-403' else 'invalid_api_key'
        data=({'id':'fixture','model':'fixture-model','choices':[{'index':0,'message':{'role':'assistant','content':'fixture ok'},'finish_reason':'stop'}]}
              if fixed else {'error':{'code':code,'message':'Fixture rejection'}})
        payload=json.dumps(data).encode();self.send_response(200 if fixed else status)
        self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(payload)))
        if not fixed and self.server.case == 'budget-403':
            self.send_header('Retry-After-Ms','500')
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
                ('persistent-403', 403, 2, 2, 1, [False, False, False, True, True]),
                ('zero-403', 403, 0, 0, 1, [False, True, True]),
                ('membership-403', 403, 2, 0, 0, [False]),
                ('budget-403', 403, 2, 0, 1, [False, True, True]),
            ):
                server.case,server.status,server.calls=case,status,[]
                settings={'schema_version':1,'patch':{'agent':{'recovery_retries':limit}}}
                output=run_probe(args.host.resolve(),site,base/case,{
                    'MDO_FIXED_FIXTURE_KEY':'fixed-fixture-only',
                    'MDO_FIXED_FIXTURE_CONFIG':json.dumps({'schema_version':1,'patch':catalog}),
                    'MDO_RECOVERY_FIXTURE_SETTINGS':json.dumps(settings),
                    'MDO_RECOVERY_FIXTURE_CASE':case,
                })
                assert (f'configured_recovery_passed=1 retries={retries} waits={waits} '
                        f'budget_pauses={int(case == "budget-403")}') in output,(case,output)
                assert server.calls==calls,(case,server.calls)
                print(f'PASS {case}: {len(calls)} HTTP requests, {retries} automatic retries, {waits} configuration waits')
    finally:server.shutdown();server.server_close();worker.join(timeout=3)

if __name__=='__main__':main()

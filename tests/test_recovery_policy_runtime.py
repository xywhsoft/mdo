"""Configurable model recovery and retained waiting, without external requests."""
import argparse
from pathlib import Path
import tempfile
from test_model_runtime import ROOT, run_probe, write_site

PROBE=r'''
#include <stdio.h>
#include <xsbase.h>
#include "model-plugin-free.h"
#define MDO_MODEL_RETRY_BASE_MS 1u
#define MDO_MODEL_RETRY_MAX_MS 2u
#define MDO_RECOVERY_WAIT_MS 200u
#define MDO_RECOVERY_RESOURCE_BASE_MS 15u
#include "src/storage/home.c"
#include "src/config/config.c"
#include "src/security/secrets.c"
#include "src/models/catalog.c"
static unsigned Calls,Waiting,Mode,Changes;
static unsigned QuotaWaits;
static bool QuotaScheduleOk;
static MdoModelLoginState ReadyState(void){return MDO_MODEL_LOGIN_READY;}
static uint64 Revision, Balance;
static void ReadFacts(const char* ModelId,MdoModelAccountFacts* Facts){
 (void)ModelId;Facts->LoginRevision=Revision;Facts->Balance=Balance;
}
static int32 StopCondition(void* D){xrtSleep(70);xrtCancelRequest((xcancel*)D);return 0;}
static xcancel* Cancel;
static bool StopWaiting;
static xllm_result Attempt(void* D,xllm_client** C,const xllm_request* R,
 const xllm_stream_callbacks* CB,xllm_response** Out,xllm_error* E){
 (void)D;(void)C;(void)R;(void)CB;(void)Out;++Calls;xllmErrorInit(E);
 if(Mode){
  if(Mode>=11){
   static xllm_response Reply;E->tDiagnostics.uAttemptCount=1u;
   if(Calls==1){E->eCode=XLLM_ERROR_NETWORK;E->tDiagnostics.bModelDataDelivered=true;}
   else if(Calls==2&&Mode==11)E->eCode=XLLM_ERROR_OUT_OF_MEMORY;
   else if(Calls==2&&Mode==12){E->eCode=XLLM_ERROR_AUTH;strcpy(E->sProviderCode,"login_required");}
   else{Reply.sContent="recovered";*Out=&Reply;return XLLM_RESULT_OK;}
   return XLLM_RESULT_ERROR;
  }
  if(Mode<4&&Calls==2)return XLLM_RESULT_OK;
  if(Mode==5){E->eCode=XLLM_ERROR_AUTH;E->iHttpStatus=401;E->tDiagnostics.uAttemptCount=1;snprintf(E->sProviderCode,sizeof(E->sProviderCode),"login_required");}
  else if(Mode==4){E->eCode=XLLM_ERROR_PROTOCOL;snprintf(E->sProviderCode,sizeof(E->sProviderCode),"empty_response");}
  else if(Mode==2||Mode==3){E->eCode=XLLM_ERROR_AUTH;snprintf(E->sProviderCode,sizeof(E->sProviderCode),"insufficient_balance");}
  else if(Mode==6){E->eCode=XLLM_ERROR_RATE_LIMIT;E->iHttpStatus=429;E->tDiagnostics.uRetryAfterMs=500;snprintf(E->sProviderCode,sizeof(E->sProviderCode),"rate_limit_exceeded");}
  else if(Mode>=7){
   if((Mode==7&&Calls==4)||(Mode==8&&Calls==2))return XLLM_RESULT_OK;
   E->eCode=XLLM_ERROR_RATE_LIMIT;E->iHttpStatus=429;
   E->tDiagnostics.uRetryAfterMs=Mode==8?35u:0u;
   E->tDiagnostics.bModelDataDelivered=Mode==10;
   snprintf(E->sProviderCode,sizeof(E->sProviderCode),"upstream_quota_exceeded");
  }
  else MdoModelProfileErrorInit(E,"profile_credential_unavailable","Fixture missing credential");
  return XLLM_RESULT_ERROR;
 }
 if(Calls==4&&!StopWaiting)return XLLM_RESULT_OK;
 E->eCode=XLLM_ERROR_NETWORK;return XLLM_RESULT_ERROR;
}
static bool Notify(void* D,const xllm_error* E,const char* WaitKind,uint32 Next,uint32 Delay){
 (void)D;(void)Next;(void)E;
 if(Mode>=11){
  if(Delay){
   cstr Expected=Calls==1?"waiting_network":Mode==11?"waiting_resource":"waiting_account";
   if(!WaitKind||strcmp(WaitKind,Expected))return false;
   ++Waiting;
  }
  return true;
 }
 if(Mode&&Delay&&WaitKind&&(!strcmp(WaitKind,"waiting_allowance")||!strcmp(WaitKind,"waiting_account"))){
  ++Changes;
  if(Mode==2)++Balance;
  if(Mode==3||Mode==5)++Revision;
 }
 if(WaitKind&&!strcmp(WaitKind,"waiting_network")){++Waiting;if(StopWaiting)xrtCancelRequest(Cancel);}
 if(Mode==4&&Delay&&WaitKind&&!strcmp(WaitKind,"waiting_response"))xrtCancelRequest(Cancel);
 if(Mode>=7&&Delay){
  QuotaScheduleOk=QuotaScheduleOk&&WaitKind&&!strcmp(WaitKind,"waiting_quota_reset")&&
    !strcmp(MdoModelErrorKind(E),"service_quota_exceeded")&&
    Delay==(Mode==8?35u:MDO_RECOVERY_WAIT_MS);
  ++QuotaWaits;
  if(Mode==9)xrtCancelRequest(Cancel);
 }
 return true;
}
void ServiceInit(XS_HostInfo* H){
 (void)H;bool Ok=MdoHomeInit()&&MdoConfigInit()&&MdoModelManagerInit();
 Ok=Ok&&MdoRecoveryRetryLimit()==10;
 const char* Patch="{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":2}}}";
 Ok=Ok&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(Patch))&&MdoRecoveryRetryLimit()==2;
 MdoModelRetryObserver Observer={Notify,NULL,true};
 xllm_request R;xllmRequestInit(&R);xllm_error E;xllm_response* Out=NULL;
 R.pCancel=Cancel=xrtCancelCreate();Calls=Waiting=0;
 xllm_result Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,&Observer,NULL,0);
 Ok=Ok&&Result==XLLM_RESULT_OK&&Calls==4&&Waiting>=1;
 xrtCancelDestroy(Cancel);Calls=Waiting=0;StopWaiting=true;R.pCancel=Cancel=xrtCancelCreate();
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,&Observer,NULL,0);
 Ok=Ok&&Result==XLLM_RESULT_CANCELLED&&Calls==3&&Waiting==1;
 xrtCancelDestroy(Cancel);Cancel=NULL;R.pCancel=NULL;
 Observer.WaitForRecovery=false;Calls=Waiting=0;
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,&Observer,NULL,0);
 Ok=Ok&&Result==XLLM_RESULT_ERROR&&Calls==3&&Waiting==0;
 const char* Bad="{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":101}}}";
 Ok=Ok&&!MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(Bad))&&MdoRecoveryRetryLimit()==2;
 R.uDeadline=MdoMonotonicUs()-1;Calls=0;Observer.WaitForRecovery=true;
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,&Observer,NULL,0);
 Ok=Ok&&Result==XLLM_RESULT_TIMEOUT&&Calls==0;
 R.uDeadline=MDO_DEADLINE_NEVER;StopWaiting=false;Observer.WaitForRecovery=true;
 g_MdoModelsOnline.RecoveryFacts=ReadFacts;g_MdoModelsOnline.State=ReadyState;
 for(Mode=1;Mode<=5;Mode++){
  Calls=Changes=0;R.pCancel=Cancel=xrtCancelCreate();
  xthread* Stopper=(Mode==3||Mode==5)?xrtThreadCreate(StopCondition,Cancel,0):NULL;
  Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,Mode==4,Attempt,NULL,&Observer,NULL,1);
  if(Stopper){xrtThreadWait(Stopper);xrtThreadDestroy(Stopper);}
  printf("condition_case=%u result=%d calls=%u changes=%u base_ok=%d\n",Mode,Result,Calls,Changes,Ok);
  if(Mode==1)Ok=Ok&&Changes==0&&Result==XLLM_RESULT_ERROR&&Calls==1;
  else if(Mode==4)Ok=Ok&&Changes==0&&Result==XLLM_RESULT_CANCELLED&&Calls==3;
  else if(Mode==2)Ok=Ok&&Changes==1&&Result==XLLM_RESULT_OK&&Calls==2;
  else Ok=Ok&&Changes==1&&Result==XLLM_RESULT_CANCELLED&&Calls==(Mode==3?1:3);
  xrtCancelDestroy(Cancel);
 }
 Mode=6;Calls=0;R.pCancel=NULL;
 Ok=Ok&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":0}}}"));
 MdoModelClientOptions Route={0};Route.ModelId="limited-fixture";
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,NULL,&Route,1);
 uint64 Now=MdoMonotonicUs(),End=MdoModelsCooldown(1,Route.ModelId,Now,0);
 Ok=Ok&&Result==XLLM_RESULT_ERROR&&Calls==1&&End>Now&&
   !MdoModelsCooldown(2,Route.ModelId,Now,0)&&!MdoModelsCooldown(1,"other-model",Now,0);
 R.uDeadline=MdoDeadlineAfterUs(30000);
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,NULL,&Route,1);
 Ok=Ok&&Result==XLLM_RESULT_TIMEOUT&&Calls==1;
 R.uDeadline=MDO_DEADLINE_NEVER;
 for(Mode=7;Mode<=10;Mode++){
  Calls=QuotaWaits=0;QuotaScheduleOk=true;R.pCancel=Cancel=xrtCancelCreate();
  uint64 Started=MdoMonotonicUs();
  Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,Mode==10,Attempt,NULL,&Observer,NULL,1);
  bool CaseOk=Mode==7?Result==XLLM_RESULT_OK&&Calls==4&&QuotaWaits==3&&
    MdoMonotonicUs()-Started>=3u*MDO_RECOVERY_WAIT_MS*1000u:
    Mode==8?Result==XLLM_RESULT_OK&&Calls==2&&QuotaWaits==1:
    Mode==9?Result==XLLM_RESULT_CANCELLED&&Calls==1&&QuotaWaits==1:
    Result==XLLM_RESULT_ERROR&&Calls==1&&QuotaWaits==0;
  printf("upstream_case=%u result=%d calls=%u waits=%u schedule_ok=%d\n",
    Mode,Result,Calls,QuotaWaits,QuotaScheduleOk);
  Ok=Ok&&CaseOk&&QuotaScheduleOk;
  xrtCancelDestroy(Cancel);
 }
 Mode=7;Calls=0;R.pCancel=NULL;
 Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,false,Attempt,NULL,NULL,NULL,1);
 Ok=Ok&&Result==XLLM_RESULT_ERROR&&Calls==1;
 Observer.DeferRejected=true;
 for(Mode=11;Mode<=12;Mode++){
  Calls=Waiting=0;R.uDeadline=MdoDeadlineAfterUs(2000000u);
  Result=MdoModelsComplete(NULL,&R,NULL,&Out,&E,true,Attempt,NULL,&Observer,NULL,1);
  printf("mixed_case=%u result=%d calls=%u waits=%u\n",Mode,Result,Calls,Waiting);
  Ok=Ok&&Result==XLLM_RESULT_OK&&Calls==3&&Waiting==2;
 }
 xllmRequestUnit(&R);MdoModelManagerUnit();MdoConfigUnit();MdoHomeUnit();
 printf("policy_passed=%d\nprobe_done=1\n",Ok);
}
'''

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host',type=Path,default=ROOT/'.build/host/xs.exe')
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='recovery-policy-',dir=ROOT/'.build') as raw:
        base=Path(raw);site=base/'site';write_site(site)
        (site/'probe.c').write_text(PROBE,encoding='utf-8')
        output=run_probe(args.host.resolve(),site,base/'home',timeout_seconds=20)
    assert 'policy_passed=1' in output,output
    print('PASS retained recovery, quota probes with and without Retry-After, cancellation and explicit deadlines')

if __name__=='__main__':main()

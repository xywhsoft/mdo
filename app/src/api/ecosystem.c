#include "../../include/mdo/time.h"
#include "../../include/mdo/extensions.h"
#include "../../include/mdo/extension_manifest.h"
#include "../../include/mdo/extension_tasks.h"
#include "../../include/mdo/extension_service.h"
#include "../../include/mdo/extension_updates.h"
#include "../../include/mdo/modules.h"
#include "../../include/mdo/skills.h"
#include "internal.h"
#include "write_admission.h"

static bool EcoHandleInput(MdoApiContext* C,xvalue* Input){
 char Error[512]={0};xvalue* Out=NULL;cstr Action=MdoExtensionText(Input,"action",24);bool Ok=false;
 const cstr Retired[]={"package","resources","files","base64","format","min_build_id","single_kind","artifact","references"};for(size_t I=0;I<sizeof(Retired)/sizeof(*Retired);I++)if(xrtValueObjectHas(Input,xrtStrView(Retired[I]))){xrtValueRelease(Input);return MdoApiReplyError(C,422,"extension_json_retired","Extensions are complete directory ZIP files; embedded file payloads and legacy package fields are unsupported",NULL);}
 if(Action&&!strcmp(Action,"updates")){Out=MdoExtensionUpdatesSnapshot();Ok=Out!=NULL;}
 else if(Action&&!strcmp(Action,"check_updates")){Ok=MdoExtensionUpdatesRequest();Out=Ok?MdoExtensionUpdatesSnapshot():NULL;Ok=Ok&&Out;}
 else if(Action&&!strcmp(Action,"installed")){
  const cstr Kinds[]={"agents","subagents","tools","mcp","skills","commands","external-tools","knowledge","plugins","local-models"};Out=xrtValueObject();Ok=Out!=NULL;
  cstr Kind=MdoExtensionText(Input,"kind",32);
  for(size_t I=0;Ok&&I<sizeof(Kinds)/sizeof(*Kinds);I++){
   if(Kind&&strcmp(Kind,Kinds[I]))continue;
   xvalue* Rows=MdoExtensionsList(Kinds[I],Error);Ok=Rows!=NULL;for(size_t J=0;Ok&&J<xrtValueCount(Rows);J++){const xvalue* Row=xrtValueArrayGet(Rows,J);cstr Id=MdoExtensionText(Row,"directory_id",96);char* Key=Id?xrtFormat("%s:%s",Kinds[I],Id):NULL;Ok=Key&&xrtValueObjectSet(Out,xrtStrView(Key),Row);xrtFree(Key);}xrtValueRelease(Rows);
  }
 }else if(Action&&!strcmp(Action,"migrate_builtins")){
  bool Trust=false;Ok=xrtValueGetBool(xrtValueObjectGet(Input,XRT_STR_LITERAL("trust_code")),&Trust)&&Trust&&MdoExtensionsMutationBegin();
  if(Ok){Ok=MdoExtensionsMigrateBuiltins(Error)&&MdoModuleManagerReload()&&MdoSkillManagerReload();MdoExtensionsMutationEnd();}
  if(Ok)Out=MdoExtensionsSnapshot(Error);else if(!Error[0])snprintf(Error,sizeof(Error),"Confirm restoration from the current application's builtin archives; another extension operation may be running");
 }else if(Action&&!strcmp(Action,"suites")){Out=MdoExtensionsSuites(Error);Ok=Out!=NULL;}
 else if(Action&&!strcmp(Action,"suite_plan"))Ok=MdoExtensionsSuitePlan(Input,C->SendCancel,&Out,Error);
 else if(Action&&!strcmp(Action,"install_plan"))Ok=MdoExtensionServicePlan(Input,C->SendCancel,&Out,Error);
 else if(Action&&!strcmp(Action,"update_batch"))Ok=MdoExtensionServiceUpdateBatch(Input,C->SendCancel,&Out,Error);
 else if(Action&&!strcmp(Action,"dependency_plan")){xvalue* Request=xrtValueClone(Input);cstr Operation=MdoExtensionText(Input,"operation",16);Ok=Request&&Operation&&MdoApiValueSetString(Request,"action",Operation)&&MdoExtensionsPlan(Request,NULL,&Out,Error);xrtValueRelease(Request);}
 else if(Action&&!strcmp(Action,"apply_plan")){xvalue* Plan=MdoExtensionsPlanRead(MdoExtensionText(Input,"plan_id",32),MdoExtensionText(Input,"revision",64),Error);cstr Operation=MdoExtensionText(Plan,"action",16);if(Operation)Ok=!strcmp(Operation,"install")?MdoExtensionServiceApplyPlan(Input,C->SendCancel,&Out,Error):MdoExtensionsApplyPlan(Input,NULL,C->SendCancel,&Out,Error);xrtValueRelease(Plan);}
 else if(Action&&!strcmp(Action,"discard_plan")){Ok=MdoExtensionsPlanDiscard(MdoExtensionText(Input,"plan_id",32),MdoExtensionText(Input,"revision",64),Error);if(Ok)Out=xrtValueObject();}
 else if(Action&&(!strcmp(Action,"catalog")||!strcmp(Action,"detail")||!strcmp(Action,"files")||!strcmp(Action,"preview")||!strcmp(Action,"mine")||!strcmp(Action,"profile")||!strcmp(Action,"requests")||!strcmp(Action,"resolve")||!strcmp(Action,"plan")))Ok=MdoExtensionServiceRead(Input,C->SendCancel,&Out,Error);
 else if(Action&&!strcmp(Action,"download"))Ok=MdoExtensionServiceDownload(MdoExtensionText(Input,"kind",32),MdoExtensionText(Input,"version_id",32),C->SendCancel,&Out,Error);
 else if(Action&&!strcmp(Action,"submit"))Ok=MdoExtensionServicePublish(Input,C->SendCancel,&Out,Error);
 else if(Action)Ok=MdoExtensionServiceWrite(Input,C->SendCancel,&Out,Error);
 xrtValueRelease(Input);if(Ok)return MdoApiReplySuccessTake(C,200,Out,NULL);xrtValueRelease(Out);
 return MdoApiReplyError(C,422,"extension_service_failed",Error[0]?Error:"Choose a directory store action; JSON packages and embedded file payloads are unsupported",NULL);
}

typedef struct EcoApiQueue {
    xtaskpool* Pool;
    size_t Count;
} EcoApiQueue;
typedef struct EcoApiJob {
    MdoApiContext Context;
    XS_HttpReq Request;
    xhttp1head Head;
    xvalue* Input;
    bool (*Handler)(MdoApiContext*,xvalue*);
    EcoApiQueue* Queue;
    bool Sent;
} EcoApiJob;
static struct { xmutex* Lock;EcoApiQueue Operations,Catalog,Inventory,ModelVerification;bool Stopping; } EcoApi;
static bool EcoQueueOperation(MdoApiContext* Context,xvalue* Input,
    bool (*Handler)(MdoApiContext*,xvalue*),EcoApiQueue* Queue,size_t Threads);
bool MdoApiEcosystemInit(void)
{if(EcoApi.Lock)return true;EcoApi.Lock=xrtMutexCreate();return EcoApi.Lock!=NULL;}
static void EcoApiDrop(ptr value,ptr user)
{
    (void)user;EcoApiJob* job=value;
    MdoApiWriteLeave(&job->Context);xrtValueRelease(job->Input);
    if(job->Request.tls){if(job->Sent)xrtTlsStreamClose(job->Request.tls);else xrtTlsStreamAbort(job->Request.tls);xrtTlsStreamDestroy(job->Request.tls);}
    if(job->Request.tcp){if(job->Sent)xrtNetStreamClose(job->Request.tcp);else xrtNetStreamAbort(job->Request.tcp);xrtNetStreamDestroy(job->Request.tcp);}
    xrtMutexLock(EcoApi.Lock);--job->Queue->Count;xrtMutexUnlock(EcoApi.Lock);xrtFree(job);
}
static xtaskoutcome EcoApiRun(xcancel* cancel,ptr value,xtaskvalue* out)
{
    (void)out;EcoApiJob* job=value;job->Context.SendCancel=cancel;
    if(!MdoApiDownloadLive(&job->Context))return XTASK_CANCELLED;
    xvalue* input=job->Input;job->Input=NULL;
    job->Sent=job->Handler(&job->Context,input);
    if(job->Head.MethodCode!=XHTTP_METHOD_GET)MdoApiLiveChanged(NULL);
    return job->Sent?XTASK_SUCCESS:XTASK_FAILED;
}
void MdoApiEcosystemUnit(void)
{
    if(!EcoApi.Lock)return;
    xrtMutexLock(EcoApi.Lock);
    EcoApi.Stopping=true;
    xtaskpool* pools[]={EcoApi.Operations.Pool,EcoApi.Catalog.Pool,EcoApi.Inventory.Pool,EcoApi.ModelVerification.Pool};
    xrtMutexUnlock(EcoApi.Lock);
    for(size_t i=0;i<sizeof(pools)/sizeof(*pools);++i)
        if(pools[i])xrtTaskPoolCancel(pools[i]);
    for(size_t i=0;i<sizeof(pools)/sizeof(*pools);++i){
        if(!pools[i])continue;
        xrtTaskPoolWait(pools[i]);
        xrtTaskPoolDestroy(pools[i]);
    }
    xrtMutexDestroy(EcoApi.Lock);memset(&EcoApi,0,sizeof(EcoApi));
}
bool MdoApiEcosystemRoute(MdoApiContext* c)
{
    if(c->Request->head->MethodCode==XHTTP_METHOD_GET){
        xstrview query=c->Target.Query;
        bool updates=xrtStrEqual(query,XRT_STR_LITERAL("scope=updates"));
        char kind[33]={0};
        if(query.Size>5&&!memcmp(query.Data,"kind=",5)){
            if(query.Size-5>=sizeof(kind))return MdoApiReplyError(c,422,"ecosystem_kind_invalid","Invalid extension type",NULL);
            memcpy(kind,query.Data+5,query.Size-5);
            if(!MdoExtensionDirectoryKind(kind))return MdoApiReplyError(c,422,"ecosystem_kind_invalid","Invalid extension type",NULL);
        }
        xvalue* input=xrtValueObject();
        if(!input||!MdoApiValueSetString(input,"action",updates?"updates":"installed")||
            (kind[0]&&!MdoApiValueSetString(input,"kind",kind))){
            xrtValueRelease(input);
            return MdoApiReplyError(c,500,"ecosystem_inventory_unavailable","Could not read installed extensions",NULL);
        }
        return updates?EcoHandleInput(c,input):EcoQueueOperation(c,input,EcoHandleInput,&EcoApi.Inventory,2);
    }
    char* raw=NULL;size_t length=0;MdoApiBodyStatus read=MdoApiBinaryBodyRead(c,65536,&raw,&length);
    if(read!=MDO_API_BODY_OK)return MdoApiReplyBodyError(c,read);
    xjsonreadconfig limits;xrtJsonReadConfigInit(&limits);limits.MaxInputBytes=65536;limits.MaxStringBytes=8192;limits.MaxDepth=8;limits.MaxValues=1024;
    xvalue* input=xrtJsonRead(xrtStrViewN(raw,length),&limits);xrtFree(raw);
    if(!input)return MdoApiReplyError(c,422,"ecosystem_request_invalid","Expected a bounded JSON object",NULL);
    cstr action=MdoExtensionText(input,"action",24);
    return MdoApiQueueOperation(c,input,EcoHandleInput,action&&!strcmp(action,"catalog"));
}

bool MdoApiQueueOperation(MdoApiContext* c,xvalue* input,bool (*Handler)(MdoApiContext*,xvalue*),bool catalog){
    /* Keep public catalog reads separate from local IO and deployments. */
    return EcoQueueOperation(c,input,Handler,catalog?&EcoApi.Catalog:&EcoApi.Operations,catalog?2:1);
}
bool MdoApiQueueLocalModelVerification(MdoApiContext* Context,xvalue* Input,bool (*Handler)(MdoApiContext*,xvalue*)){
    return EcoQueueOperation(Context,Input,Handler,&EcoApi.ModelVerification,2);
}

static bool EcoQueueOperation(MdoApiContext* c,xvalue* input,bool (*Handler)(MdoApiContext*,xvalue*),EcoApiQueue* queue,size_t threads){
    if(c->ApplicationResponse)return Handler(c,input);
    EcoApiJob* job=xrtCalloc(1,sizeof(*job));xfuture* future=NULL;
    if(!job||!EcoApi.Lock)goto failed;
    job->Head.MethodCode=c->Request->head->MethodCode;job->Request.head=&job->Head;
    if(c->Request->tls)job->Request.tls=xrtTlsStreamRef(c->Request->tls);else if(c->Request->tcp)job->Request.tcp=xrtNetStreamRef(c->Request->tcp);
    if(!job->Request.tls&&!job->Request.tcp)goto failed;
    job->Context.Request=&job->Request;job->Context.Target.Path=xrtStrView("/api/v1/ecosystem");job->Context.CloseResponse=true;
    job->Context.SendDeadline=MdoDeadlineAfterUs(1200000000);memcpy(job->Context.RequestId,c->RequestId,sizeof(c->RequestId));job->Input=input;job->Handler=Handler;
    /* Transfer the admitted write count to the owned job. Home purge/import
     * stays fenced until network work and any resource publication finish. */
    job->Context.WriteShared=c->WriteShared;job->Context.WriteExclusive=c->WriteExclusive;
    const size_t waiting=2u;
    job->Queue=queue;
    xrtMutexLock(EcoApi.Lock);
    if(!EcoApi.Stopping&&queue->Count<threads+waiting){
        if(!queue->Pool){
            xtaskpoolconfig config={0};
            config.Threads=threads;
            config.QueueLimit=waiting;
            queue->Pool=xrtTaskPoolCreate(&config);
        }
        if(queue->Pool){
            xtaskargs args={0};
            args.Destroy=EcoApiDrop;
            ++queue->Count;
            future=xrtTaskSubmit(queue->Pool,EcoApiRun,job,&args);
            if(!future)--queue->Count;
        }
    }
    xrtMutexUnlock(EcoApi.Lock);
    if(future){c->WriteShared=c->WriteExclusive=false;c->Takeover=true;xrtFutureDestroy(future);return true;}
failed:
    if(job){xrtTlsStreamDestroy(job->Request.tls);xrtNetStreamDestroy(job->Request.tcp);xrtFree(job);}xrtValueRelease(input);
    if(queue==&EcoApi.Catalog)return MdoApiReplyError(c,503,"ecosystem_catalog_busy","The store is handling other requests. Refresh in a moment.",NULL);
    return MdoApiReplyError(c,503,"ecosystem_busy","Extension operation unavailable; retry shortly",NULL);
}

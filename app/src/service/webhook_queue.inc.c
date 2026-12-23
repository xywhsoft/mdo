/* A job is registered before queue publication. Only an observed durable
 * terminal state authorizes delivery. Worker retries never submit turns. */
#include "runs.h"
#include "job.h"

#define MDO_HOOK_QUEUE "service/private/deliveries.json"
#define MDO_HOOK_LIMIT 1024u
#define MDO_HOOK_BYTES (512u*1024u)

typedef struct MdoDelivery {
    char Id[33], App[33], Target[33], Status[32];
    uint64 Attempts;
} MdoDelivery;

/* Caller owns the outbox mutex. Published snapshots are replaced only after
 * the entire next state has been atomically written. */
static xvalue* MdoHookItems(void)
{
    xvalue** Current=&g_MdoAccess.Deliveries;
    if (!*Current && !MdoServiceRead(MDO_HOOK_QUEUE,MDO_HOOK_BYTES,Current)) return NULL;
    if (!*Current) {
        *Current=xrtValueObject();
        if (!*Current || !xrtValueObjectSetNew(*Current,XRT_STR_LITERAL("items"),xrtValueArray())) {
            xrtValueRelease(*Current); *Current=NULL; return NULL;
        }
    }
    xvalue* Items=xrtValueObjectGet(*Current,XRT_STR_LITERAL("items"));
    return xrtValueType(Items)==XVALUE_ARRAY && xrtValueCount(Items)<=MDO_HOOK_LIMIT ? Items : NULL;
}

static bool MdoHookSave(xvalue* Next)
{
    if (!Next || !MdoServiceWrite(MDO_HOOK_QUEUE,MDO_HOOK_BYTES,Next)) return false;
    xrtValueRelease(g_MdoAccess.Deliveries);
    g_MdoAccess.Deliveries=xrtValueRetain(Next);
    return true;
}

static bool MdoHookRead(const xvalue* Row, MdoDelivery* Item)
{
    cstr Id=SdkField(Row,"run_id"), App=SdkField(Row,"app_id"), Hook=SdkField(Row,"webhook_id");
    if (!MdoServiceHexId(Id,32) || !MdoServiceReservedRun(Id) || !MdoServiceHexId(App,32) ||
        !MdoServiceHexId(Hook,32) || !SdkField(Row,"state")) return false;
    memcpy(Item->Id,Id,33);
    memcpy(Item->App,App,33);
    memcpy(Item->Target,Hook,33);
    Item->Attempts=MdoServiceNumber(Row,"attempts");
    return true;
}

bool MdoServiceHookRegister(const xvalue* Job, MdoOperationFailure* F)
{
    cstr Hook=SdkField(Job,"webhook_id"), Id=SdkField(Job,"run_id");
    if (!Hook) return true;
    if (!g_MdoAccess.Outbox || !xrtMutexLock(g_MdoAccess.Outbox)) return false;
    xvalue* Current=MdoHookItems();
    size_t Drop=SIZE_MAX;
    bool Found=false;
    for (size_t i=0;i<xrtValueCount(Current);++i) {
        const xvalue* Row=xrtValueArrayGet(Current,i);
        cstr State=SdkField(Row,"state"), Run=SdkField(Row,"run_id");
        if (Run && !strcmp(Run,Id)) { Found=true; break; }
        if (Drop==SIZE_MAX && State && (!strcmp(State,"delivered") || !strcmp(State,"retired"))) Drop=i;
    }
    bool Ok=Found;
    if (Current && !Found) {
        xvalue* Next=xrtValueDeepClone(g_MdoAccess.Deliveries);
        xvalue* Items=xrtValueObjectGet(Next,XRT_STR_LITERAL("items"));
        xvalue* Row=xrtValueObject();
        Ok=Items && Row && (xrtValueCount(Items)<MDO_HOOK_LIMIT ||
            (Drop!=SIZE_MAX && xrtValueArrayRemove(Items,Drop,1))) &&
            SdkPut(Row,"run_id",Id) && SdkPut(Row,"webhook_id",Hook) &&
            SdkPut(Row,"app_id",SdkField(Job,"app_id")) && SdkPut(Row,"state","waiting") &&
            SdkPutUInt(Row,"attempts",0) && xrtValueArrayAppend(Items,Row) && MdoHookSave(Next);
        xrtValueRelease(Row);
        xrtValueRelease(Next);
    }
    xrtMutexUnlock(g_MdoAccess.Outbox);
    return Ok || MdoOperationFail(F,503,"outbox_unavailable","Review callback delivery storage and outstanding events");
}

static bool MdoHookNext(MdoDelivery* Item)
{
    if (!xrtMutexLock(g_MdoAccess.Outbox)) return false;
    xvalue* Items=MdoHookItems();
    bool Found=false;
    uint64 Now=(uint64)MdoUtcUs();
    size_t Count=xrtValueCount(Items);
    for (size_t i=0;i<Count;++i) {
        size_t At=(i+g_MdoAccess.Scan)%Count;
        const xvalue* Row=xrtValueArrayGet(Items,At);
        cstr State=SdkField(Row,"state");
        if (State && (!strcmp(State,"waiting") || !strcmp(State,"sending") || !strcmp(State,"retrying")) &&
            MdoServiceNumber(Row,"next_at")<=Now && MdoHookRead(Row,Item)) {
            g_MdoAccess.Scan=(At+1u)%Count;
            Found=true;
            break;
        }
    }
    xrtMutexUnlock(g_MdoAccess.Outbox);
    return Found;
}

static bool MdoHookUpdate(const MdoDelivery* Item, cstr State, uint64 Attempts, uint64 Delay, uint16 Code)
{
    if (!xrtMutexLock(g_MdoAccess.Outbox)) return false;
    xvalue* Next=xrtValueDeepClone(g_MdoAccess.Deliveries);
    xvalue* Items=xrtValueObjectGet(Next,XRT_STR_LITERAL("items"));
    uint64 Now=(uint64)MdoUtcUs();
    bool Ok=false;
    for (size_t i=0;i<xrtValueCount(Items);++i) {
        xvalue* Row=xrtValueArrayGet(Items,i);
        cstr Run=SdkField(Row,"run_id");
        if (!Run || strcmp(Run,Item->Id)) continue;
        cstr Previous=SdkField(Row,"state");
        if (!Previous || Item->Attempts!=MdoServiceNumber(Row,"attempts")) break;
        if (!Attempts && !strcmp(State,"retrying") && strcmp(Previous,"failed") && strcmp(Previous,"delivered")) break;
        Ok=SdkPut(Row,"state",State) && SdkPutUInt(Row,"attempts",Attempts) &&
            SdkPutUInt(Row,"http_status",Code) && SdkPutUInt(Row,"updated_at",Now) &&
            SdkPutUInt(Row,"next_at",Delay ? Now+Delay : 0u) &&
            (!Item->Status[0] || SdkPut(Row,"status",Item->Status)) && MdoHookSave(Next);
        break;
    }
    xrtValueRelease(Next);
    xrtMutexUnlock(g_MdoAccess.Outbox);
    return Ok;
}

static void MdoHookDelay(const MdoDelivery* Item)
{
    /* Polling an unfinished run need not rewrite storage. */
    if (!xrtMutexLock(g_MdoAccess.Outbox)) return;
    xvalue* Items=MdoHookItems();
    for (size_t i=0;i<xrtValueCount(Items);++i) {
        xvalue* Row=xrtValueArrayGet(Items,i);
        cstr Id=SdkField(Row,"run_id");
        if (Id && !strcmp(Id,Item->Id)) {
            (void)SdkPutUInt(Row,"next_at",(uint64)MdoUtcUs()+1000000u);
            break;
        }
    }
    xrtMutexUnlock(g_MdoAccess.Outbox);
}

/* Fetch a fresh consent snapshot under the app stripe. Release all locks
 * and leases before DNS, TLS or a socket write. */
static bool MdoHookTerminal(MdoDelivery* Item, bool* Retire)
{
    xvalue *Job=NULL,*View=NULL;
    MdoServiceTransaction T={0};
    MdoServicePrincipal P={0};
    MdoOperationFailure F={0};
    uint64 Native=0;
    bool Ok=MdoServiceJobRead(Item->Id,false,&Job) && Job;
    if (Ok) {
        Ok=MdoServiceGrant(Item->App,SdkField(Job,"key_id"),MdoServiceNumber(Job,"policy"),false,&P) &&
            !strcmp(P.Webhook,Item->Target);
        if (!Ok) *Retire=true;
    }
    if (Ok) {
        Ok=MdoServiceBeginEx(true,&T,&P,MDO_SERVICE_SUBMIT,false,false,&F) &&
            MdoServiceRunRead(&T,Item->Id,&View,&Native,&F);
        if (F.Status==404 || F.Status==403) *Retire=true;
    }
    cstr State=SdkField(View,"status");
    Ok=Ok && State && MdoServiceBool(View,"terminal");
    if (Ok && strcmp(State,"succeeded") && strcmp(State,"cancelled") && strcmp(State,"failed")) {
        *Retire=true;
        Ok=false;
    }
    if (Ok) snprintf(Item->Status,sizeof(Item->Status),"%s",State);
    xrtValueRelease(Job);
    xrtValueRelease(View);
    MdoServiceEnd(&T);
    return Ok;
}

static void MdoHookAttempt(MdoDelivery* Item)
{
    char Url[769]={0}, Ref[71]={0};
    if (!xrtMutexLock(g_MdoAccess.Lock)) return;
    const xvalue* App=MdoAccessFind(g_MdoAccess.Config,"applications",Item->App);
    bool Enabled=MdoServiceBool(g_MdoAccess.Config,"enabled") && !g_MdoAccess.StartupError && !g_MdoAccess.Moved;
    cstr Hook=SdkField(App,"webhook_id");
    bool Current=Hook && !strcmp(Hook,Item->Target) && MdoServiceBool(App,"enabled");
    uint64 Owner=MdoServiceNumber(App,"owner");
    if (Current) {
        snprintf(Url,sizeof(Url),"%s",SdkField(App,"webhook_url"));
        snprintf(Ref,sizeof(Ref),"%s",SdkField(App,"webhook_ref"));
    }
    xrtMutexUnlock(g_MdoAccess.Lock);
    if (!Enabled || (Current && MdoAccountMemberIdentity()!=Owner)) { MdoHookDelay(Item); return; }
    bool Retire=!Current;
    if (!Current || !MdoHookTerminal(Item,&Retire)) {
        if (Retire) MdoHookUpdate(Item,"retired",Item->Attempts,0u,0u);
        else MdoHookDelay(Item);
        return;
    }
    char Body[256];
    snprintf(Body,sizeof(Body),"{\"type\":\"run.terminal\",\"app_id\":\"%s\",\"run_id\":\"%s\",\"status\":\"%s\"}",
        Item->App,Item->Id,Item->Status);
    /* If the process dies during delivery the receiver may already have
     * accepted it. Persist a retry delay first and keep the same event ID. */
    if (!MdoHookUpdate(Item,"sending",Item->Attempts,5000000u,0)) {
        MdoHookDelay(Item);
        return;
    }
    char* Key=NULL;
    uint16 Status=0;
    if (MdoSecretResolve(xrtStrView(Ref),64u,&Key) && MdoServiceHexId(Key,64))
        Status=MdoServiceDeliver(g_MdoAccess.Engine,g_MdoAccess.Cancel,Url,Key,Item->Id,Body);
    MdoSecretRelease(&Key);
    if (xrtCancelRequested(g_MdoAccess.Cancel)) return;
    bool Delivered=Status>=200 && Status<300;
    uint64 Attempts=Item->Attempts+1u;
    bool Retry=!Delivered && Attempts<10u && (!Status || Status==408 || Status==429 || Status>=500);
    uint64 Delay=Retry ? UINT64_C(1000000)<<(Attempts-1u) : 0;
    if (!MdoHookUpdate(Item,Delivered ? "delivered" : Retry ? "retrying" : "failed",Attempts,Delay,Status))
        MdoHookDelay(Item);
}

static int32 MdoHookWorker(void* Ignored)
{
    (void)Ignored;
    while (!xrtCancelRequested(g_MdoAccess.Cancel)) {
        MdoDelivery Item={0};
        if (MdoHookNext(&Item)) MdoHookAttempt(&Item);
        else xrtSleep(200);
        xrtClearError();
    }
    return 0;
}

static bool MdoHookStart(void)
{
    if (g_MdoAccess.Worker) return true;
    if (!g_MdoAccess.Cancel) g_MdoAccess.Cancel=xrtCancelCreate();
    if (g_MdoAccess.Cancel && g_MdoAccess.Outbox)
        g_MdoAccess.Worker=xrtThreadCreate(MdoHookWorker,NULL,0u);
    return g_MdoAccess.Worker!=NULL;
}

void MdoServiceHookStop(void)
{
    if (g_MdoAccess.Cancel) xrtCancelRequest(g_MdoAccess.Cancel);
    if (g_MdoAccess.Worker) {
        xrtThreadWait(g_MdoAccess.Worker);
        xrtThreadDestroy(g_MdoAccess.Worker);
        g_MdoAccess.Worker=NULL;
    }
}

static bool MdoServiceDeliveries(const xvalue* Input, xvalue** Result, MdoOperationFailure* F)
{
    MdoServicePrincipal P;
    cstr App=SdkField(Input,"app_id"), Id=SdkField(Input,"run_id");
    bool Retry=!strcmp(SdkField(Input,"action"),"redeliver");
    if (!MdoServiceFields(Input, Retry ? "action app_id revision run_id confirm" : "action app_id revision") ||
        (Retry && (!MdoServiceHexId(Id,32) || !MdoServiceBool(Input,"confirm"))))
        return MdoServiceInvalid(F,"Confirm the original event ID");
    if (!MdoServiceLocalApp(App,MdoServiceNumber(Input,"revision"),&P,F)) return false;
    if (!g_MdoAccess.Outbox || !xrtMutexLock(g_MdoAccess.Outbox)) return MdoServiceUnavailable(F);
    xvalue* Items=MdoHookItems();
    xvalue* Rows=xrtValueArray();
    *Result=xrtValueObject();
    bool Ok=Items && Rows && *Result;
    MdoDelivery Item={0};
    bool Found=false;
    for (size_t i=xrtValueCount(Items);Ok && i>0;--i) {
        const xvalue* Row=xrtValueArrayGet(Items,i-1);
        if (!MdoHookRead(Row,&Item) || strcmp(Item.App,App)) continue;
        if (!Retry) {
            Ok=xrtValueArrayAppendNew(Rows,xrtValueDeepClone(Row));
            continue;
        }
        if (strcmp(Id,Item.Id) || strcmp(Item.Target,P.Webhook)) continue;
        cstr State=SdkField(Row,"state");
        Found=!strcmp(State,"failed") || !strcmp(State,"delivered");
        break;
    }
    xrtMutexUnlock(g_MdoAccess.Outbox);
    if (Ok && Retry) {
        if (!Found) Ok=MdoOperationFail(F,409,"delivery_unavailable","Review this target and event state");
        else Ok=MdoHookUpdate(&Item,"retrying",0,0,0);
    }
    Ok=Ok && xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Rows);
    xrtValueRelease(Rows);
    if (!Ok) {
        xrtValueRelease(*Result); *Result=NULL;
        if (!F->Status) MdoServiceUnavailable(F);
    }
    return Ok;
}

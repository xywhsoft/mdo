#include <stdio.h>
#include <string.h>
#include "sessions.h"
#include "../../include/mdo/modules.h"
#include "../../include/mdo/secrets.h"
#include "../../include/mdo/account.h"
#include "../../include/mdo/projects.h"

#define MDO_SERVICE_ACCESS_PATH "service/private/access.json"
#define MDO_SERVICE_ACCESS_LIMIT (512u * 1024u)
#define MDO_SERVICE_APP_LIMIT 64u
#define MDO_SERVICE_KEY_LIMIT 512u

#define MDO_SERVICE_DEFAULT_RPM 600u
typedef struct MdoRequestBucket {
    char Application[33];
    uint64 Updated, Credits;
    uint32 Rate;
} MdoRequestBucket;

typedef struct MdoServiceAccess {
    xmutex* Lock;
    xmutex* Audit;
    xmutex* Outbox;
    xthread* Worker;
    xcancel* Cancel;
    xvalue* Deliveries;
    size_t Scan;
    xatomic32 AuditErrors, Unauthorized, Throttled;
    xvalue* Config;
    bool Moved, StartupError;
    xnetengine* Engine;
    MdoRequestBucket Buckets[MDO_SERVICE_APP_LIMIT];
} MdoServiceAccess;

static MdoServiceAccess g_MdoAccess;

static xvalue* MdoAccessFind(const xvalue* Config, cstr Table, cstr Id)
{
    if (!MdoServiceHexId(Id, 32)) return NULL;
    const xvalue* Rows = SdkGet(Config, Table);
    for (size_t i = 0; i < xrtValueCount(Rows); ++i) {
        xvalue* Row = xrtValueArrayGet(Rows, i);
        cstr Name = SdkField(Row, "id");
        if (Name && !strcmp(Id, Name)) return Row;
    }
    return NULL;
}

#include "webhook_admin.inc.c"

static const char* const MdoAccessScopes[] = {"read", "submit", "answer", "cancel", "files", "execute"};

static uint32 MdoAccessMask(const xvalue* Scopes)
{
    uint32 Mask = 0;
    if (xrtValueType(Scopes) != XVALUE_ARRAY) return 0;
    for (size_t i = 0; i < xrtValueCount(Scopes); ++i) {
        cstr Name = SdkText(xrtValueArrayGet(Scopes, i));
        uint32 Bit = 0;
        for (size_t j = 0; Name && j < sizeof(MdoAccessScopes)/sizeof(*MdoAccessScopes); ++j)
            if (!strcmp(Name, MdoAccessScopes[j])) Bit = 1u << j;
        if (!Bit || (Mask & Bit)) return 0;
        Mask |= Bit;
    }
    return Mask;
}

/* Only an explicit opt-out on a non-executing application is effective.
 * Check the full application grant, including for narrow keys and shares. */
static bool MdoAccessCaptureBaseline(const xvalue* App)
{
    bool Capture=true;
    return !xrtValueGetBool(SdkGet(App,"capture_git_baseline"),&Capture) || Capture ||
        (MdoAccessMask(SdkGet(App,"scopes")) & MDO_SERVICE_EXECUTE);
}

bool MdoServiceAgentAvailable(cstr Id)
{
    MdoModuleCatalog* Catalog = MdoModuleCatalogSnapshot();
    MdoModuleAgentInfo Info = {.Size=sizeof(Info)};
    bool Ok = Catalog && Id && MdoModuleCatalogAgentFind(Catalog,Id,&Info) &&
        (Info.Flags & MDO_AGENT_MAIN) && !strcmp(Id,Info.Id);
    MdoModuleCatalogRelease(Catalog);
    return Ok;
}

/* Older grants have only a default. Never expand an absent list to the catalog. */
static bool MdoAccessAgentList(const xvalue* List, cstr Default, bool CheckInstalled)
{
    if (!MdoServiceText(Default,MDO_SESSION_IDENTITY_CAPACITY-1u)) return false;
    if (!List) return !CheckInstalled || MdoServiceAgentAvailable(Default);
    if (xrtValueType(List)!=XVALUE_ARRAY || xrtValueCount(List)>MDO_SERVICE_AGENT_LIMIT) return false;
    bool Found=false;
    for (size_t i=0; i<xrtValueCount(List); ++i) {
        cstr Id=SdkText(xrtValueArrayGet(List,i));
        if (!MdoServiceText(Id,MDO_SESSION_IDENTITY_CAPACITY-1u) ||
            (CheckInstalled && !MdoServiceAgentAvailable(Id))) return false;
        for (size_t j=0;j<i;++j)
            if (!strcmp(Id,SdkText(xrtValueArrayGet(List,j)))) return false;
        if (!strcmp(Default,Id)) Found=true;
    }
    return Found;
}

static bool MdoAccessSameAgents(const xvalue* A,const xvalue* B)
{
    if (A==B) return true;
    if (xrtValueCount(A)!=xrtValueCount(B)) return false;
    for (size_t i=0;i<xrtValueCount(A);++i)
        if (strcmp(SdkText(xrtValueArrayGet(A,i)),SdkText(xrtValueArrayGet(B,i)))) return false;
    return true;
}

static void MdoAccessAgents(const xvalue* App, MdoServicePrincipal* P)
{
    cstr Default=SdkField(App,"agent_id");
    const xvalue* List=SdkGet(App,"agent_ids");
    snprintf(P->Agent,sizeof(P->Agent),"%s",Default);
    P->AgentCount=List ? (uint32)xrtValueCount(List) : 1u;
    for (uint32 i=0;i<P->AgentCount;++i)
        snprintf(P->Agents[i],sizeof(P->Agents[i]),"%s",List ? SdkText(xrtValueArrayGet(List,i)) : Default);
}

bool MdoServiceAgentAllowed(const MdoServicePrincipal* P,cstr Id)
{
    for (uint32 i=0;Id && i<P->AgentCount;++i)
        if (!strcmp(Id,P->Agents[i])) return true;
    return false;
}

static bool MdoAccessLocation(char Location[65])
{
    MdoHomeSnapshot State = {.Size = sizeof(State)};
    xfileinfo Dir={0};
    bool Exists=false;
    if (!MdoHomeGetSnapshot(&State) || !State.Path ||
        !MdoServiceDigest(State.Path,strlen(State.Path),Location) ||
        !MdoHomeExternalStat("service/private",&Exists,&Dir)) return false;
    if (!Exists) return true; /* Fresh, still disabled. Do not create Home on read. */
    if (Dir.Type!=XFILE_TYPE_DIRECTORY || !(Dir.Available & XFILE_INFO_IDENTITY) || !Dir.Identity) return false;
    char Identity[100];
    snprintf(Identity,sizeof(Identity),"%s:%016llx:%016llx",Location,
        (unsigned long long)Dir.Device,(unsigned long long)Dir.Identity);
    return MdoServiceDigest(Identity,strlen(Identity),Location);
}

/* Bind the saved grants to this directory instance as well as its path.
 * A restored copy at the very same path must not automatically start. */
static bool MdoAccessBind(xvalue* Next,bool First)
{
    xroot Root=MdoHomeOpenStorageDirectory("service/private");
    char Location[65];
    if (!Root || !xrtRootClose(Root) || !MdoAccessLocation(Location)) return false;
    return First ? SdkPut(Next,"location",Location) : !strcmp(SdkField(Next,"location"),Location);
}

static xvalue* MdoAccessDefault(void)
{
    char Location[65];
    xvalue* Config = xrtValueObject();
    if (Config && MdoAccessLocation(Location) &&
        SdkPutUInt(Config, "schema", 1u) && SdkPutUInt(Config, "revision", 1u) &&
        SdkPut(Config, "location", Location) && MdoServicePutBool(Config, "enabled", false) &&
        SdkPut(Config, "address", "127.0.0.1") && SdkPutUInt(Config, "port", 5391u) &&
        xrtValueObjectSetNew(Config, XRT_STR_LITERAL("applications"), xrtValueArray()) &&
        xrtValueObjectSetNew(Config, XRT_STR_LITERAL("keys"), xrtValueArray())) return Config;
    xrtValueRelease(Config);
    return NULL;
}

static bool MdoAccessValid(const xvalue* Config)
{
    uint64 Revision = MdoServiceNumber(Config, "revision"), Port = MdoServiceNumber(Config, "port");
    const xvalue* Apps = SdkGet(Config, "applications"), *Keys = SdkGet(Config, "keys");
    bool Enabled;
    cstr Address = SdkField(Config, "address");
    if (!Config || MdoServiceNumber(Config, "schema") != 1u ||
        !Revision || Revision >= UINT64_C(9007199254740991) ||
        !xrtValueGetBool(SdkGet(Config, "enabled"), &Enabled) ||
        !Address || !Port || Port > 65535u || !MdoServiceNetworkValid(Config) ||
        !MdoServiceHexId(SdkField(Config, "location"), 64) ||
        xrtValueType(Apps) != XVALUE_ARRAY || xrtValueCount(Apps) > MDO_SERVICE_APP_LIMIT ||
        xrtValueType(Keys) != XVALUE_ARRAY || xrtValueCount(Keys) > MDO_SERVICE_KEY_LIMIT) return false;
    for (size_t i = 0; i < xrtValueCount(Apps); ++i) {
        const xvalue* App = xrtValueArrayGet(Apps, i);
        uint64 Owner, Created;
        bool Capture;
        if (MdoAccessFind(Config, "applications", SdkField(App, "id")) != App ||
            !MdoHookConfig(App) || !MdoServiceText(SdkField(App, "name"), 96u) ||
            !SdkUInt(SdkGet(App, "owner"), &Owner) || !SdkUInt(SdkGet(App, "project_created"), &Created) ||
            !xrtValueGetBool(SdkGet(App, "enabled"), &Enabled) ||
            (SdkGet(App,"capture_git_baseline") && !xrtValueGetBool(SdkGet(App,"capture_git_baseline"),&Capture)) ||
            !MdoServiceNumber(App, "policy") || !MdoAccessMask(SdkGet(App, "scopes")) ||
            !MdoServiceText(SdkField(App, "project_id"), MDO_PROJECT_ID_CAPACITY-1u) ||
            !MdoServiceText(SdkField(App, "model_id"), MDO_SESSION_IDENTITY_CAPACITY-1u) ||
            !MdoAccessAgentList(SdkGet(App,"agent_ids"),SdkField(App,"agent_id"),false) ||
            (SdkGet(App,"requests_per_minute") && (!MdoServiceNumber(App,"requests_per_minute") ||
                MdoServiceNumber(App,"requests_per_minute")>6000u)) ||
            !MdoServiceNumber(App, "max_active") || MdoServiceNumber(App, "max_active") > 16u ||
            !MdoServiceNumber(App, "max_pending") || MdoServiceNumber(App, "max_pending") > 1000u) return false;
    }
    for (size_t i = 0; i < xrtValueCount(Keys); ++i) {
        const xvalue* Key = xrtValueArrayGet(Keys, i);
        uint64 Expiry;
        if (MdoAccessFind(Config, "keys", SdkField(Key, "id")) != Key ||
            !MdoAccessFind(Config, "applications", SdkField(Key, "app_id")) ||
            !MdoServiceText(SdkField(Key, "name"), 96u) ||
            !MdoAccessMask(SdkGet(Key, "scopes")) ||
            !xrtValueGetBool(SdkGet(Key, "revoked"), &Enabled) ||
            !SdkUInt(SdkGet(Key, "expires_at"), &Expiry) ||
            !MdoServiceHexId(SdkField(Key, "digest"), 64u)) return false;
    }
    return true;
}

#include "webhook_queue.inc.c"

bool MdoServiceAccessInit(xnetengine* Engine)
{
    if (g_MdoAccess.Lock) return g_MdoAccess.Config != NULL;
    g_MdoAccess.Lock = xrtMutexCreate();
    g_MdoAccess.Audit = xrtMutexCreate();
    g_MdoAccess.Outbox=xrtMutexCreate();
    xrtAtomic32Init(&g_MdoAccess.AuditErrors, 0u);
    xrtAtomic32Init(&g_MdoAccess.Unauthorized, 0u);
    xrtAtomic32Init(&g_MdoAccess.Throttled, 0u);
    if (!g_MdoAccess.Lock || !g_MdoAccess.Audit || !g_MdoAccess.Outbox ||
        !MdoServiceResultsInit() || !MdoServiceLedgerInit()) return false;
    xvalue* Config = NULL;
    char Location[65];
    if (!MdoServiceRead(MDO_SERVICE_ACCESS_PATH, MDO_SERVICE_ACCESS_LIMIT, &Config)) return false;
    if (!Config) Config = MdoAccessDefault();
    if (!MdoAccessValid(Config) || !MdoAccessLocation(Location)) {
        xrtValueRelease(Config);
        return false;
    }
    g_MdoAccess.Moved = strcmp(Location, SdkField(Config, "location")) != 0;
    g_MdoAccess.Config = Config;
    g_MdoAccess.Engine = Engine;
    if (!g_MdoAccess.Moved && MdoServiceBool(Config, "enabled")) {
        MdoServiceServer* Server = MdoServicePrepare(Engine, Config);
        g_MdoAccess.StartupError = !Server;
        if (Server) MdoServicePublish(Server);
    }
    const xvalue* Apps=SdkGet(Config,"applications");
    for (size_t i=0; !g_MdoAccess.Moved && i<xrtValueCount(Apps); ++i)
        if (SdkField(xrtValueArrayGet(Apps,i),"webhook_id")) { (void)MdoHookStart(); break; }
    return true;
}

void MdoServiceAccessUnit(void)
{
    MdoServiceHookStop();
    if (g_MdoAccess.Cancel) xrtCancelDestroy(g_MdoAccess.Cancel);
    if (g_MdoAccess.Outbox) xrtMutexDestroy(g_MdoAccess.Outbox);
    xrtValueRelease(g_MdoAccess.Deliveries);
    MdoServiceLedgerUnit();
    MdoServiceResultsUnit();
    if (g_MdoAccess.Audit) xrtMutexDestroy(g_MdoAccess.Audit);
    xrtValueRelease(g_MdoAccess.Config);
    if (g_MdoAccess.Lock) xrtMutexDestroy(g_MdoAccess.Lock);
    memset(&g_MdoAccess, 0, sizeof(g_MdoAccess));
}

static bool MdoAccessKeyLive(const xvalue* Key)
{
    uint64 Expiry = MdoServiceNumber(Key, "expires_at");
    return Key && !MdoServiceBool(Key, "revoked") && (!Expiry || (uint64)MdoUtcUs()/1000000u < Expiry);
}

static bool MdoAccessInvalidCredential(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 401u, "invalid_key", "A valid service key is required");
}

static bool MdoAccessEqual(cstr Left, cstr Right)
{
    volatile unsigned char Difference = 0u;
    for (size_t i = 0; i < 64u; ++i) Difference |= (unsigned char)(Left[i] ^ Right[i]);
    return Difference == 0u;
}

static bool MdoAccessPrincipal(const xvalue* Key, uint64 Owner, MdoServicePrincipal* Out)
{
    const xvalue* App = MdoAccessFind(g_MdoAccess.Config, "applications", SdkField(Key, "app_id"));
    if (g_MdoAccess.Moved || !App || !MdoServiceBool(App, "enabled") || !MdoAccessKeyLive(Key) ||
        Owner != MdoServiceNumber(App, "owner")) return false;
    Out->Rate=(uint32)MdoServiceNumber(App,"requests_per_minute");
    if (!Out->Rate) Out->Rate=MDO_SERVICE_DEFAULT_RPM;
    Out->Owner = Owner;
    Out->Scopes = MdoAccessMask(SdkGet(App, "scopes")) & MdoAccessMask(SdkGet(Key, "scopes"));
    cstr Webhook=SdkField(App,"webhook_id");
    Out->Webhook[0]=0;
    if (Webhook) memcpy(Out->Webhook,Webhook,33);
    Out->Dispatch=MdoServiceNumber(g_MdoAccess.Config,"dispatch");
    Out->Policy = MdoServiceNumber(App, "policy");
    Out->ProjectCreated = MdoServiceNumber(App, "project_created");
    Out->ActiveLimit = (uint32)MdoServiceNumber(App, "max_active");
    Out->QueueLimit = (uint32)MdoServiceNumber(App, "max_pending");
    snprintf(Out->Application, sizeof(Out->Application), "%s", SdkField(App, "id"));
    snprintf(Out->Project, sizeof(Out->Project), "%s", SdkField(App, "project_id"));
    snprintf(Out->Model, sizeof(Out->Model), "%s", SdkField(App, "model_id"));
    MdoAccessAgents(App,Out);
    snprintf(Out->Key, sizeof(Out->Key), "%s", SdkField(Key, "id"));
    return true;
}

/* One minute of credits at most, shared across all keys of an application.
 * Integer microseconds preserve partial refills even under rapid polling. */
static bool MdoAccessTakeCredit(const MdoServicePrincipal* P)
{
    const uint64 Unit=60000000u;
    uint64 Now=MdoMonotonicUs(), Capacity=P->Rate*Unit;
    for (size_t i=0;i<MDO_SERVICE_APP_LIMIT;++i) {
        MdoRequestBucket* B=&g_MdoAccess.Buckets[i];
        if (!B->Application[0]) {
            memcpy(B->Application,P->Application,33);
            B->Updated=Now;
            B->Credits=Capacity;
            B->Rate=P->Rate;
        }
        if (strcmp(B->Application,P->Application)) continue;
        uint64 Delta=Now>=B->Updated ? Now-B->Updated : 0;
        B->Updated=Now;
        B->Credits+=B->Rate*(Delta>Unit ? Unit : Delta);
        B->Rate=P->Rate;
        if (B->Credits>Capacity) B->Credits=Capacity;
        if (B->Credits<Unit) return false;
        B->Credits-=Unit;
        return true;
    }
    return false;
}

bool MdoServiceAuthenticate(xstrview Authorization, MdoServicePrincipal* Principal,
    MdoOperationFailure* Failure)
{
    /* Bearer mdo_<public id>_<256-bit random secret>. Only a digest is persisted. */
    char Id[33] = {0}, Digest[65];
    memset(Principal, 0, sizeof(*Principal));
    if (Authorization.Size != 108u || memcmp(Authorization.Data, "Bearer mdo_", 11u) ||
        Authorization.Data[43] != '_' || memchr(Authorization.Data, 0, Authorization.Size) ||
        !MdoServiceDigest(Authorization.Data+7, 101u, Digest)) return MdoAccessInvalidCredential(Failure);
    memcpy(Id, Authorization.Data+11, 32u);
    uint64 Owner = MdoAccountMemberIdentity();
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return MdoServiceUnavailable(Failure);
    xvalue* Key = MdoAccessFind(g_MdoAccess.Config, "keys", Id);
    bool Ok = MdoServiceBool(g_MdoAccess.Config,"enabled") && Key && MdoAccessEqual(SdkField(Key, "digest"), Digest) &&
        MdoAccessPrincipal(Key, Owner, Principal);
    bool Limited=Ok && !MdoAccessTakeCredit(Principal);
    if (Ok && !Limited) (void)SdkPutUInt(Key, "last_used_at", (uint64)MdoUtcUs()/1000000u);
    xrtMutexUnlock(g_MdoAccess.Lock);
    xrtSecureZero(Digest, sizeof(Digest));
    if (Limited) return MdoOperationFail(Failure,429,"rate_limited","Application request rate exceeded");
    return Ok || MdoAccessInvalidCredential(Failure);
}

bool MdoServiceGrant(cstr Application, cstr Key, uint64 Policy, bool Starting, MdoServicePrincipal* P)
{
    if (!MdoServiceHexId(Application, 32) || !MdoServiceHexId(Key, 32)) return false;
    uint64 Owner = MdoAccountMemberIdentity();
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return false;
    bool Ok = (!Starting || MdoServiceBool(g_MdoAccess.Config,"enabled")) &&
        MdoAccessPrincipal(MdoAccessFind(g_MdoAccess.Config, "keys", Key), Owner, P) &&
        !strcmp(P->Application, Application) && P->Policy == Policy && (P->Scopes & MDO_SERVICE_SUBMIT);
    xrtMutexUnlock(g_MdoAccess.Lock);
    return Ok;
}

bool MdoServiceReauthorize(cstr Application, cstr Key, uint64 Policy, MdoServicePrincipal* P)
{
    return MdoServiceGrant(Application,Key,Policy,true,P);
}

/* Disable is a durable barrier even if the listener is immediately reopened. */
bool MdoServiceDispatchOpen(const xvalue* Job)
{
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return false;
    bool Open=MdoServiceBool(g_MdoAccess.Config,"enabled") && !g_MdoAccess.Moved &&
        !g_MdoAccess.StartupError &&
        MdoServiceNumber(Job,"dispatch")==MdoServiceNumber(g_MdoAccess.Config,"dispatch");
    xrtMutexUnlock(g_MdoAccess.Lock);
    return Open;
}

bool MdoServiceAllowed(const MdoServicePrincipal* Principal, uint32 Scope)
{
    uint64 Owner = MdoAccountMemberIdentity();
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return false;
    MdoServicePrincipal Now = {0};
    bool Ok = MdoServiceBool(g_MdoAccess.Config,"enabled") &&
        MdoAccessPrincipal(MdoAccessFind(g_MdoAccess.Config, "keys", Principal->Key), Owner, &Now) &&
        !strcmp(Principal->Application, Now.Application) && Principal->Owner == Now.Owner &&
        Principal->Policy == Now.Policy && (Principal->Scopes & Now.Scopes & Scope) == Scope;
    xrtMutexUnlock(g_MdoAccess.Lock);
    return Ok;
}

/* Snapshot this creation preference after acquiring the application stripe.
 * Changes do not invalidate the policy of previously admitted jobs. */
bool MdoServiceSkipGitBaseline(const MdoServicePrincipal* P)
{
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return false;
    const xvalue* App=MdoAccessFind(g_MdoAccess.Config,"applications",P->Application);
    bool Skip=App && !g_MdoAccess.Moved && P->Owner==MdoServiceNumber(App,"owner") &&
        !MdoAccessCaptureBaseline(App);
    xrtMutexUnlock(g_MdoAccess.Lock);
    return Skip;
}

#include "audit.inc.c"
#include "admin.inc.c"

bool MdoServiceIdentity(const MdoServicePrincipal* P, xvalue** Result, MdoOperationFailure* Failure)
{
    xvalue* Data = xrtValueObject();
    xvalue* Scopes = xrtValueArray();
    bool Ok = Data && Scopes;
    for (size_t i = 0; Ok && i < sizeof(MdoAccessScopes)/sizeof(*MdoAccessScopes); ++i)
        if (P->Scopes & (1u << i)) Ok = xrtValueArrayAppendNew(Scopes, SdkString(MdoAccessScopes[i]));
    Ok = Ok && SdkPut(Data, "app_id", P->Application) && SdkPut(Data, "key_id", P->Key) &&
        SdkPut(Data, "version", "v1") && SdkPut(Data, "project_id", P->Project) &&
        SdkPut(Data, "model_id", P->Model) && SdkPut(Data, "agent_id", P->Agent) &&
        SdkPutUInt(Data,"requests_per_minute",P->Rate) &&
        SdkPutUInt(Data, "max_active", P->ActiveLimit) && SdkPutUInt(Data, "max_pending", P->QueueLimit) &&
        xrtValueObjectSet(Data, XRT_STR_LITERAL("scopes"), Scopes);
    xrtValueRelease(Scopes);
    if (!Ok) { xrtValueRelease(Data); return MdoServiceUnavailable(Failure); }
    *Result = Data;
    return true;
}

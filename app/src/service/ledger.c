#include <string.h>
#include <stdio.h>
#include "ledger.h"

#define MDO_SERVICE_STRIPES 16u
#define MDO_SERVICE_INTENT_LIMIT 8192u
static xmutex* g_MdoServiceStripes[MDO_SERVICE_STRIPES];
/* One slot per existing mutex. The quota covers raw and decoded data across
 * all slots, including allocations retained by readers on other threads. */
#define MDO_BINDING_CACHE_BYTES (24u * 1024u * 1024u)
static xallocationbudget* g_MdoBindingBudget;
static MdoBindingCache g_MdoBindings[MDO_SERVICE_STRIPES];

void MdoServiceLedgerUnit(void)
{
    for (size_t i=0; i<MDO_SERVICE_STRIPES; ++i) {
        MdoBindingCacheClear(&g_MdoBindings[i]);
        g_MdoBindings[i].Budget=NULL;
        if (g_MdoServiceStripes[i]) xrtMutexDestroy(g_MdoServiceStripes[i]);
        g_MdoServiceStripes[i] = NULL;
    }
    if (g_MdoBindingBudget) xrtAllocationBudgetFree(g_MdoBindingBudget);
    g_MdoBindingBudget=NULL;
}

bool MdoServiceLedgerInit(void)
{
    if (!xrtAllocationBudgetCreate(MDO_BINDING_CACHE_BYTES,&g_MdoBindingBudget)) xrtClearError();
    for (size_t i=0; i<MDO_SERVICE_STRIPES; ++i) {
        g_MdoBindings[i].Budget=g_MdoBindingBudget;
        if (!(g_MdoServiceStripes[i] = xrtMutexCreate())) {
            MdoServiceLedgerUnit();
            return false;
        }
    }
    return true;
}

bool MdoServiceMissing(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 404u, "resource_not_found", "The resource is not available");
}

void MdoServiceEnd(MdoServiceTransaction* T)
{
    xrtValueRelease(T->Sessions);
    xrtValueRelease(T->Intent);
    xrtValueRelease(T->Pending);
    xrtFree(T->Combined);
    if (T->Stripe) xrtMutexUnlock(T->Stripe);
    MdoMutationLeave(&T->Guard);
    memset(T, 0, sizeof(*T));
}

bool MdoServiceBeginEx(bool Try, MdoServiceTransaction* T, const MdoServicePrincipal* P,
    uint32 Required, bool Write, bool Stop, MdoOperationFailure* Failure)
{
    memset(T, 0, sizeof(*T));
    if ((P->Scopes & Required) != Required)
        return MdoOperationFail(Failure, 403u, "scope_required", "The application key does not grant this operation");
    if (Write) {
        if (!MdoMutationEnter(&T->Guard, NULL, P->Project, Stop, Failure)) return false;
    } else if (!(T->Guard.Project = MdoOperationProjectLease(P->Project, Failure))) return false;
    unsigned char C = P->Application[0];
    size_t Stripe=(C >= 'a' ? C-'a'+10 : C-'0') % MDO_SERVICE_STRIPES;
    xmutex* Lock = g_MdoServiceStripes[Stripe];
    if (!Lock || !(Try ? xrtMutexTryLock(Lock) : xrtMutexLock(Lock))) {
        MdoServiceEnd(T);
        return MdoServiceUnavailable(Failure);
    }
    T->Stripe = Lock;
    T->Principal = P;
    T->Required=Required;
    MdoServicePrincipal Check;
    bool Local=!Required && !P->Key[0];
    bool Allowed=Local ? MdoServiceLocalApp(P->Application,P->Policy,&Check,Failure) &&
        P->Owner==Check.Owner : MdoServiceAllowed(P,Required);
    if (!Allowed || !MdoServiceProject(P, Failure)) {
        MdoServiceEnd(T);
        return Failure->Status ? false : MdoServiceMissing(Failure);
    }
    if (!Write && Required==MDO_SERVICE_READ) T->ReadCache=&g_MdoBindings[Stripe];
    return true;
}

bool MdoServiceBegin(MdoServiceTransaction* T, const MdoServicePrincipal* P,
    uint32 Required, bool Write, bool Stop, MdoOperationFailure* Failure)
{
    return MdoServiceBeginEx(false,T,P,Required,Write,Stop,Failure);
}

/* Canonicalize the accepted top-level fields. Resending with another wait
 * budget or a new key of the same application must not enqueue a new task. */
static bool MdoServiceFingerprint(const MdoServiceRequest* R, char Hash[65])
{
    xstrview Names[32];
    size_t Count = 0;
    if (xrtValueCount(R->Input) > 32u) return false;
    for (size_t i=0; i<xrtValueCount(R->Input); ++i) {
        xstrview Name;
        if (!xrtValueObjectAt(R->Input, i, &Name)) return false;
        if (xrtStrEqual(Name, XRT_STR_LITERAL("wait_ms"))) continue;
        size_t At = Count++;
        while (At && strcmp(Names[At-1].Data, Name.Data) > 0) {
            Names[At] = Names[At-1];
            --At;
        }
        Names[At] = Name;
    }
    xvalue* Value = xrtValueObject();
    bool Ok = Value && xrtValueObjectSetNew(Value, XRT_STR_LITERAL("$path"), xrtValueString(R->Target.Path));
    for (size_t i=0; Ok && i<Count; ++i)
        Ok = xrtValueObjectSet(Value, Names[i], xrtValueObjectGet(R->Input, Names[i]));
    size_t Size = 0;
    char* Json = Ok ? xrtJsonStringify(Value, false, &Size) : NULL;
    Ok = Json && MdoServiceDigest(Json, Size, Hash);
    if (Json) xrtSecureZero(Json, Size);
    xrtFree(Json);
    xrtValueRelease(Value);
    return Ok;
}

bool MdoServiceIntent(MdoServiceTransaction* T, MdoServiceRequest* R,
    cstr Operation, MdoOperationFailure* Failure)
{
    char Key[65], Hash[65];
    if (!MdoServiceDigest(R->Idempotency, strlen(R->Idempotency), Key) ||
        !MdoServiceFingerprint(R, Hash)) return MdoServiceUnavailable(Failure);
    snprintf(T->IntentPath, sizeof(T->IntentPath), "service/apps/%s/intents/%s/%s.json",
        T->Principal->Application, Operation, Key);
    if (!MdoServiceRead(T->IntentPath, MDO_SERVICE_INTENT_LIMIT, &T->Intent)) return MdoServiceUnavailable(Failure);
    if (T->Intent) {
        T->Repeated = true;
        cstr Existing = SdkField(T->Intent, "fingerprint");
        if (!MdoServiceHexId(Existing, 64)) return MdoServiceUnavailable(Failure);
        return !strcmp(Hash, Existing) || MdoOperationFail(Failure, 409u,
            "idempotency_conflict", "This idempotency key belongs to different input");
    }
    T->Intent = xrtValueObject();
    return T->Intent && SdkPut(T->Intent, "fingerprint", Hash) && SdkPut(T->Intent, "key_id", T->Principal->Key) &&
        (!T->Principal->Webhook[0] || SdkPut(T->Intent,"webhook_id",T->Principal->Webhook)) &&
        SdkPutUInt(T->Intent, "dispatch", T->Principal->Dispatch) &&
        SdkPutUInt(T->Intent, "policy", T->Principal->Policy) &&
        SdkPutUInt(T->Intent, "created_at", (uint64)MdoUtcUs());
}

bool MdoServiceSaveIntent(MdoServiceTransaction* T, MdoOperationFailure* Failure)
{
    return MdoServiceWrite(T->IntentPath, MDO_SERVICE_INTENT_LIMIT, T->Intent) || MdoServiceUnavailable(Failure);
}

xvalue* MdoServiceQuery(xstrview Query, cstr Allowed, MdoOperationFailure* Failure)
{
    xvalue* Fields = xrtValueObject();
    if (!Fields) { MdoServiceUnavailable(Failure); return NULL; }
    for (size_t i=0; i<Query.Size;) {
        size_t Start=i;
        while (i<Query.Size && Query.Data[i]!='=') ++i;
        if (i==Query.Size || Start==i) goto invalid;
        xstrview Key = xrtStrViewN(Query.Data+Start, i-Start);
        Start=++i;
        while (i<Query.Size && Query.Data[i]!='&') ++i;
        size_t Size=0;
        char* Text=(char*)xrtPercentDecodeNew(xrtStrViewN(Query.Data+Start, i-Start), &Size);
        bool Ok = Text && Size && !memchr(Text, 0, Size) && xrtUtf8Valid(xrtStrViewN(Text,Size), NULL) &&
            !xrtValueObjectGet(Fields, Key) &&
            xrtValueObjectSetNew(Fields, Key, xrtValueString(xrtStrViewN(Text,Size)));
        xrtFree(Text);
        if (!Ok) goto invalid;
        ++i;
    }
    if (MdoServiceFields(Fields, Allowed)) return Fields;
invalid:
    xrtValueRelease(Fields);
    MdoServiceInvalid(Failure, "Unsupported, duplicate or invalid query parameter");
    return NULL;
}

bool MdoServicePageLimit(const xvalue* Query, size_t* Limit, MdoOperationFailure* Failure)
{
    cstr Value = SdkField(Query, "limit");
    *Limit = 20u;
    if (!Value) return true;
    *Limit = 0;
    for (; *Value; ++Value) {
        if (*Value < '0' || *Value > '9' || (*Limit = *Limit*10u + *Value-'0') > 50u) break;
    }
    return (!*Value && *Limit) || MdoServiceInvalid(Failure, "Expected a page limit between 1 and 50");
}

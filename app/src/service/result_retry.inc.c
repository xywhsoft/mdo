/* A storage fault after model completion must never cause another execution.
 * The queue worker owns retries under its normal write admission. If the
 * process dies before persistence, the existing claim still blocks replay. */
#define MDO_PENDING_RESULTS 64u
#define MDO_PENDING_TEXT_BYTES (8u * 1024u * 1024u)

typedef struct MdoDeferredResult {
    char Id[33], App[33];
    xvalue* Result;
    char* Text;
    size_t Bytes;
    uint64 Next;
} MdoDeferredResult;

static struct {
    xmutex* Lock;
    xatomic32 Count;
    size_t Bytes, Cursor;
    MdoDeferredResult Items[MDO_PENDING_RESULTS];
} g_MdoResults;

bool MdoServiceResultsInit(void)
{
    xrtAtomic32Init(&g_MdoResults.Count,0);
    g_MdoResults.Lock=xrtMutexCreate();
    return g_MdoResults.Lock!=NULL;
}

static void MdoDeferredRelease(MdoDeferredResult* Item)
{
    if (Item->Text) xrtSecureZero(Item->Text,Item->Bytes);
    xrtFree(Item->Text);
    xrtValueRelease(Item->Result);
    memset(Item,0,sizeof(*Item));
}

void MdoServiceResultsUnit(void)
{
    for (size_t i=0;i<MDO_PENDING_RESULTS;++i) MdoDeferredRelease(&g_MdoResults.Items[i]);
    if (g_MdoResults.Lock) xrtMutexDestroy(g_MdoResults.Lock);
    memset(&g_MdoResults,0,sizeof(g_MdoResults));
}

static bool MdoResultText(cstr Id, cstr Text, size_t Bytes)
{
    char Path[128];
    snprintf(Path,sizeof(Path),"service/jobs/%s/output.txt",Id);
    return MdoHomeAtomicWrite(Path,Text,Bytes,false);
}

static void MdoDeferResult(const MdoServiceWork* Work,xvalue* Result,cstr Text)
{
    size_t Bytes=Text ? strlen(Text) : 0u;
    if (!g_MdoResults.Lock || !xrtMutexLock(g_MdoResults.Lock)) return;
    if (Bytes<=MDO_PENDING_TEXT_BYTES-g_MdoResults.Bytes) {
        for (size_t i=0;i<MDO_PENDING_RESULTS;++i) {
            MdoDeferredResult* Item=&g_MdoResults.Items[i];
            if (Item->Result) continue;
            if (Bytes) {
                Item->Text=xrtMalloc(Bytes);
                if (!Item->Text) break;
                memcpy(Item->Text,Text,Bytes);
            }
            Item->Bytes=Bytes;
            g_MdoResults.Bytes+=Bytes;
            memcpy(Item->Id,Work->Id,sizeof(Item->Id));
            memcpy(Item->App,Work->Application,sizeof(Item->App));
            Item->Result=xrtValueRetain(Result);
            Item->Next=MdoMonotonicUs()+500000u;
            xrtAtomic32FetchAdd(&g_MdoResults.Count,1u,XMEMORY_RELEASE);
            break;
        }
    }
    xrtMutexUnlock(g_MdoResults.Lock);
}

static bool MdoResultWaiting(cstr Id,xvalue** Record)
{
    if (!g_MdoResults.Lock || !xrtAtomic32Load(&g_MdoResults.Count,XMEMORY_ACQUIRE)) return true;
    if (!xrtMutexLock(g_MdoResults.Lock)) return false;
    bool Ok=true;
    for (size_t i=0;i<MDO_PENDING_RESULTS;++i) {
        const MdoDeferredResult* Item=&g_MdoResults.Items[i];
        if (Item->Result && !strcmp(Item->Id,Id)) {
            *Record=xrtValueObject();
            Ok=*Record && SdkPut(*Record,"status","waiting_service") &&
                SdkPut(*Record,"reason","result_storage") && MdoServicePutBool(*Record,"terminal",false);
            if (!Ok) { xrtValueRelease(*Record); *Record=NULL; }
            break;
        }
    }
    xrtMutexUnlock(g_MdoResults.Lock);
    return Ok;
}

/* At most one attempt per tick. No filesystem I/O under the results lock.
 * There is exactly one native dispatch thread and it stops before teardown. */
void MdoServiceRetryResult(void)
{
    if (!g_MdoResults.Lock || !xrtAtomic32Load(&g_MdoResults.Count,XMEMORY_ACQUIRE) ||
        !xrtMutexTryLock(g_MdoResults.Lock)) return;
    uint64 Now=MdoMonotonicUs();
    MdoDeferredResult* Item=NULL;
    for (size_t i=0;i<MDO_PENDING_RESULTS;++i) {
        size_t At=(g_MdoResults.Cursor+i)%MDO_PENDING_RESULTS;
        if (g_MdoResults.Items[At].Result && g_MdoResults.Items[At].Next<=Now) {
            Item=&g_MdoResults.Items[At];
            Item->Next=Now+1000000u;
            g_MdoResults.Cursor=(At+1u)%MDO_PENDING_RESULTS;
            break;
        }
    }
    xrtMutexUnlock(g_MdoResults.Lock);
    if (!Item) return;
    if ((Item->Bytes && !MdoResultText(Item->Id,Item->Text,Item->Bytes)) ||
        !MdoServiceJobWrite(Item->Id,true,Item->Result)) {
        xrtClearError();
        return;
    }
    MdoServiceAuditTerminal(Item->App,Item->Id,Item->Result);
    if (!xrtMutexLock(g_MdoResults.Lock)) return;
    g_MdoResults.Bytes-=Item->Bytes;
    MdoDeferredRelease(Item);
    xrtAtomic32FetchSub(&g_MdoResults.Count,1u,XMEMORY_RELEASE);
    xrtMutexUnlock(g_MdoResults.Lock);
}

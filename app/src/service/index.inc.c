/* The durable high water mark lives in pending.json under the same
 * application stripe. A page written without advancing it is invisible
 * and the next insert overwrites that slot. Pages contain IDs only. */
#define MDO_SERVICE_INDEX_SPAN 128u

static void MdoServiceIndexPath(const MdoServicePrincipal* P, uint64 At, char Path[144], char Slot[8])
{
    snprintf(Path,144,"service/apps/%s/runs/%llu.json",P->Application,
        (unsigned long long)(At/MDO_SERVICE_INDEX_SPAN));
    snprintf(Slot,8,"%u",(unsigned)(At%MDO_SERVICE_INDEX_SPAN));
}

static bool MdoServiceIndexInsert(const MdoServicePrincipal* P, uint64 At, cstr Id)
{
    char Path[144], Slot[8];
    MdoServiceIndexPath(P,At,Path,Slot);
    xvalue* Page=NULL;
    if (At%MDO_SERVICE_INDEX_SPAN && (!MdoServiceRead(Path,8192u,&Page) || !Page)) return false;
    if (!Page) Page=xrtValueObject();
    bool Ok=Page && SdkPut(Page,Slot,Id) && MdoServiceWrite(Path,8192u,Page);
    xrtValueRelease(Page);
    return Ok;
}

static bool MdoServiceDecimal(cstr Value, uint64* Number)
{
    if (!Value) return true;
    *Number=0;
    if (!*Value) return false;
    for (; *Value; ++Value) {
        if (*Value<'0' || *Value>'9') return false;
        uint64 Digit=(uint64)(*Value-'0');
        if (*Number>(UINT64_MAX-Digit)/10u) return false;
        *Number=*Number*10u+Digit;
    }
    return true;
}

static bool MdoServiceRunMatches(const xvalue* View, cstr Name, const xvalue* Query)
{
    cstr Wanted=SdkField(Query,Name);
    return !Wanted || (SdkField(View,Name) && !strcmp(Wanted,SdkField(View,Name)));
}

static bool MdoServiceIndexPage(MdoServiceTransaction* T, const xvalue* Query,
    xvalue** Result, MdoOperationFailure* Failure)
{
    char Path[144], Slot[8];
    snprintf(Path,sizeof(Path),"service/apps/%s/pending.json",T->Principal->Application);
    xvalue* Index=NULL;
    if (!MdoServiceRead(Path,MDO_SERVICE_PENDING_LIMIT,&Index)) return MdoServiceUnavailable(Failure);
    uint64 Total=MdoServiceNumber(Index,"total"), At=Total, Since=0u, Before=UINT64_MAX;
    xrtValueRelease(Index);
    size_t Limit;
    if (!MdoServicePageLimit(Query,&Limit,Failure) ||
        !MdoServiceDecimal(SdkField(Query,"cursor"),&At) || At>Total ||
        !MdoServiceDecimal(SdkField(Query,"since"),&Since) ||
        !MdoServiceDecimal(SdkField(Query,"before"),&Before) || Before<=Since)
        return MdoServiceInvalid(Failure,"Invalid cursor, page size or time window");
    xvalue* Items=xrtValueArray(), *Page=NULL;
    *Result=xrtValueObject();
    bool Ok=Items && *Result;
    for (size_t Scanned=0; Ok && At && Scanned<MDO_SERVICE_INDEX_SPAN && xrtValueCount(Items)<Limit; ++Scanned) {
        --At;
        MdoServiceIndexPath(T->Principal,At,Path,Slot);
        if (!Page || At%MDO_SERVICE_INDEX_SPAN==MDO_SERVICE_INDEX_SPAN-1u) {
            xrtValueRelease(Page); Page=NULL;
            if (!MdoServiceRead(Path,8192u,&Page) || !Page) { Ok=false; break; }
        }
        cstr Id=SdkField(Page,Slot);
        if (!MdoServiceHexId(Id,32u)) { Ok=false; break; }
        xvalue* View=NULL;
        uint64 Native;
        MdoOperationFailure Check={0};
        if (!MdoServiceRunRead(T,Id,&View,&Native,&Check)) {
            if (Check.Status!=404u && strcmp(Check.Code,"session_taken_over")) { *Failure=Check; Ok=false; }
        } else if (MdoServiceNumber(View,"created_at")>=Since && MdoServiceNumber(View,"created_at")<Before &&
            MdoServiceRunMatches(View,"status",Query) && MdoServiceRunMatches(View,"session_id",Query) &&
            MdoServiceRunMatches(View,"client_request_id",Query)) {
            xrtValueObjectRemove(View,XRT_STR_LITERAL("output"));
            Ok=xrtValueArrayAppend(Items,View);
        }
        xrtValueRelease(View);
    }
    if (Ok && At) {
        char Cursor[32];
        snprintf(Cursor,sizeof(Cursor),"%llu",(unsigned long long)At);
        Ok=SdkPut(*Result,"next_cursor",Cursor);
    }
    Ok=Ok && xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Items);
    xrtValueRelease(Items);
    xrtValueRelease(Page);
    return Ok;
}

bool MdoServiceListRuns(MdoServiceRequest* R, xvalue** Result, MdoOperationFailure* Failure)
{
    xvalue* Query=MdoServiceQuery(R->Target.Query,"cursor limit since before status session_id client_request_id",Failure);
    if (!Query) return false;
    MdoServiceTransaction T;
    bool Ok=MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_READ,false,false,Failure) &&
        MdoServiceIndexPage(&T,Query,Result,Failure);
    MdoServiceEnd(&T);
    xrtValueRelease(Query);
    return Ok;
}

/* Per-run status stream. The native queue and run snapshots remain the source
 * of truth. Observed transitions have durable cursors, never raw event bodies. */
#define MDO_EVENT_KEEP 64u
#define MDO_EVENT_BYTES 32768u
static xatomic32 g_MdoServiceEventStreams;

static bool MdoServiceEventWindow(MdoServiceRequest* R, cstr Id, xstrview After,
    xvalue** Page, size_t* Start, bool* Done, MdoOperationFailure* F)
{
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_READ,false,false,F)) return false;
    char Path[128];
    snprintf(Path,sizeof(Path),"service/jobs/%s/events.json",Id);
    uint64 Native;
    xvalue* Run=NULL;
    bool Ok=MdoServiceRunRead(&T,Id,&Run,&Native,F) && MdoServiceRead(Path,MDO_EVENT_BYTES,Page);
    if (Ok && !*Page) {
        *Page=xrtValueObject();
        Ok=*Page && xrtValueObjectSetNew(*Page,XRT_STR_LITERAL("items"),xrtValueArray());
    }
    xvalue* Items=*Page ? xrtValueObjectGet(*Page,XRT_STR_LITERAL("items")) : NULL;
    size_t Count=xrtValueCount(Items);
    cstr State=SdkField(Run,"status");
    const xvalue* Last=Count ? xrtValueArrayGet(Items,Count-1u) : NULL;
    cstr Previous=SdkField(Last,"status");
    Ok=Ok && State && xrtValueType(Items)==XVALUE_ARRAY && Count<=MDO_EVENT_KEEP && (!Count || Previous);
    *Start=0;
    for (size_t i=0; Ok && i<Count; ++i) {
        const xvalue* Row=xrtValueArrayGet(Items,i);
        cstr Cursor=SdkField(Row,"id"), Owner=SdkField(Row,"run_id");
        Ok=MdoServiceHexId(Cursor,32u) && Owner && !strcmp(Owner,Id);
        if (Ok && xrtStrEqual(After,xrtStrView(Cursor))) *Start=i+1u;
    }
    if (Ok && After.Size && !*Start)
        Ok=MdoOperationFail(F,410,"cursor_expired","Read the current run and messages before subscribing again");
    if (Ok) *Done=MdoServiceBool(Run,"terminal");
    if (Ok && (!Previous || strcmp(Previous,State))) {
        char Cursor[33];
        xvalue* Row=xrtValueObject();
        if (Count==MDO_EVENT_KEEP) {
            Ok=xrtValueArrayRemove(Items,0,1);
            if (*Start) --*Start;
        }
        Ok=Ok && Row && MdoServiceRandom(Cursor,16) && SdkPut(Row,"id",Cursor) &&
            SdkPut(Row,"run_id",Id) && SdkPut(Row,"status",State) &&
            MdoServicePutBool(Row,"terminal",*Done) &&
            SdkPutUInt(Row,"observed_at",(uint64)MdoUtcUs()) &&
            xrtValueArrayAppend(Items,Row) && MdoServiceWrite(Path,MDO_EVENT_BYTES,*Page);
        xrtValueRelease(Row);
    }
    xrtValueRelease(Run);
    MdoServiceEnd(&T);
    return Ok;
}

static bool MdoServiceEventSend(MdoServiceRequest* R, const xvalue* Row, char Cursor[33])
{
    cstr Id=SdkField(Row,"id");
    char Prefix[80];
    int N=snprintf(Prefix,sizeof(Prefix),"id: %s\nevent: run.status\ndata: ",Id);
    size_t Size=0;
    char* Json=xrtJsonStringify(Row,false,&Size);
    uint64 Deadline=MdoDeadlineAfterUs(2000000u);
    bool Ok=Json && N>0 && (size_t)N<sizeof(Prefix) &&
        MdoServiceSend(R->Connection,Prefix,(size_t)N,Deadline) &&
        MdoServiceSend(R->Connection,Json,Size,Deadline) && MdoServiceSend(R->Connection,"\n\n",2u,Deadline);
    xrtFree(Json);
    if (Ok) memcpy(Cursor,Id,33);
    return Ok;
}

static bool MdoServiceEventStream(MdoServiceRequest* R, cstr Id, MdoOperationFailure* F)
{
    const xhttpfield* Field=NULL;
    xhttpnext Next=xrtHttpFieldGetUnique(R->Head->Fields,R->Head->FieldCount,
        XRT_STR_LITERAL("Last-Event-ID"),&Field);
    if (Next!=XHTTP_NEXT_END && (Next!=XHTTP_NEXT_ITEM || !Field || !Field->Value.Size))
        return MdoServiceInvalid(F,"Supply at most one non-empty Last-Event-ID");
    xstrview After=Field ? Field->Value : (xstrview){0};
    char Cursor[33]={0};
    if (xrtAtomic32FetchAdd(&g_MdoServiceEventStreams,1u,XMEMORY_RELAXED)>=2u) {
        xrtAtomic32FetchSub(&g_MdoServiceEventStreams,1u,XMEMORY_RELAXED);
        return MdoOperationFail(F,429,"subscription_limit","Too many active subscriptions");
    }
    uint64 Ping=MdoDeadlineAfterUs(3000000u);
    bool Ok=true, Done=false;
    while (!Done && Ok && !xrtCancelRequested(R->Connection->Stop)) {
        size_t Index=0;
        xvalue* Page=NULL;
        Ok=MdoServiceEventWindow(R,Id,After,&Page,&Index,&Done,F);
        if (!Ok && R->Streaming) {
            /* Authorization or storage changed after headers. End with EOF
             * and let the next authenticated GET report the exact status. */
            xrtValueRelease(Page);
            Ok=true;
            break;
        }
        if (Ok && !R->Streaming) {
            char Head[384];
            int N=snprintf(Head,sizeof(Head),"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Cache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n"
                "X-Accel-Buffering: no\r\nX-Request-Id: %s\r\n\r\n: connected\n\n",R->RequestId);
            R->Streaming=true;
            Ok=N>0 && (size_t)N<sizeof(Head) && MdoServiceSend(R->Connection,Head,(size_t)N,
                MdoDeadlineAfterUs(2000000u));
        }
        const xvalue* Items=SdkGet(Page,"items");
        for (; Ok && Index<xrtValueCount(Items); ++Index) {
            Ok=MdoServiceEventSend(R,xrtValueArrayGet(Items,Index),Cursor);
            After=xrtStrView(Cursor);
        }
        xrtValueRelease(Page);
        if (Ok && !Done && MdoDeadlineExpired(Ping)) {
            Ok=MdoServiceSend(R->Connection,": ping\n\n",8u,MdoDeadlineAfterUs(2000000u));
            Ping=MdoDeadlineAfterUs(3000000u);
        }
        if (Ok && !Done) xrtSleep(250);
    }
    xrtAtomic32FetchSub(&g_MdoServiceEventStreams,1u,XMEMORY_RELAXED);
    R->Delivered=Ok;
    return R->Streaming || Ok;
}

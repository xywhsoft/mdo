/* Only fixed operation names, status, time, public IDs and counters enter
 * this log. Neither arbitrary paths nor JSON payloads are audit inputs. */
#define MDO_AUDIT_MAX (512u*1024u)

static bool MdoAuditPath(cstr App, char Path[128])
{
    if (!MdoServiceHexId(App,32)) return false;
    snprintf(Path,128,"service/apps/%s/activity.ndjson",App);
    return true;
}

static void MdoAuditAppend(cstr App, xvalue* Event)
{
    char Path[128];
    if (!Event || !MdoAuditPath(App,Path) || !g_MdoAccess.Audit) return;
    size_t Size=0;
    char* Bytes=SdkPutUInt(Event,"at",(uint64)MdoUtcUs()) ?
        xrtJsonStringify(Event,false,&Size) : NULL;
    if (!xrtMutexLock(g_MdoAccess.Audit)) { xrtFree(Bytes); return; }
    xfileinfo Info;
    bool Exists=false;
    bool Ok=Bytes && Size && Size<2048u && MdoHomeExternalStat(Path,&Exists,&Info) &&
        (!Exists || Info.Type==XFILE_TYPE_FILE);
    bool Rotate=Ok && Exists && Info.Size>MDO_AUDIT_MAX-Size-1u;
    if (Ok) {
        Bytes[Size]='\n';
        xfile File=MdoHomeOpenWrite(Path,XFILE_CREATE | (Rotate ? XFILE_TRUNCATE : XFILE_APPEND));
        Ok=File && xrtWriteFull(File,Bytes,Size+1u,NULL);
        if (File && !xrtClose(File)) Ok=false;
    }
    if (!Ok) xrtAtomic32FetchAdd(&g_MdoAccess.AuditErrors,1u,XMEMORY_RELAXED);
    xrtMutexUnlock(g_MdoAccess.Audit);
    xrtFree(Bytes);
    xrtClearError();
}

static void MdoAuditLocal(cstr App, cstr Action, cstr Key, cstr Session)
{
    if (!MdoServiceHexId(App,32)) return;
    xvalue* Row=xrtValueObject();
    if (Row && SdkPut(Row,"action",Action) && SdkPutUInt(Row,"status",200u) &&
        (!MdoServiceHexId(Key,32) || SdkPut(Row,"key_id",Key)) &&
        (!MdoServiceHexId(Session,32) || SdkPut(Row,"session_id",Session)))
        MdoAuditAppend(App,Row);
    xrtValueRelease(Row);
}

static cstr MdoAuditOperation(const MdoServiceRequest* R)
{
    xstrview Path=R->Target.Path;
    bool Get=R->Head->MethodCode==XHTTP_METHOD_GET;
    if (xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/runs"))) return Get ? "runs" : "submit";
    if (xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/sessions"))) return Get ? "sessions" : "create_session";
    if (xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/attachments"))) return "upload";
    char Id[33];
    xstrview Rest;
    if (MdoServiceRouteId(Path,"/service/v1/runs/",Id,&Rest)) {
        if (!Rest.Size) return "run";
        if (xrtStrEqual(Rest,XRT_STR_LITERAL("/cancel"))) return "cancel";
        if (xrtStrEqual(Rest,XRT_STR_LITERAL("/events"))) return "events";
        if (Rest.Size>=10u && !memcmp(Rest.Data,"/questions",10u)) return Get ? "questions" : "answer";
    }
    if (MdoServiceRouteId(Path,"/service/v1/artifacts/",Id,&Rest)) return "artifact";
    if (MdoServiceRouteId(Path,"/service/v1/sessions/",Id,&Rest)) return Rest.Size ? "messages" : "session";
    return "request";
}

void MdoServiceAuditRequest(const MdoServiceRequest* R, uint64 Started, uint16 Status,
    const xvalue* Result, const MdoOperationFailure* Failure)
{
    if (Failure->Status==429u) {
        xrtAtomic32FetchAdd(&g_MdoAccess.Throttled,1u,XMEMORY_RELAXED);
        return;
    }
    if (!R->Caller.Application[0]) {
        if (Failure->Status==401u) xrtAtomic32FetchAdd(&g_MdoAccess.Unauthorized,1u,XMEMORY_RELAXED);
        return;
    }
    xvalue* Row=xrtValueObject();
    cstr Id=SdkField(Result,"run_id"), Session=SdkField(Result,"session_id");
    if (Row && SdkPut(Row,"action",MdoAuditOperation(R)) &&
        SdkPut(Row,"request_id",R->RequestId) && SdkPut(Row,"key_id",R->Caller.Key) &&
        (!Id || !MdoServiceHexId(Id,32) || SdkPut(Row,"run_id",Id)) &&
        (!Session || !MdoServiceHexId(Session,32) || SdkPut(Row,"session_id",Session)) &&
        (!Failure->Status || SdkPut(Row,"code",Failure->Code)) &&
        SdkPutUInt(Row,"status",Failure->Status ? Failure->Status : Status) &&
        SdkPutUInt(Row,"elapsed_us",MdoMonotonicUs()-Started)) MdoAuditAppend(R->Caller.Application,Row);
    xrtValueRelease(Row);
}

void MdoServiceAuditTerminal(cstr App, cstr Id, const xvalue* Result)
{
    xvalue* Row=xrtValueObject();
    if (Row && SdkPut(Row,"action","terminal") && SdkPut(Row,"run_id",Id) &&
        SdkPut(Row,"state",SdkField(Result,"status")) &&
        xrtValueObjectSet(Row,XRT_STR_LITERAL("usage"),SdkGet(Result,"usage"))) MdoAuditAppend(App,Row);
    xrtValueRelease(Row);
}

static bool MdoAuditLoad(cstr App, char** Text, size_t* Size)
{
    char Path[128];
    if (!MdoAuditPath(App,Path) || !g_MdoAccess.Audit || !xrtMutexLock(g_MdoAccess.Audit)) return false;
    bool Exists=false;
    xfileinfo Info;
    bool Ok=MdoHomeExternalStat(Path,&Exists,&Info);
    if (Ok && Exists) {
        Ok=Info.Type==XFILE_TYPE_FILE && Info.Size<=MDO_AUDIT_MAX;
        if (Ok && Info.Size) {
            *Size=(size_t)Info.Size;
            *Text=xrtMalloc(*Size);
            xfile File=*Text ? MdoHomeOpenRead(Path) : NULL;
            Ok=File && xrtReadFull(File,*Text,*Size,NULL);
            if (File && !xrtClose(File)) Ok=false;
        }
    }
    xrtMutexUnlock(g_MdoAccess.Audit);
    return Ok;
}

static bool MdoAuditRecent(const xvalue* Input, xvalue** Result, MdoOperationFailure* F)
{
    MdoServicePrincipal P;
    if (!MdoServiceFields(Input,"action app_id revision errors_only run_id") ||
        (SdkGet(Input,"run_id") && !MdoServiceHexId(SdkField(Input,"run_id"),32)))
        return MdoServiceInvalid(F,"Invalid audit query");
    if (!MdoServiceLocalApp(SdkField(Input,"app_id"),MdoServiceNumber(Input,"revision"),&P,F)) return false;
    size_t End=0;
    char* Data=NULL;
    bool Errors=MdoServiceBool(Input,"errors_only");
    cstr Run=SdkField(Input,"run_id");
    xvalue* Rows=xrtValueArray();
    bool Ok=Rows && MdoAuditLoad(P.Application,&Data,&End);
    xjsonreadconfig Config;
    xrtJsonReadConfigInit(&Config);
    while (Ok && End && xrtValueCount(Rows)<50u) {
        while (End && Data[End-1]=='\n') --End;
        size_t Start=End;
        while (Start && Data[Start-1]!='\n') --Start;
        xvalue* Row=End-Start<2048u ? xrtJsonRead(xrtStrViewN(Data+Start,End-Start),&Config) : NULL;
        cstr State=SdkField(Row,"state"), Id=SdkField(Row,"run_id");
        if (Row && SdkField(Row,"action") && MdoServiceNumber(Row,"at") &&
            (!Errors || MdoServiceNumber(Row,"status")>=400 || (State && strcmp(State,"succeeded"))) &&
            (!Run || (Id && !strcmp(Id,Run)))) Ok=xrtValueArrayAppend(Rows,Row);
        xrtValueRelease(Row);
        End=Start;
    }
    xrtFree(Data);
    *Result=xrtValueObject();
    Ok=Ok && *Result && xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Rows) &&
        SdkPutUInt(*Result,"write_failures",xrtAtomic32Load(&g_MdoAccess.AuditErrors,XMEMORY_RELAXED)) &&
        SdkPutUInt(*Result,"throttled",xrtAtomic32Load(&g_MdoAccess.Throttled,XMEMORY_RELAXED)) &&
        SdkPutUInt(*Result,"unauthorized",xrtAtomic32Load(&g_MdoAccess.Unauthorized,XMEMORY_RELAXED));
    xrtValueRelease(Rows);
    if (!Ok) { xrtValueRelease(*Result); *Result=NULL; return MdoServiceUnavailable(F); }
    return true;
}

#include "../../include/mdo/recovery.h"
#include "../../include/mdo/diagnostics.h"
/* A single sweep owns a catalogue snapshot. Independently scoped servers
 * share a bounded pool and publish their own results. */
#define MCP_PREPARE_PARALLELISM 4u
cstr MdoMcpErrorCode(const xwork_error* Error,
    uint32* HttpStatus)
{
    cstr Message = Error->sMessage;
    *HttpStatus = 0u;
    if(Error->eCode==XWORK_ERROR_INVALID_ARGUMENT){
        if(!strcmp(Message,"MCP program path is unavailable"))return "mcp_program_unavailable";
        if(!strcmp(Message,"MCP working directory is unavailable"))return "mcp_directory_unavailable";
    }
    if(Error->eCode==XWORK_ERROR_POLICY&&strcmp(Message,"MCP server is disabled")&&strcmp(Message,"MCP server is disabled or unavailable")) {
        if(Error->uHttpStatus>=400u&&Error->uHttpStatus<=599u)*HttpStatus=Error->uHttpStatus;
        return "mcp_authorization_required";
    }
    if ( Error->eCode == XWORK_ERROR_IO ) {
        if ( strcmp(Message, "failed to start MCP stdio server") == 0 )
            return "mcp_start_failed";
        if ( strncmp(Message, "MCP server exited before responding", 35u) == 0 ) {
            // The SDK can append untrusted stderr, including credential values.
            // Carry recognized hints, not the raw output, over the product API.
            if (strstr(Message,"ModuleNotFoundError")||strstr(Message,"MODULE_NOT_FOUND")||
                strstr(Message,"ERR_MODULE_NOT_FOUND")) return "mcp_dependency_missing";
            return "mcp_process_exited";
        }
        if ( strcmp(Message, "MCP HTTP session expired; reconnect is required") == 0 ) {
            if ( Error->uHttpStatus == 404u ) *HttpStatus = 404u;
            return "mcp_session_expired";
        }
        if ( Error->uHttpStatus >= 400u && Error->uHttpStatus <= 599u ) {
            *HttpStatus = Error->uHttpStatus;
            return "mcp_http_error";
        }
        return "mcp_io";
    }
    if ( Error->eCode == XWORK_ERROR_TOOL ) {
        if (strstr(Message,"MCP SSE endpoint is missing or outside"))return "mcp_sse_endpoint";
        if (strstr(Message,"startup noise limit"))return "mcp_stdio_preamble";
        if ( strcmp(Message, "MCP server selected an unsupported protocol version") == 0 ||
             strcmp(Message, "modern MCP server does not support the configured revision") == 0 )
            return "mcp_protocol_version";
        if ( strncmp(Message, "MCP protocol error: ", 20u) == 0 )
            return "mcp_remote_error";
        if ( strcmp(Message, "MCP message exceeds configured byte limit") == 0 ||
             strcmp(Message, "MCP tool count exceeds configured limit") == 0 )
            return "mcp_limit";
        return "mcp_invalid_response";
    }
    if ( Error->eCode == XWORK_ERROR_CONTEXT &&
         strcmp(Message, "MCP client already has an active request") == 0 )
        return "mcp_busy";
    if ( Error->eCode == XWORK_ERROR_POLICY &&
         strcmp(Message, "MCP server is disabled") == 0 )
        return "mcp_disabled";
    switch ( Error->eCode ) {
    case XWORK_ERROR_TIMEOUT: return "mcp_timeout";
    case XWORK_ERROR_LIMIT: return "mcp_limit";
    case XWORK_ERROR_OUT_OF_MEMORY: return "mcp_memory";
    case XWORK_ERROR_INVALID_ARGUMENT: return "mcp_configuration";
    default: return "mcp_failed";
    }
}

static bool McpPreparePause(void)
{
    if(!g_MdoMcp.PrepareLock)return true;
    uint64 End=MdoDeadlineAfterUs(5000000);xrtMutexLock(g_MdoMcp.PrepareLock);g_MdoMcp.PrepareSuspended=true;
    if(g_MdoMcp.PrepareCancel)xrtCancelRequest(g_MdoMcp.PrepareCancel);
    while(g_MdoMcp.PrepareCancel&&!MdoDeadlineExpired(End))xrtCondWaitFor(g_MdoMcp.PrepareChanged,g_MdoMcp.PrepareLock,25);
    bool Ok=!g_MdoMcp.PrepareCancel;xrtMutexUnlock(g_MdoMcp.PrepareLock);return Ok;
}
static void McpPrepareSchedule(void)
{
    if(!g_MdoMcp.PrepareLock)return;
    uint64 Generation=MdoMcpManagerGeneration();
    xrtMutexLock(g_MdoMcp.PrepareLock);
    if(!g_MdoMcp.PrepareStopping){g_MdoMcp.PrepareGeneration=Generation;g_MdoMcp.PrepareTicket++;g_MdoMcp.PrepareSuspended=false;
        if(g_MdoMcp.PrepareCancel)xrtCancelRequest(g_MdoMcp.PrepareCancel);
        xrtCondBroadcast(g_MdoMcp.PrepareChanged);}
    xrtMutexUnlock(g_MdoMcp.PrepareLock);
}
static void McpPrepareResult(cstr Id,uint64 Ticket,uint64 Generation,cstr State,const xwork_error* Error,unsigned Attempt,uint64 RetryAt)
{
    uint32 HttpStatus=0;
    cstr Code=Error?MdoMcpErrorCode(Error,&HttpStatus):"";
    xvalue* Row=xrtValueObject();bool Ok=Row&&McpDirectoryPut(Row,"state",State)&&McpDirectoryPut(Row,"error_code",Code)&&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("http_status"),xrtValueUInt(HttpStatus))&&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("attempt"),xrtValueUInt(Attempt))&&xrtValueObjectSetNew(Row,XRT_STR_LITERAL("retry_at"),xrtValueUInt(RetryAt))&&xrtValueObjectSetNew(Row,XRT_STR_LITERAL("generation"),xrtValueUInt(Generation));
    xrtMutexLock(g_MdoMcp.PrepareLock);
    const xvalue* Existing=xrtValueObjectGet(g_MdoMcp.PrepareResults,xrtStrView(Id));
    cstr OldState=MdoExtensionText(Existing,"state",32);
    uint64 OldGeneration=0;
    xrtValueGetUInt(xrtValueObjectGet(Existing,XRT_STR_LITERAL("generation")),&OldGeneration);
    bool Unchanged=Generation==OldGeneration&&OldState&&!strcmp(OldState,"ready")&&!strcmp(State,"ready");
    if(Ok&&!Unchanged&&Ticket==g_MdoMcp.PrepareTicket&&!g_MdoMcp.PrepareStopping&&!g_MdoMcp.PrepareSuspended)
        (void)xrtValueObjectSet(g_MdoMcp.PrepareResults,xrtStrView(Id),Row);
    xrtMutexUnlock(g_MdoMcp.PrepareLock);xrtValueRelease(Row);
}
static bool McpPrepareTransient(const xwork_error* Error)
{
    if(Error->uHttpStatus)return Error->uHttpStatus==408||Error->uHttpStatus==429||Error->uHttpStatus>=500;
    uint32 Status;
    cstr Code=MdoMcpErrorCode(Error,&Status);
    if(!strcmp(Code,"mcp_start_failed")||!strcmp(Code,"mcp_process_exited")||
       !strcmp(Code,"mcp_dependency_missing"))return false;
    return Error->eCode==XWORK_ERROR_IO||Error->eCode==XWORK_ERROR_TIMEOUT;
}
typedef struct McpPrepareJob {
    const MdoMcpServerEntry* Entry;
    uint64 Ticket,Generation;
    unsigned Attempt;
} McpPrepareJob;

static void McpPrepareJobDrop(ptr Data,ptr Unused)
{
    (void)Unused;
    xrtFree(Data);
    xrtMutexLock(g_MdoMcp.PrepareLock);
    --g_MdoMcp.PrepareActive;
    xrtCondBroadcast(g_MdoMcp.PrepareChanged);
    xrtMutexUnlock(g_MdoMcp.PrepareLock);
}

static xtaskoutcome McpPrepareJobRun(xcancel* Cancel,ptr Data,xtaskvalue* Result)
{
    (void)Result;
    McpPrepareJob* Job=Data;
    const MdoMcpServerEntry* Entry=Job->Entry;
    uint64 Ms=(uint64)Entry->StartupTimeoutMilliseconds+Entry->RequestTimeoutMilliseconds;
    uint64 Deadline=MdoDeadlineAfterUs(Ms*1000);
    McpPrepareResult(Entry->Id,Job->Ticket,Job->Generation,"starting",NULL,Job->Attempt-1,0);
    xwork_error Error;xworkErrorInit(&Error);
    bool Ok=MdoMcpManagerRefresh(Entry->Id,Cancel,Deadline,&Error);
    if(xrtCancelRequested(Cancel))return XTASK_CANCELLED;
    if(Ok){MdoMcpServerStatus Ready={0};Ready.Size=sizeof(Ready);(void)MdoMcpManagerGetStatus(Entry->Id,&Ready);}
    xvalue* Auth=MdoMcpAuthorizationStatus(Entry->Id);
    bool Login=MdoMcpTemplateFlag(Auth,"needs_authorization",false);xrtValueRelease(Auth);
    bool Retry=!Ok&&!Login&&McpPrepareTransient(&Error);
    uint32 Limit=MdoRecoveryRetryLimit();
    uint64 Delay=Job->Attempt>Limit?MDO_RECOVERY_WAIT_MS:(Job->Attempt>6?30000u:(1000u<<(Job->Attempt-1u)));
    cstr State=Ok?"ready":Login||Error.uHttpStatus==401?Entry->OAuthJson?"needs_authorization":"needs_configuration":
        Retry?(Job->Attempt>Limit?"waiting":"starting"):"failed";
    McpPrepareResult(Entry->Id,Job->Ticket,Job->Generation,State,Ok?NULL:&Error,
        Ok?0:Job->Attempt,Retry?MdoDeadlineAfterUs(Delay*1000):0);
    return XTASK_SUCCESS;
}

static int32 McpPrepareWorker(void* Data)
{
    (void)Data;uint64 Ticket=0;
    for(;;){
        xrtMutexLock(g_MdoMcp.PrepareLock);
        if(!g_MdoMcp.PrepareStopping&&(g_MdoMcp.PrepareSuspended||Ticket==g_MdoMcp.PrepareTicket))xrtCondWaitFor(g_MdoMcp.PrepareChanged,g_MdoMcp.PrepareLock,1000);
        if(g_MdoMcp.PrepareStopping){xrtMutexUnlock(g_MdoMcp.PrepareLock);break;}
        if(g_MdoMcp.PrepareSuspended){xrtMutexUnlock(g_MdoMcp.PrepareLock);continue;}
        if(Ticket!=g_MdoMcp.PrepareTicket){xrtValueRelease(g_MdoMcp.PrepareResults);g_MdoMcp.PrepareResults=xrtValueObject();}
        Ticket=g_MdoMcp.PrepareTicket;uint64 Completed=g_MdoMcp.PrepareGeneration;xcancel* Cancel=xrtCancelCreate();g_MdoMcp.PrepareCancel=Cancel;
        xrtMutexUnlock(g_MdoMcp.PrepareLock);
        MdoMcpCatalog* Catalog=Cancel?MdoMcpCatalogSnapshot():NULL;
        for(size_t I=0;Catalog&&I<Catalog->Count&&!xrtCancelRequested(Cancel);I++){
            const MdoMcpServerEntry* Entry=&Catalog->Entries[I];if(!Entry->Enabled)continue;
            MdoMcpServerStatus Status={0};Status.Size=sizeof(Status);
            if(MdoMcpManagerGetStatus(Entry->Id,&Status)&&Status.Connected&&Status.ToolsDiscovered){McpPrepareResult(Entry->Id,Ticket,Completed,"ready",NULL,0,0);continue;}
            xrtMutexLock(g_MdoMcp.PrepareLock);
            const xvalue* Previous=xrtValueObjectGet(g_MdoMcp.PrepareResults,xrtStrView(Entry->Id));
            uint64 Attempt=0,RetryAt=0;xrtValueGetUInt(xrtValueObjectGet(Previous,XRT_STR_LITERAL("attempt")),&Attempt);
            xrtValueGetUInt(xrtValueObjectGet(Previous,XRT_STR_LITERAL("retry_at")),&RetryAt);
            bool AwaitConfiguration=Attempt&&!RetryAt;
            cstr PreviousState=MdoExtensionText(Previous,"state",32);
            bool ManualOnly=PreviousState&&!strcmp(PreviousState,"ready")&&!Entry->AutoReconnect;
            xrtMutexUnlock(g_MdoMcp.PrepareLock);
            if(ManualOnly||AwaitConfiguration||(RetryAt&&!MdoDeadlineExpired(RetryAt)))continue;
            if(Attempt<UINT32_MAX)Attempt++;
            McpPrepareJob* Job=xrtMalloc(sizeof(*Job));
            if(!Job)continue;
            *Job=(McpPrepareJob){Entry,Ticket,Completed,(unsigned)Attempt};
            xtaskargs Args={.Cancel=Cancel,.Destroy=McpPrepareJobDrop};
            xrtMutexLock(g_MdoMcp.PrepareLock);
            while(g_MdoMcp.PrepareActive>=MCP_PREPARE_PARALLELISM&&!xrtCancelRequested(Cancel))
                xrtCondWait(g_MdoMcp.PrepareChanged,g_MdoMcp.PrepareLock);
            xfuture* Future=NULL;
            if(!xrtCancelRequested(Cancel)){
                ++g_MdoMcp.PrepareActive;
                Future=xrtTaskSubmit(g_MdoMcp.PreparePool,McpPrepareJobRun,Job,&Args);
                if(!Future)--g_MdoMcp.PrepareActive;
            }
            xrtMutexUnlock(g_MdoMcp.PrepareLock);
            if(Future)xrtFutureDestroy(Future);else xrtFree(Job);
        }
        xrtMutexLock(g_MdoMcp.PrepareLock);
        while(g_MdoMcp.PrepareActive)xrtCondWait(g_MdoMcp.PrepareChanged,g_MdoMcp.PrepareLock);
        g_MdoMcp.PrepareCancel=NULL;
        xrtCondBroadcast(g_MdoMcp.PrepareChanged);
        xrtMutexUnlock(g_MdoMcp.PrepareLock);
        MdoMcpCatalogRelease(Catalog);
        xrtCancelDestroy(Cancel);
    }
    return 0;
}

bool MdoMcpWarnings(xvalue* Items)
{
    if(!g_MdoMcp.Initialized)return true;
    MdoMcpCatalog* Catalog=MdoMcpCatalogSnapshot();bool Ok=Catalog!=NULL;
    for(size_t I=0;Ok&&I<Catalog->Count;I++){
        const MdoMcpServerEntry* Entry=&Catalog->Entries[I];if(!Entry->Enabled)continue;
        MdoMcpServerStatus Status={0};Status.Size=sizeof(Status);
        if(MdoMcpManagerGetStatus(Entry->Id,&Status)&&Status.Connected&&Status.ToolsDiscovered)continue;
        xrtMutexLock(g_MdoMcp.PrepareLock);
        const xvalue* Row=xrtValueObjectGet(g_MdoMcp.PrepareResults,xrtStrView(Entry->Id));
        cstr State=MdoExtensionText(Row,"state",32);
        bool Report=State&&strcmp(State,"starting")&&strcmp(State,"ready");
        xrtMutexUnlock(g_MdoMcp.PrepareLock);
        if(!Report)continue;
        Ok=MdoDiagnosticWarning(Items,"mcp","connection_unavailable",Entry->Id,"",
            "MCP connection is temporarily unavailable. Other Agent capabilities remain available.",
            "Open MCP settings to reconnect, complete authorization, or disable this connection.","mcp");
    }
    MdoMcpCatalogRelease(Catalog);return Ok;
}
static xvalue* McpConnectionActivation(const MdoMcpCatalog* Catalog,const MdoMcpDiagnostics* Diagnostics,
    const xvalue* Row)
{
    const xvalue* Doc=xrtValueObjectGet(Row,XRT_STR_LITERAL("connection"));
    cstr Key=MdoExtensionText(Doc,"id",96),State=MdoExtensionText(Row,"state",32);
    cstr Message=MdoExtensionText(Row,"error",1024),Code="";
    MdoMcpServerStatus Status={0};Status.Size=sizeof(Status);
    uint64 Attempt=0,RetryAt=0,HttpStatus=0;size_t Tools=0;
    xvalue* Prepared=NULL;
    if(Key&&MdoMcpManagerGetStatus(Key,&Status)){
        Message="";
        if(!Status.Enabled)State="disabled";
        else if(Status.Connected&&Status.ToolsDiscovered){State="ready";Tools=Status.DiscoveredToolCount;}
        else {
            if(g_MdoMcp.PrepareLock){
                xrtMutexLock(g_MdoMcp.PrepareLock);
                Prepared=xrtValueClone(xrtValueObjectGet(g_MdoMcp.PrepareResults,xrtStrView(Key)));
                xrtMutexUnlock(g_MdoMcp.PrepareLock);
            }
            uint64 Generation=0;
            if(xrtValueGetUInt(xrtValueObjectGet(Prepared,XRT_STR_LITERAL("generation")),&Generation)&&Generation==Catalog->Generation){
                State=MdoExtensionText(Prepared,"state",32);
                Code=MdoExtensionText(Prepared,"error_code",64);
                xrtValueGetUInt(xrtValueObjectGet(Prepared,XRT_STR_LITERAL("attempt")),&Attempt);
                xrtValueGetUInt(xrtValueObjectGet(Prepared,XRT_STR_LITERAL("retry_at")),&RetryAt);
                xrtValueGetUInt(xrtValueObjectGet(Prepared,XRT_STR_LITERAL("http_status")),&HttpStatus);
            }
            if(State&&!strcmp(State,"ready"))State=Status.State==XWORK_MCP_SERVER_FAILED?"failed":"disconnected";
        }
    }else if(Key&&State&&MdoMcpTemplateFlag(Doc,"enabled",false)&&strcmp(State,"needs_configuration")&&strcmp(State,"needs_approval")){
        for(size_t I=0;Diagnostics&&I<Diagnostics->Count;I++){
            const MdoMcpDiagnosticEntry* Entry=&Diagnostics->Entries[I];
            if(Entry->ServerId&&!strcmp(Entry->ServerId,Key)){
                Message=Entry->Message;
                State=Message&&strstr(Message,"not been approved")?"needs_approval":"failed";
                break;
            }
        }
    }
    xvalue* Out=xrtValueObject();
    const xvalue* Missing=xrtValueObjectGet(Row,XRT_STR_LITERAL("missing_inputs"));
    uint64 Interval=RetryAt?MdoDeadlineRemainingUs(RetryAt):0;
    bool Ok=Out&&McpDirectoryPut(Out,"state",State?State:"failed")&&McpDirectoryPut(Out,"error_code",Code?Code:"")&&
        McpDirectoryPut(Out,"negotiated_protocol",Status.NegotiatedProtocol)&&
        McpDirectoryPut(Out,"active_transport",Status.ActiveTransport)&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("catalog_at_limit"),xrtValueBool(Status.CatalogAtLimit))&&
        McpDirectoryPut(Out,"activation_error",Message?Message:"")&&McpDirectoryPut(Out,"default_connection_id",Key?Key:"")&&
        (Missing?xrtValueObjectSet(Out,XRT_STR_LITERAL("missing_inputs"),Missing):xrtValueObjectSetNew(Out,XRT_STR_LITERAL("missing_inputs"),xrtValueArray()))&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("tool_count"),xrtValueUInt(Tools))&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("http_status"),xrtValueUInt(HttpStatus))&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("attempt"),xrtValueUInt(Attempt))&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("retry_after_seconds"),xrtValueUInt((Interval+999999u)/1000000u));
    xrtValueRelease(Prepared);
    if(!Ok){xrtValueRelease(Out);return NULL;}return Out;
}

xvalue* MdoMcpExtensionStatus(cstr Ref)
{
    MdoMcpCatalog* Catalog=MdoMcpCatalogSnapshot();MdoMcpDiagnostics* Diagnostics=MdoMcpDiagnosticsSnapshot();
    xvalue* Out=NULL;size_t Connections=0;uint64 Tools=0;unsigned Best=0;
    for(size_t I=0;Catalog&&I<xrtValueCount(Catalog->Defaults);I++){
        const xvalue* Row=xrtValueArrayGet(Catalog->Defaults,I);
        cstr Extension=MdoExtensionText(Row,"extension_id",MDO_EXTENSION_REF_BYTES);
        if(!Extension||!Ref||strcmp(Extension,Ref))continue;
        xvalue* Item=McpConnectionActivation(Catalog,Diagnostics,Row);
        if(!Item)continue;
        cstr State=MdoExtensionText(Item,"state",32),Key=MdoExtensionText(Item,"default_connection_id",96);
        if(Key&&Key[0])Connections++;
        uint64 Count=0;xrtValueGetUInt(xrtValueObjectGet(Item,XRT_STR_LITERAL("tool_count")),&Count);Tools+=Count;
        unsigned Rank=!strcmp(State,"ready")?6:!strcmp(State,"starting")?5:!strcmp(State,"disabled")?1:3;
        if(Rank>Best){Best=Rank;xrtValueRelease(Out);Out=Item;}else xrtValueRelease(Item);
    }
    if(!Out)Out=McpConnectionActivation(NULL,NULL,NULL);
    bool Ok=Out&&xrtValueObjectSetNew(Out,XRT_STR_LITERAL("connection_count"),xrtValueUInt(Connections))&&
        xrtValueObjectSetNew(Out,XRT_STR_LITERAL("tool_count"),xrtValueUInt(Tools));
    MdoMcpCatalogRelease(Catalog);MdoMcpDiagnosticsRelease(Diagnostics);
    if(!Ok){xrtValueRelease(Out);return NULL;}return Out;
}

static xvalue* McpPrivateActivation(cstr Id)
{
    MdoMcpCatalog* Catalog=MdoMcpCatalogSnapshot();MdoMcpDiagnostics* Diagnostics=MdoMcpDiagnosticsSnapshot();
    xvalue* Out=NULL;
    for(size_t I=0;Id&&Catalog&&I<xrtValueCount(Catalog->Defaults);I++){
        const xvalue* Row=xrtValueArrayGet(Catalog->Defaults,I),*Doc=xrtValueObjectGet(Row,XRT_STR_LITERAL("connection"));
        cstr Key=MdoExtensionText(Doc,"id",96);
        if(Key&&!strcmp(Key,Id)){Out=McpConnectionActivation(Catalog,Diagnostics,Row);break;}
    }
    MdoMcpCatalogRelease(Catalog);MdoMcpDiagnosticsRelease(Diagnostics);return Out;
}
static bool McpPrepareInit(void)
{
    g_MdoMcp.PrepareLock=xrtMutexCreate();g_MdoMcp.PrepareChanged=xrtCondCreate();g_MdoMcp.PrepareResults=xrtValueObject();
    if(!g_MdoMcp.PrepareLock||!g_MdoMcp.PrepareChanged||!g_MdoMcp.PrepareResults)return false;
    xtaskpoolconfig Pool={.Threads=MCP_PREPARE_PARALLELISM,.QueueLimit=MCP_PREPARE_PARALLELISM};
    g_MdoMcp.PreparePool=xrtTaskPoolCreate(&Pool);if(!g_MdoMcp.PreparePool)return false;
    g_MdoMcp.PrepareThread=xrtThreadCreate(McpPrepareWorker,NULL,0);return g_MdoMcp.PrepareThread!=NULL;
}
static void McpPrepareUnit(void)
{
    if(g_MdoMcp.PrepareLock){xrtMutexLock(g_MdoMcp.PrepareLock);g_MdoMcp.PrepareStopping=true;
        if(g_MdoMcp.PrepareCancel)xrtCancelRequest(g_MdoMcp.PrepareCancel);
        if(g_MdoMcp.PrepareChanged)xrtCondBroadcast(g_MdoMcp.PrepareChanged);
        xrtMutexUnlock(g_MdoMcp.PrepareLock);}
    if(g_MdoMcp.PrepareThread){xrtThreadWait(g_MdoMcp.PrepareThread);xrtThreadDestroy(g_MdoMcp.PrepareThread);}
    if(g_MdoMcp.PreparePool){xrtTaskPoolDestroy(g_MdoMcp.PreparePool);g_MdoMcp.PreparePool=NULL;}
    xrtValueRelease(g_MdoMcp.PrepareResults);if(g_MdoMcp.PrepareChanged)xrtCondDestroy(g_MdoMcp.PrepareChanged);if(g_MdoMcp.PrepareLock)xrtMutexDestroy(g_MdoMcp.PrepareLock);
    g_MdoMcp.PrepareLock=NULL;g_MdoMcp.PrepareChanged=NULL;g_MdoMcp.PrepareThread=NULL;g_MdoMcp.PrepareResults=NULL;
}

/* A bounded, non-authoritative index. Never persist tool arguments, server
 * addresses, results or schemas. Restoration can only load current descriptors
 * through xwork's normal MCP visibility and allowed-tool checks. */
#define MDO_MCP_PIN_COUNT 16u
#define MDO_MCP_PIN_LIMIT 32768u
#define MDO_MCP_PIN_SCHEMA_BYTES (128u * 1024u)

static char* MdoAgentsMcpPinPath(const MdoAgentOwner* Owner)
{
    char Key[65];
    if (Owner->MemberId[0] || Owner->Namespace[0] ||
        !MdoExtensionHash("mdo.main.mcp.loaded.v1",Key)) return NULL;
    return MdoToolHistoryPath(Owner->ProductProject,Owner->ProductSession,Key);
}

static bool MdoAgentsMcpPinned(const xvalue* Loaded,const xllm_tool* Tool)
{
    if (!Loaded || !Tool->sParametersJson) return false;
    cstr Expected=MdoExtensionText(xrtValueObjectGet(Loaded,xrtStrView(Tool->sName)),"schema",64);
    char Digest[65];
    return Expected && MdoExtensionHash(Tool->sParametersJson,Digest) && !strcmp(Expected,Digest);
}

/* A disabled or replaced connection cannot stay in the advertised set
 * through an old load receipt. Keep its pin for a later valid reconnect. */
static bool MdoAgentsMcpRevocations(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xvalue* Revoked)
{
    if (Instance->Agent!=Owner->RootAgent || !Owner->McpActive) return true;
    for (size_t i=0;i<xrtValueCount(Owner->McpActive);i++) {
        xstrview Wire;
        const xvalue* Row=xrtValueObjectAt(Owner->McpActive,i,&Wire);
        cstr Server=MdoExtensionText(Row,"server",96),Revision=MdoExtensionText(Row,"connection",64);
        char Current[65];
        if (Revision && MdoMcpReadyIdentity(Server,Owner->Workspace,NULL,Current) &&
            !strcmp(Current,Revision)) continue;
        if (!xrtValueObjectSetNew(Revoked,Wire,xrtValueBool(true))) return false;
    }
    return true;
}

static bool MdoAgentsMcpDescriptor(const xwork_tool_catalog* Catalog,cstr Wire,xwork_tool_info* Info)
{
    for (size_t i=0;i<xworkToolCatalogCount(Catalog);i++)
        if (xworkToolCatalogToolAt(Catalog,i,Info) && !strcmp(Info->sName,Wire)) return true;
    return false;
}

static void MdoAgentsRememberMcp(MdoAgentOwner* Owner,const xwork_hook_event* Event)
{
    cstr Receipt=Event->sOutput;
    if (!Receipt || strncmp(Receipt,"loaded=mcp__",12) || !Event->sArgumentsJson) return;
    const char* End=strchr(Receipt,'\n');
    if (!End || End-Receipt>135) return;
    char Wire[129]={0};
    memcpy(Wire,Receipt+7,(size_t)(End-Receipt-7));
    char* Path=MdoAgentsMcpPinPath(Owner);
    if (!Path) return;
    xvalue* Args=xrtJsonParse(xrtStrView(Event->sArgumentsJson));
    cstr Server=MdoExtensionText(Args,"server",96),Remote=MdoExtensionText(Args,"tool",256);
    xwork_tool_catalog* Catalog=xworkAgentToolCatalogSnapshot(Owner->RootAgent);
    xwork_tool_info Info={0};
    char Schema[65],Connection[65];
    xvalue* Row=xrtValueObject();
    bool Ok=Server && Remote && Row && MdoAgentsMcpDescriptor(Catalog,Wire,&Info) &&
        Info.sSource && MdoMcpReadyIdentity(Server,Owner->Workspace,Info.sSource,Connection) &&
        MdoExtensionHash(Info.sParametersJson,Schema) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("server"),xrtValueString(xrtStrView(Server))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("tool"),xrtValueString(xrtStrView(Remote))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("connection"),xrtValueString(xrtStrView(Connection))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("schema"),xrtValueString(xrtStrView(Schema)));
    xworkToolCatalogRelease(Catalog);
    xrtValueRelease(Args);
    if (Ok && xrtMutexLock(Owner->LifecycleLock)) {
        if (!Owner->McpPins) Owner->McpPins=xrtValueObject();
        if (!Owner->McpActive) Owner->McpActive=xrtValueObject();
        xstrview Name=xrtStrView(Wire);
        xrtValueObjectRemove(Owner->McpPins,Name);
        if (xrtValueCount(Owner->McpPins)>=MDO_MCP_PIN_COUNT) {
            xstrview First;
            if (xrtValueObjectAt(Owner->McpPins,0,&First)) {
                xrtValueObjectRemove(Owner->McpActive,First);
                xrtValueObjectRemove(Owner->McpPins,First);
            }
        }
        if (xrtValueObjectSet(Owner->McpActive,Name,Row) && xrtValueObjectSet(Owner->McpPins,Name,Row)) {
            char* Json=xrtJsonStringify(Owner->McpPins,false,NULL);
            if (Json && strlen(Json)<=MDO_MCP_PIN_LIMIT)
                (void)MdoHomeAtomicWrite(Path,Json,strlen(Json),false);
            xrtFree(Json);
        }
        xrtMutexUnlock(Owner->LifecycleLock);
    }
    xrtValueRelease(Row);
    xrtFree(Path);
    xrtClearError();
}

static void MdoAgentsRestoreMcp(MdoAgentOwner* Owner,xwork_agent* Agent,
    const MdoModuleAgentInfo* Definition,xwork_tool_effects Effects)
{
    char* Path=MdoAgentsMcpPinPath(Owner);
    if (!Path) return;
    char* Json=MdoExtensionRead(Path,true,MDO_MCP_PIN_LIMIT,NULL);
    xrtFree(Path);
    xvalue* Pins=Json?xrtJsonParse(xrtStrView(Json)):NULL;
    xrtFree(Json);
    if (xrtValueType(Pins)!=XVALUE_OBJECT || xrtValueCount(Pins)>MDO_MCP_PIN_COUNT) {
        xrtValueRelease(Pins);
        xrtClearError();
        return;
    }
    xrtValueRelease(Owner->McpPins);
    xrtValueRelease(Owner->McpActive);
    Owner->McpPins=Pins;
    Owner->McpActive=xrtValueObject();
    size_t Remaining=MDO_MCP_PIN_SCHEMA_BYTES;
    for (size_t i=xrtValueCount(Pins);i && Remaining && Owner->McpActive;i--) {
        xstrview Wire;
        const xvalue* Row=xrtValueObjectAt(Pins,i-1,&Wire);
        cstr Server=MdoExtensionText(Row,"server",96),Remote=MdoExtensionText(Row,"tool",256);
        cstr Expected=MdoExtensionText(Row,"schema",64),Revision=MdoExtensionText(Row,"connection",64);
        char Current[65],Digest[65],Why[512]={0};
        if (!Server || !Remote || !Expected || !Revision || Wire.Size<6 || Wire.Size>128 ||
            memchr(Wire.Data,0,Wire.Size) || strncmp(Wire.Data,"mcp__",5) ||
            !MdoAgentsToolSelected(Definition,Wire.Data) ||
            !MdoMcpReadyIdentity(Server,Owner->Workspace,NULL,Current) || strcmp(Current,Revision)) continue;
        xwork_error Ignored={0};
        xwork_tool_catalog* Before=xworkAgentToolCatalogSnapshot(Agent);
        if (!Before || !xworkAgentLoadMcpTool(Agent,Server,Remote,&Ignored)) {
            xworkToolCatalogRelease(Before);
            continue;
        }
        xwork_tool_catalog* After=xworkAgentToolCatalogSnapshot(Agent);
        for (size_t j=0;j<xworkToolCatalogCount(After);j++) {
            xwork_tool_info Tool={0},Old={0};
            if (!xworkToolCatalogToolAt(After,j,&Tool) || strncmp(Tool.sName,"mcp__",5)) continue;
            bool Known=MdoAgentsMcpDescriptor(Before,Tool.sName,&Old);
            if (Known && strcmp(Tool.sName,Wire.Data)) continue;
            size_t Bytes=Tool.sParametersJson?strlen(Tool.sParametersJson):0;
            if (!strcmp(Tool.sName,Wire.Data) && Bytes && Bytes<=Remaining && !(Tool.uEffects&~Effects) &&
                Tool.sSource && MdoMcpReadyIdentity(Server,Owner->Workspace,Tool.sSource,Current) &&
                !strcmp(Current,Revision) && MdoExtensionHash(Tool.sParametersJson,Digest) &&
                !strcmp(Expected,Digest) &&
                MdoMcpCheckTool(Agent,Tool.sName,NULL,Owner->Workspace,Owner->ProductProject,Why)) {
                xrtValueObjectSet(Owner->McpActive,Wire,Row);
                Remaining-=Bytes;
            } else if (!Known) (void)xworkAgentUnregisterTool(Agent,Tool.sName,&Ignored);
        }
        xworkToolCatalogRelease(After);
        xworkToolCatalogRelease(Before);
    }
    xrtClearError();
}

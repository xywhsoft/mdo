/* A bounded, non-authoritative index. Never persist tool arguments, server
 * addresses, results or schemas. Restoration can only load current descriptors
 * through xwork's normal MCP visibility and allowed-tool checks. */
#define MDO_MCP_PIN_COUNT 16u
#define MDO_MCP_PIN_LIMIT 32768u
#define MDO_MCP_PIN_SCHEMA_BYTES (128u * 1024u)

static char* MdoAgentsMcpPinPath(const MdoAgentOwner* Owner)
{
    cstr Project=Owner->ProductProject, Session=Owner->ProductSession;
    if (Owner->MemberId[0] || Owner->Namespace[0] || !Project || !*Project || !Session || !*Session ||
        strpbrk(Project,"/\\:") || strpbrk(Session,"/\\:") ||
        !strcmp(Project,"..") || !strcmp(Session,"..")) return NULL;
    return xrtFormat("sessions/%s/%s/mcp-selection.json",Project,Session);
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
    if (!Event->sArgumentsJson) return;
    char* Path=MdoAgentsMcpPinPath(Owner);
    if (!Path) return;
    xvalue* Args=xrtJsonParse(xrtStrView(Event->sArgumentsJson));
    cstr Server=MdoExtensionText(Args,"server",96),Remote=MdoExtensionText(Args,"tool",256);
    xwork_mcp_selection Selection={0};
    char Connection[65];
    xvalue* Row=xrtValueObject();
    bool Ok=Server && Remote && Row &&
        xworkAgentFindMcpSelection(Owner->RootAgent,Server,Remote,&Selection) &&
        MdoMcpReadyIdentity(Server,Owner->Workspace,NULL,Connection) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("server"),xrtValueString(xrtStrView(Selection.Server))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("tool"),xrtValueString(xrtStrView(Selection.Remote))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("connection"),xrtValueString(xrtStrView(Connection))) &&
        xrtValueObjectSetNew(Row,XRT_STR_LITERAL("definition"),xrtValueString(xrtStrView(Selection.Definition)));
    xrtValueRelease(Args);
    if (Ok && xrtMutexLock(Owner->LifecycleLock)) {
        if (!Owner->McpPins) Owner->McpPins=xrtValueObject();
        if (!Owner->McpActive) Owner->McpActive=xrtValueObject();
        xstrview Name=xrtStrView(Selection.Wire);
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
        cstr Expected=MdoExtensionText(Row,"definition",64),Revision=MdoExtensionText(Row,"connection",64);
        char Current[65],Why[512]={0};
        if (!Server || !Remote || !Expected || !Revision || Wire.Size<6 || Wire.Size>128 ||
            memchr(Wire.Data,0,Wire.Size) || strncmp(Wire.Data,"mcp__",5) ||
            !MdoAgentsToolSelected(Definition,Wire.Data) ||
            !MdoMcpReadyIdentity(Server,Owner->Workspace,NULL,Current) || strcmp(Current,Revision)) continue;
        xwork_error Ignored={0};
        xwork_mcp_selection Selection={0};
        memcpy(Selection.Wire,Wire.Data,Wire.Size);
        snprintf(Selection.Server,sizeof(Selection.Server),"%s",Server);
        snprintf(Selection.Remote,sizeof(Selection.Remote),"%s",Remote);
        snprintf(Selection.Definition,sizeof(Selection.Definition),"%s",Expected);
        if (!xworkAgentRestoreMcpTool(Agent,&Selection,Effects,Remaining,NULL,
                xllmDeadlineAfterUs(5000000u),&Ignored)) continue;
        xwork_tool_catalog* Catalog=xworkAgentToolCatalogSnapshot(Agent);
        xwork_tool_info Info={0};
        if (Catalog && MdoAgentsMcpDescriptor(Catalog,Selection.Wire,&Info) && Info.sSource &&
            MdoMcpReadyIdentity(Server,Owner->Workspace,Info.sSource,Current) &&
            !strcmp(Current,Revision) && MdoMcpCheckTool(Agent,Selection.Wire,NULL,
                Owner->Workspace,Owner->ProductProject,Why) &&
            xrtValueObjectSet(Owner->McpActive,Wire,Row)) {
            size_t Bytes=Info.sParametersJson?strlen(Info.sParametersJson):0;
            Remaining=Bytes<Remaining ? Remaining-Bytes : 0;
        } else (void)xworkAgentUnregisterTool(Agent,Selection.Wire,&Ignored);
        xworkToolCatalogRelease(Catalog);
    }
    xrtClearError();
}

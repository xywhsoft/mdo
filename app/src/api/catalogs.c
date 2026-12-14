#include <string.h>

#include "internal.h"
#include "../../include/mdo/config.h"
#include "../../include/mdo/mcp.h"
#include "../../include/mdo/models.h"
#include "../../include/mdo/local_models.h"
#include "../../include/mdo/modules.h"
#include "../../include/mdo/skills.h"
#include "../../include/mdo/tool_catalog.h"
#include "../../include/mdo/account.h"
#include "../../include/mdo/settings.h"
#include "../../include/mdo/web.h"

static xvalue* MdoApiToolItem(cstr Id,cstr Name,cstr Description,cstr Source,
    uint64 Effects,bool MemberOnly,cstr Availability)
{
    xvalue* Item=xrtValueObject();
    if (Item && MdoApiValueSetString(Item,"id",Id) && MdoApiValueSetString(Item,"name",Name) &&
        MdoApiValueSetString(Item,"description",Description) && MdoApiValueSetString(Item,"source",Source) &&
        MdoApiValueSetUInt(Item,"effects",Effects) && MdoApiValueSetBool(Item,"member_only",MemberOnly) &&
        MdoApiValueSetBool(Item,"available",!strcmp(Availability,"available")) &&
        MdoApiValueSetString(Item,"availability",Availability)) return Item;
    xrtValueRelease(Item); return NULL;
}

/* Product catalog is readable without a session, login or MCP connection.
 * Actual per-Agent tool exposure still goes through xwork permissions and
 * allowlists. This endpoint never executes or discovers third-party code. */
bool MdoApiToolsRoute(MdoApiContext* Context)
{
    MdoModuleCatalog* Modules=MdoModuleCatalogSnapshot();
    MdoMcpCatalog* Mcp=MdoMcpCatalogSnapshot();
    MdoSettingsServiceSnapshot Settings={0}; MdoWebSnapshot Web={0};
    xvalue* Data=xrtValueObject(); xvalue* Items=xrtValueArray();
    bool Ok=Modules && Mcp && Data && Items,HasSubagent=false,HasMcp=false;
    bool SignedIn=MdoAccountHasSession(); size_t i,j;
    Settings.Size=sizeof(Settings); Web.Size=sizeof(Web);
    Ok=Ok && MdoSettingsServiceGetSnapshot(&Settings) && MdoWebManagerGetSnapshot(&Web);
    for (i=0u;i<MdoModuleCatalogAgentCount(Modules);++i) {
        MdoModuleAgentInfo Info={0}; Info.Size=sizeof(Info);
        if (MdoModuleCatalogAgentAt(Modules,i,&Info) && (Info.Flags&MDO_AGENT_SUBAGENT)) HasSubagent=true;
    }
    for (i=0u;i<MdoMcpCatalogCount(Mcp);++i) {
        MdoMcpServerInfo Info={0}; Info.Size=sizeof(Info);
        if (MdoMcpCatalogAt(Mcp,i,&Info) && Info.Enabled) HasMcp=true;
    }
    for (i=0u;Ok && i<MdoModuleCatalogToolCount(Modules);++i) {
        MdoModuleToolInfo Tool={0}; xvalue* Item; cstr Path=""; Tool.Size=sizeof(Tool);
        if (!MdoModuleCatalogToolAt(Modules,i,&Tool)) { Ok=false; break; }
        const MdoBuiltinTool* Builtin=MdoBuiltinToolFind(Tool.Id);cstr Availability="available";
        if (Builtin && Builtin->Requirement==MDO_TOOL_WEB) Availability=!SignedIn?"sign_in_required":!Settings.Web.Enabled?"web_disabled":!Web.Enabled?"unavailable":"available";
        else if (Builtin && Builtin->Requirement==MDO_TOOL_SUBAGENT && !HasSubagent) Availability="no_subagents";
        else if (Builtin && Builtin->Requirement==MDO_TOOL_MCP && !HasMcp) Availability="no_mcp_servers";
        for (j=0u;j<MdoModuleCatalogModuleCount(Modules);++j) {
            MdoModuleInfo Module={0}; Module.Size=sizeof(Module);
            if (MdoModuleCatalogModuleAt(Modules,j,&Module) && !strcmp(Module.Id,Tool.ModuleId)) { Path=Module.SourcePath; break; }
        }
        Item=MdoApiToolItem(Tool.Id,Tool.Name,Tool.Description,Tool.Source?Tool.Source:"manual",Tool.Effects,Builtin&&Builtin->MemberOnly,Availability);
        Ok=Item && MdoApiValueSetString(Item,"source_path",Path) && MdoApiValueAppendTake(Items,&Item); xrtValueRelease(Item);
    }
    if (Ok) Ok=MdoApiValueSetTake(Data,"items",&Items) && MdoApiValueSetUInt(Data,"generation",MdoModuleManagerGeneration());
    xrtValueRelease(Items); MdoModuleCatalogRelease(Modules); MdoMcpCatalogRelease(Mcp);
    if (!Ok) { xrtValueRelease(Data); return MdoApiReplyError(Context,503,"tools_unavailable","Tool catalog is unavailable",NULL); }
    return MdoApiReplySuccessTake(Context,200,Data,NULL);
}

static bool MdoApiCatalogReply(MdoApiContext* Context, xvalue* Data)
{
    if ( Data == NULL ) {
        return MdoApiReplyError(Context, 500u, "catalog_unavailable",
            "The requested catalog could not be created", NULL);
    }
    return MdoApiReplySuccessTake(Context, 200u, Data, NULL);
}

static cstr MdoApiModuleKindText(MdoModuleKind Kind)
{
    switch ( Kind ) {
    case MDO_MODULE_TOOLS: return "tools";
    case MDO_MODULE_AGENTS: return "agents";
    case MDO_MODULE_SUBAGENTS: return "subagents";
    default: return "unknown";
    }
}

static cstr MdoApiMcpTransportText(MdoMcpTransport Transport)
{
    switch ( Transport ) {
    case MDO_MCP_TRANSPORT_STDIO: return "stdio";
    case MDO_MCP_TRANSPORT_LAN_HTTP: return "lan-http";
    case MDO_MCP_TRANSPORT_SSE: return "sse";
    case MDO_MCP_TRANSPORT_STREAMABLE_HTTP: return "streamable_http";
    default: return "unknown";
    }
}

static cstr MdoApiMcpStateText(xwork_mcp_server_state State)
{
    switch ( State ) {
    case XWORK_MCP_SERVER_DISCONNECTED: return "disconnected";
    case XWORK_MCP_SERVER_READY: return "ready";
    case XWORK_MCP_SERVER_FAILED: return "failed";
    case XWORK_MCP_SERVER_DISABLED: return "disabled";
    default: return "unknown";
    }
}

bool MdoApiModelsRoute(MdoApiContext* Context)
{
    MdoModelCatalog* Catalog = MdoModelCatalogSnapshot();
    xvalue* Data = xrtValueObject();
    xvalue* Providers = xrtValueArray();
    xvalue* Models = xrtValueArray();
    xvalue* Locals = MdoLocalModelCatalog();
    MdoModelInfo Default;
    size_t Index;
    bool Ok = Catalog != NULL && Data != NULL && Providers != NULL &&
        Models != NULL;

    memset(&Default, 0, sizeof(Default));
    Default.Size = sizeof(Default);
    if (Ok && !MdoModelCatalogDefault(Catalog,&Default)) { Default.Id="";Default.Generation=MdoModelManagerGeneration(); }

    for ( Index = 0u; Ok && Index < MdoModelCatalogProviderCount(Catalog);
          Index++ ) {
        MdoProviderInfo Info;
        xvalue* Item = xrtValueObject();
        memset(&Info, 0, sizeof(Info));
        Info.Size = sizeof(Info);
        Ok = Item != NULL && MdoModelCatalogProviderAt(Catalog, Index, &Info) &&
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetBool(Item, "builtin", Info.Builtin) &&
            MdoApiValueSetBool(Item, "editable", Info.Editable) &&
            MdoApiValueSetBool(Item, "removable", Info.Removable) &&
            MdoApiValueSetBool(Item, "verify_peer", Info.VerifyPeer) &&
            MdoApiValueSetBool(Item, "credential_configured",
                Info.HasCredentialReference) &&
            MdoApiValueSetUInt(Item, "protocols", Info.Protocols) &&
            MdoApiValueSetUInt(Item, "timeout_ms", Info.TimeoutMilliseconds) &&
            MdoApiValueSetString(Item, "chat_completions_endpoint",
                Info.ChatCompletionsEndpoint) &&
            MdoApiValueSetString(Item, "responses_endpoint",
                Info.ResponsesEndpoint) &&
            MdoApiValueSetString(Item, "anthropic_messages_endpoint",
                Info.AnthropicMessagesEndpoint) &&
            MdoApiValueAppendTake(Providers, &Item);
        xrtValueRelease(Item);
    }
    for ( Index = 0u; Ok && Index < MdoModelCatalogModelCount(Catalog);
          Index++ ) {
        MdoModelInfo Info;
        xvalue* Item = xrtValueObject();
        memset(&Info, 0, sizeof(Info));
        Info.Size = sizeof(Info);
        Ok = Item != NULL && MdoModelCatalogModelAt(Catalog, Index, &Info) &&
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetString(Item, "provider_id", Info.ProviderId) &&
            MdoApiValueSetString(Item, "wire_model", Info.WireModel) &&
            MdoApiValueSetStrings(Item, "aliases", (const char* const[]){ "ornith-1.5-35b", "ling-3.0-tiny", "ling-gpu" },
                Info.RequiresLogin && !strcmp(Info.Id,"mdo-online.ornith-1.5-35b") ? 3u : 0u) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetBool(Item, "builtin", Info.Builtin) &&
            MdoApiValueSetBool(Item, "free", Info.Free) &&
            MdoApiValueSetBool(Item, "requires_login", Info.RequiresLogin) &&
            MdoApiValueSetBool(Item, "editable", Info.Editable) &&
            MdoApiValueSetBool(Item, "removable", Info.Removable) &&
            MdoApiValueSetUInt(Item, "protocols", Info.Protocols) &&
            MdoApiValueSetString(Item, "default_protocol",
                MdoModelProtocolName(Info.DefaultProtocol)) &&
            MdoApiValueSetUInt(Item, "capabilities", Info.Capabilities) &&
            MdoApiValueSetUInt(Item, "window_mode", Info.WindowMode) &&
            MdoApiValueSetUInt(Item, "context_window_tokens",
                Info.ContextWindowTokens) &&
            MdoApiValueSetUInt(Item, "max_input_tokens", Info.MaxInputTokens) &&
            MdoApiValueSetUInt(Item, "max_output_tokens", Info.MaxOutputTokens) &&
            MdoApiValueSetUInt(Item, "default_output_tokens", MdoModelCatalogOutputBudget(Catalog,Info.Id,NULL)) &&
            MdoApiValueSetUInt(Item, "output_reserve_tokens",
                Info.OutputReserveTokens) &&
            MdoApiValueSetUInt(Item, "summary_tokens", Info.SummaryTokens) &&
            MdoApiValueSetString(Item, "default_reasoning_effort",
                Info.DefaultReasoningEffort) &&
            MdoApiValueSetStrings(Item, "reasoning_efforts",
                Info.ReasoningEfforts, Info.ReasoningEffortCount) &&
            MdoApiValueSetUInt(Item, "attachments", Info.Attachments);
        if(Ok&&MdoLocalModelOwned(Info.Id)){
            for(size_t N=0;N<xrtValueCount(Locals);N++){const xvalue* D=xrtValueArrayGet(Locals,N);cstr Id=MdoExtensionText(D,"id",32);if(!Id||strcmp(Id,Info.Id+12))continue;
                const xvalue* V=xrtValueObjectGet(D,XRT_STR_LITERAL("verification"));bool Reply=false,Tools=false;xrtValueGetBool(xrtValueObjectGet(V,XRT_STR_LITERAL("reply")),&Reply);xrtValueGetBool(xrtValueObjectGet(V,XRT_STR_LITERAL("tools")),&Tools);
                cstr Hash=MdoExtensionText(D,"fingerprint",64),Proof=MdoExtensionText(V,"fingerprint",64);bool Verified=Hash&&Proof&&!strcmp(Hash,Proof)&&Reply&&(!(Info.Capabilities&XLLM_CAP_TOOL_CALL_OUT)||Tools);
                Ok=MdoApiValueSetBool(Item,"managed_local",true)&&MdoApiValueSetString(Item,"deployment_id",Id)&&MdoApiValueSetString(Item,"service_state",MdoExtensionText(D,"service_state",24))&&MdoApiValueSetString(Item,"local_reasoning_mode",MdoExtensionText(xrtValueObjectGet(D,XRT_STR_LITERAL("config")),"reasoning_mode",16))&&MdoApiValueSetBool(Item,"local_verified",Verified);break;
            }
        }
        if(Ok)Ok=MdoApiValueAppendTake(Models,&Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetUInt(Data, "generation", Default.Generation) &&
        MdoApiValueSetString(Data, "login_state", MdoModelLoginStateName(MdoModelCatalogLoginState(Catalog))) &&
        MdoApiValueSetString(Data, "default_model_id", Default.Id) &&
        MdoApiValueSetTake(Data, "providers", &Providers) &&
        MdoApiValueSetTake(Data, "models", &Models);
    xrtValueRelease(Providers);
    xrtValueRelease(Models);
    xrtValueRelease(Locals);
    MdoModelCatalogRelease(Catalog);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    return MdoApiCatalogReply(Context, Data);
}

/* The editor receives references, never resolved credential values.  The
 * config transaction still validates protected built-ins and all changes. */
#include "model_verification.inc.c"

bool MdoApiModelConfigRoute(MdoApiContext* Context)
{
    str Json = NULL;
    size_t Size = 0u;
    xvalue* Root = NULL;
    xvalue* Data = NULL;
    const xvalue* Models;
    MdoConfigSnapshot Before = { 0 }, After = { 0 };
    size_t Attempt;

    Before.Size = sizeof(Before);
    After.Size = sizeof(After);
    for ( Attempt = 0u; Attempt < 3u; ++Attempt ) {
        if ( !MdoConfigGetSnapshot(&Before) ) break;
        Json = MdoConfigEffectiveJson(&Size);
        if ( Json == NULL ) break;
        Root = xrtJsonParse(xrtStrViewN(Json, Size));
        xrtFree(Json); Json = NULL;
        Models = Root != NULL ? xrtValueObjectGet(Root,
            XRT_STR_LITERAL("models")) : NULL;
        if ( xrtValueType(Models) != XVALUE_OBJECT ) break;
        Data = xrtValueDeepClone(Models);
        const xvalue* Settings = xrtValueObjectGet(Root, XRT_STR_LITERAL("settings"));
        if (Data && !MdoApiModelVerificationAttach(Data,
            xrtValueObjectGet(Settings, XRT_STR_LITERAL("transport")))) {
            xrtValueRelease(Data); Data = NULL;
        }
        xrtValueRelease(Root); Root = NULL;
        if ( Data == NULL || !MdoConfigGetSnapshot(&After) ) break;
        if ( Before.Revision == After.Revision ) {
            if ( !MdoApiValueSetBool(Data, "runtime_override",
                    After.RuntimeOverride) ) break;
            return MdoApiReplySuccessTakeRevision(Context, 200u, Data,
                After.Revision);
        }
        xrtValueRelease(Data); Data = NULL;
    }
    xrtFree(Json);
    xrtValueRelease(Root);
    xrtValueRelease(Data);
    return MdoApiReplyError(Context, 503u, "model_config_unavailable",
        "Model configuration could not be read consistently", NULL);
}

static bool MdoApiModuleAgentValue(const MdoModuleAgentInfo* Info,
    xvalue** pItem)
{
    xvalue* Item = xrtValueObject();
    bool Ok = Item != NULL &&
        MdoApiValueSetString(Item, "module_id", Info->ModuleId) &&
        MdoApiValueSetString(Item, "id", Info->Id) &&
        MdoApiValueSetString(Item, "name", Info->Name) &&
        MdoApiValueSetString(Item, "description", Info->Description) &&
        MdoApiValueSetString(Item, "model", Info->Model) &&
        MdoApiValueSetString(Item, "reasoning_effort", Info->ReasoningEffort) &&
        MdoApiValueSetString(Item, "permission_profile",
            Info->PermissionProfile) &&
        MdoApiValueSetUInt(Item, "generation", Info->Generation) &&
        MdoApiValueSetUInt(Item, "allowed_effects", Info->AllowedEffects) &&
        MdoApiValueSetUInt(Item, "flags", Info->Flags) &&
        MdoApiValueSetUInt(Item, "context_window_tokens",
            Info->ContextWindowTokens) &&
        MdoApiValueSetUInt(Item, "max_input_tokens", Info->MaxInputTokens) &&
        MdoApiValueSetUInt(Item, "max_output_tokens", Info->MaxOutputTokens) &&
        MdoApiValueSetUInt(Item, "max_turns", Info->MaxTurns) &&
        MdoApiValueSetUInt(Item, "timeout_ms", Info->TimeoutMilliseconds) &&
        MdoApiValueSetUInt(Item, "max_final_bytes", Info->MaxFinalBytes) &&
        MdoApiValueSetUInt(Item, "max_depth", Info->MaxDepth) &&
        MdoApiValueSetUInt(Item, "system_prompt_bytes",
            Info->SystemPrompt != NULL ? strlen(Info->SystemPrompt) : 0u) &&
        MdoApiValueSetStrings(Item, "tools", Info->Tools, Info->ToolCount) &&
        MdoApiValueSetStrings(Item, "skills", Info->Skills, Info->SkillCount);
    if ( !Ok ) { xrtValueRelease(Item); return false; }
    *pItem = Item;
    return true;
}

bool MdoApiAgentsRoute(MdoApiContext* Context)
{
    MdoModuleCatalog* Catalog = MdoModuleCatalogSnapshot();
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    size_t Index;
    bool Ok = Catalog != NULL && Data != NULL && Items != NULL;

    for ( Index = 0u; Ok && Index < MdoModuleCatalogAgentCount(Catalog);
          Index++ ) {
        MdoModuleAgentInfo Info;
        xvalue* Item = NULL;
        memset(&Info, 0, sizeof(Info));
        Info.Size = sizeof(Info);
        Ok = MdoModuleCatalogAgentAt(Catalog, Index, &Info) &&
            MdoApiModuleAgentValue(&Info, &Item) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetUInt(Data, "generation", MdoModuleManagerGeneration()) &&
        MdoApiValueSetTake(Data, "items", &Items);
    xrtValueRelease(Items);
    MdoModuleCatalogRelease(Catalog);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    return MdoApiCatalogReply(Context, Data);
}

bool MdoApiModulesRoute(MdoApiContext* Context)
{
    MdoModuleCatalog* Catalog = MdoModuleCatalogSnapshot();
    xvalue* Data = xrtValueObject();
    xvalue* Modules = xrtValueArray();
    xvalue* Tools = xrtValueArray();
    size_t Index;
    bool Ok = Catalog != NULL && Data != NULL && Modules != NULL && Tools != NULL;

    for ( Index = 0u; Ok && Index < MdoModuleCatalogModuleCount(Catalog);
          Index++ ) {
        MdoModuleInfo Info;
        xvalue* Item = xrtValueObject();
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        Ok = Item != NULL && MdoModuleCatalogModuleAt(Catalog, Index, &Info) &&
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetString(Item, "description", Info.Description) &&
            MdoApiValueSetString(Item, "version", Info.Version) &&
            MdoApiValueSetString(Item, "kind", MdoApiModuleKindText(Info.Kind)) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetBool(Item, "external", Info.External) &&
            MdoApiValueSetString(Item, "source_path", Info.SourcePath) &&
            MdoApiValueSetString(Item, "source_hash", Info.SourceHash) &&
            MdoApiValueSetUInt(Item, "capabilities", Info.Capabilities) &&
            MdoApiValueSetUInt(Item, "tool_count", Info.ToolCount) &&
            MdoApiValueSetUInt(Item, "agent_count", Info.AgentCount) &&
            MdoApiValueAppendTake(Modules, &Item);
        xrtValueRelease(Item);
    }
    for ( Index = 0u; Ok && Index < MdoModuleCatalogToolCount(Catalog);
          Index++ ) {
        MdoModuleToolInfo Info;
        xvalue* Item = xrtValueObject();
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        Ok = Item != NULL && MdoModuleCatalogToolAt(Catalog, Index, &Info) &&
            MdoApiValueSetString(Item, "module_id", Info.ModuleId) &&
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetString(Item, "description", Info.Description) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetUInt(Item, "effects", Info.Effects) &&
            MdoApiValueSetUInt(Item, "flags", Info.Flags) &&
            MdoApiValueSetString(Item, "serial_group", Info.SerialGroup) &&
            MdoApiValueSetString(Item, "permission_resource",
                Info.PermissionResource) &&
            MdoApiValueSetUInt(Item, "max_result_bytes", Info.MaxResultBytes) &&
            MdoApiValueSetUInt(Item, "parameter_schema_bytes",
                Info.ParametersJson != NULL ? strlen(Info.ParametersJson) : 0u) &&
            MdoApiValueAppendTake(Tools, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetUInt(Data, "generation", MdoModuleManagerGeneration()) &&
        MdoApiValueSetTake(Data, "modules", &Modules) &&
        MdoApiValueSetTake(Data, "tools", &Tools);
    xrtValueRelease(Modules); xrtValueRelease(Tools);
    MdoModuleCatalogRelease(Catalog);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    return MdoApiCatalogReply(Context, Data);
}

#include "skill_routes.inc.c"

bool MdoApiSkillsRoute(MdoApiContext* Context)
{
    char* Workspace=NULL;
    if(!MdoApiSkillScope(Context,&Workspace))return true;
    MdoSkillCatalog* Catalog = MdoSkillCatalogForWorkspace(Workspace);xrtFree(Workspace);
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    size_t Index;
    bool Ok = Catalog != NULL && Data != NULL && Items != NULL;

    for ( Index = 0u; Ok && Index < MdoSkillCatalogCount(Catalog); Index++ ) {
        MdoSkillInfo Info;
        xvalue* Item = xrtValueObject();
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        if (!MdoSkillCatalogAt(Catalog,Index,&Info)) {xrtValueRelease(Item);Ok=false;break;}
        if (!Info.Visible) {xrtValueRelease(Item);continue;}
        Ok = Item != NULL &&
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetString(Item, "description", Info.Description) &&
            MdoApiValueSetString(Item, "version", Info.Version) &&
            MdoApiValueSetString(Item, "license", Info.License) &&
            MdoApiValueSetString(Item, "compatibility", Info.Compatibility) &&
            MdoApiValueSetString(Item, "source_path", Info.SourcePath) &&
            MdoApiValueSetString(Item,"scope",Info.Scope) &&
            MdoApiValueSetString(Item, "metadata_hash", Info.MetadataHash) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetBool(Item, "external", Info.External) &&
            MdoApiValueSetString(Item, "trust",
                Info.Trust == MDO_SKILL_TRUST_BUILTIN ? "builtin" :
                "external_reference") &&
            MdoApiValueSetUInt(Item, "body_bytes", Info.BodyBytes) &&
            MdoApiValueSetBool(Item,"auto_invoke",Info.AutoInvoke) &&
            MdoApiValueSetBool(Item,"user_invocable",Info.UserInvocable) &&
            MdoApiValueSetString(Item,"argument_hint",Info.ArgumentHint) &&
            MdoApiValueSetStrings(Item,"arguments",Info.ArgumentNames,Info.ArgumentCount) &&
            MdoApiValueSetUInt(Item, "estimated_tokens", Info.EstimatedTokens) &&
            MdoApiValueSetUInt(Item, "resource_count", Info.ResourceCount) &&
            MdoApiValueSetStrings(Item, "required_tools", Info.RequiredTools,
                Info.RequiredToolCount) &&
            MdoApiValueSetStrings(Item, "required_mcp_servers",
                Info.RequiredMcpServers, Info.RequiredMcpServerCount) &&
            MdoApiValueSetStrings(Item, "required_permissions",
                Info.RequiredPermissions, Info.RequiredPermissionCount) &&
            MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetUInt(Data, "generation",
            MdoSkillCatalogGeneration(Catalog)) &&
        MdoApiValueSetTake(Data, "items", &Items);
    MdoSkillDiagnostics* Diagnostics=MdoSkillCatalogDiagnostics(Catalog);
    xvalue* Issues=xrtValueArray();
    for(size_t i=0;Ok&&i<MdoSkillDiagnosticsCount(Diagnostics);i++){
        MdoSkillDiagnosticInfo Info={0};Info.Size=sizeof(Info);xvalue* Issue=xrtValueObject();
        Ok=Issue&&MdoSkillDiagnosticsAt(Diagnostics,i,&Info)&&
            MdoApiValueSetString(Issue,"id",Info.SkillId)&&MdoApiValueSetString(Issue,"source",Info.SourcePath)&&
            MdoApiValueSetString(Issue,"message",Info.Message)&&xrtValueArrayAppend(Issues,Issue);xrtValueRelease(Issue);
    }
    if(Ok)Ok=Issues&&xrtValueObjectSet(Data,XRT_STR_LITERAL("diagnostics"),Issues);
    xrtValueRelease(Issues);MdoSkillDiagnosticsRelease(Diagnostics);
    xrtValueRelease(Items);
    MdoSkillCatalogRelease(Catalog);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    return MdoApiCatalogReply(Context, Data);
}

bool MdoApiMcpRoute(MdoApiContext* Context)
{
    MdoMcpCatalog* Catalog = MdoMcpCatalogSnapshot();
    xvalue* Data = xrtValueObject();
    xvalue* Items = xrtValueArray();
    size_t Index;
    bool Ok = Catalog != NULL && Data != NULL && Items != NULL;

    for ( Index = 0u; Ok && Index < MdoMcpCatalogCount(Catalog); Index++ ) {
        MdoMcpServerInfo Info;
        MdoMcpServerStatus Status;
        xvalue* Item = xrtValueObject();
        bool HasStatus;
        memset(&Info, 0, sizeof(Info)); Info.Size = sizeof(Info);
        memset(&Status, 0, sizeof(Status)); Status.Size = sizeof(Status);
        Ok = Item != NULL && MdoMcpCatalogAt(Catalog, Index, &Info);
        HasStatus = Ok && MdoMcpManagerGetStatus(Info.Id, &Status);
        if ( Ok ) Ok =
            MdoApiValueSetString(Item, "id", Info.Id) &&
            MdoApiValueSetString(Item, "name", Info.Name) &&
            MdoApiValueSetString(Item, "description", Info.Description) &&
            MdoApiValueSetString(Item, "transport",
                MdoApiMcpTransportText(Info.Transport)) &&
            MdoApiValueSetString(Item, "protocol_version", Info.ProtocolVersion) &&
            MdoApiValueSetString(Item, "program", Info.Program) &&
            MdoApiValueSetString(Item, "endpoint", Info.Endpoint) &&
            MdoApiValueSetString(Item, "working_directory",
                Info.WorkingDirectory) &&
            MdoApiValueSetString(Item, "permission_profile",
                Info.PermissionProfile) &&
            MdoApiValueSetString(Item, "source_path", Info.SourcePath) &&
            MdoApiValueSetString(Item, "source_hash", Info.SourceHash) &&
            MdoApiValueSetUInt(Item, "generation", Info.Generation) &&
            MdoApiValueSetBool(Item, "external", Info.External) &&
            MdoApiValueSetBool(Item, "enabled", Info.Enabled) &&
            MdoApiValueSetBool(Item, "has_oauth", Info.OAuth) &&
            MdoApiValueSetBool(Item, "auto_reconnect", Info.AutoReconnect) &&
            MdoApiValueSetBool(Item, "trust_read_only_annotations",
                Info.TrustReadOnlyAnnotations) &&
            MdoApiValueSetUInt(Item, "argument_count", Info.ArgumentCount) &&
            MdoApiValueSetUInt(Item, "environment_count", Info.EnvironmentCount) &&
            MdoApiValueSetUInt(Item, "http_header_count", Info.HttpHeaderCount) &&
            MdoApiValueSetUInt(Item, "allowed_tool_count", Info.AllowedToolCount) &&
            MdoApiValueSetUInt(Item, "denied_tool_count", Info.DeniedToolCount) &&
            MdoApiValueSetUInt(Item, "startup_timeout_ms",
                Info.StartupTimeoutMilliseconds) &&
            MdoApiValueSetUInt(Item, "request_timeout_ms",
                Info.RequestTimeoutMilliseconds) &&
            MdoApiValueSetUInt(Item, "max_message_bytes", Info.MaxMessageBytes) &&
            MdoApiValueSetUInt(Item, "max_tools", Info.MaxTools) &&
            MdoApiValueSetUInt(Item, "default_effects", Info.DefaultEffects) &&
            MdoApiValueSetBool(Item, "status_available", HasStatus);
        if ( Ok && HasStatus ) Ok =
            MdoApiValueSetString(Item, "state", MdoApiMcpStateText(Status.State)) &&
            MdoApiValueSetString(Item, "negotiated_protocol", Status.NegotiatedProtocol) &&
            MdoApiValueSetString(Item, "active_transport", Status.ActiveTransport) &&
            MdoApiValueSetBool(Item, "catalog_at_limit", Status.CatalogAtLimit) &&
            MdoApiValueSetUInt(Item, "schema_generation",
                Status.SchemaGeneration) &&
            MdoApiValueSetUInt(Item, "discovered_tool_count",
                Status.DiscoveredToolCount) &&
            MdoApiValueSetUInt(Item, "requests_completed",
                Status.RequestsCompleted) &&
            MdoApiValueSetBool(Item, "connected", Status.Connected) &&
            MdoApiValueSetBool(Item, "tools_discovered", Status.ToolsDiscovered) &&
            MdoApiValueSetBool(Item, "supports_tool_list_changes",
                Status.SupportsToolListChanges);
        if ( Ok ) Ok = MdoApiValueAppendTake(Items, &Item);
        xrtValueRelease(Item);
    }
    if ( Ok ) Ok =
        MdoApiValueSetUInt(Data, "generation", MdoMcpManagerGeneration()) &&
        MdoApiValueSetTake(Data, "items", &Items);
    xrtValueRelease(Items);
    MdoMcpCatalogRelease(Catalog);
    if ( !Ok ) { xrtValueRelease(Data); Data = NULL; }
    return MdoApiCatalogReply(Context, Data);
}

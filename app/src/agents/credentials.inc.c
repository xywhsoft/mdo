#include "../memory/internal.h"
#include "../../include/mdo/secrets.h"

/* Guard the mounted Markdown tools as well as the settings API. A refusal is
 * a tool receipt, not a run error. File classification is defense in depth,
 * not a sandbox for arbitrary shell commands or external editors. */
static bool MdoAgentMemoryPath(cstr Workspace,cstr Path)
{
    if (!Path || !*Path) return false;
    if (!strncmp(Path,"@memory-global/",15u) || !strncmp(Path,"@memory-project/",16u) ||
        !strncmp(Path,"@memory-global\\",15u) || !strncmp(Path,"@memory-project\\",16u)) return true;
    /* Full access also accepts native paths. Match this Home only, not an
     * unrelated repository that happens to have a memory/projects folder. */
    char* Root=MdoHomeExternalPath("memory");
    char* Joined=xrtPathIsRooted(Path)?xrtStrDup(Path):xrtPathJoin(Workspace,Path);
    char* Absolute=Joined?xrtPathAbs(Joined):NULL;
    char* Relative=Root && Absolute?xrtPathRel(Root,Absolute):NULL;
    bool Inside=Relative && !xrtPathIsRooted(Relative) && strcmp(Relative,"..") &&
        strncmp(Relative,"../",3u) && strncmp(Relative,"..\\",3u);
    xrtFree(Root);
    xrtFree(Joined);
    xrtFree(Absolute);
    xrtFree(Relative);
    return Inside;
}

static bool MdoAgentSensitiveMemoryWrite(cstr Workspace,const xwork_hook_event* Event)
{
    if (!Event || !Event->sToolName || !Event->sArgumentsJson ||
        (strcmp(Event->sToolName,"write") && strcmp(Event->sToolName,"edit"))) return false;
    xvalue* Args=xrtJsonParse(xrtStrView(Event->sArgumentsJson));
    cstr Path=MdoAgentConfigText(Args,"path");
    bool Block=false;
    if (MdoAgentMemoryPath(Workspace,Path)) {
        cstr Content=MdoAgentConfigText(Args,"content");
        Block=Content && MdoMemorySensitive(Content);
        const xvalue* Edits=MdoAgentConfigGet(Args,"edits");
        for (size_t i=0; !Block && i<xrtValueCount(Edits); ++i) {
            cstr Text=MdoAgentConfigText(xrtValueArrayGet(Edits,i),"new_text");
            Block=Text && MdoMemorySensitive(Text);
        }
    }
    xrtValueRelease(Args);
    return Block;
}

/* A model selects a span by its non-secret surroundings. The password is
 * never required in tool arguments, permission prompts or result receipts.
 * Only the latest user message is eligible, never files or tool outputs. */
static char* MdoAgentCredentialSpan(const xllm_session* Ledger, cstr After, cstr Before)
{
    if (!After || !Before || strlen(After)>256u || strlen(Before)>256u ||
        (!*After && !*Before)) return NULL;
    size_t Count=xllmSessionEntryCount(Ledger);
    while (Count) {
        xllm_session_entry_view Entry={.iSize=sizeof(Entry)};
        if (!xllmSessionEntryAt(Ledger,--Count,&Entry)) return NULL;
        const xllm_message* M=Entry.pMessage;
        if (!M || M->eRole!=XLLM_ROLE_USER) continue;
        cstr Match=NULL;
        size_t Size=0;
        for (size_t i=0; i<(M->iPartCount?M->iPartCount:1u); ++i) {
            if (M->iPartCount && M->pParts[i].eKind!=XLLM_PART_TEXT) continue;
            cstr Text=M->iPartCount?M->pParts[i].sText:M->sContent;
            if (!Text) continue;
            cstr Start=strstr(Text,After);
            if (!Start) continue;
            Start+=strlen(After);
            if (Match || (*After && strstr(Start,After))) return NULL;
            cstr End=*Before?strstr(Start,Before):Start+strlen(Start);
            if (!End || End==Start || End-Start>4096 || memchr(Start,'\n',(size_t)(End-Start)) ||
                memchr(Start,'\r',(size_t)(End-Start))) return NULL;
            Match=Start;
            Size=(size_t)(End-Start);
        }
        return Match?xrtStrDupN(Match,Size):NULL;
    }
    return NULL;
}

static bool MdoAgentCredentialAllowed(MdoAgentOwner* Owner, cstr Base)
{
    MdoConfigAgentSettings Settings={.Size=sizeof(Settings)};
    if (!Owner->MemoryEnabled || !MdoConfigGetAgentSettings(&Settings) || !Settings.MemoryEnabled)
        return false;
    /* The calling role already passed normal process/write policy. Recheck
     * the project extension too, including changes while waiting for approval. */
    MdoModuleCatalog* Live=MdoModuleCatalogSnapshot();
    bool Allowed=false;
    for (size_t i=0; Live && i<MdoModuleCatalogToolCount(Live); ++i) {
        MdoModuleToolInfo T={.Size=sizeof(T)};
        if (!MdoModuleCatalogToolAt(Live,i,&T) || !T.ExtensionId || strcmp(T.Id,Base)) continue;
        char Why[512]={0};
        xvalue* Providers=xrtValueObject();
        xvalue* Decisions=Providers && xrtValueObjectSetNew(Providers,xrtStrView(Base),
            xrtValueString(xrtStrView(T.ExtensionId))) ?
            MdoExtensionsProjectDecisions(Providers,Owner->Workspace,Why):NULL;
        if (Decisions) xrtValueGetBool(xrtValueObjectGet(Decisions,xrtStrView(T.ExtensionId)),&Allowed);
        xrtValueRelease(Decisions);
        xrtValueRelease(Providers);
        break;
    }
    MdoModuleCatalogRelease(Live);
    return Allowed;
}

static cstr MdoAgentCredentialExec(MdoAgentOwner* Owner,const xwork_tool_context* C,
    const xvalue* Args,cstr Name,char* Report,bool* Success)
{
    const xvalue* Argv=MdoAgentConfigGet(Args,"argv");
    size_t Count=xrtValueCount(Argv);
    if (xrtValueCount(Args)!=2u || xrtValueType(Argv)!=XVALUE_ARRAY ||
        !Count || Count>256u) return "credential_invalid";
    cstr Parts[256];
    for (size_t i=0;i<Count;++i) {
        xstrview S;
        if (!xrtValueGetString(xrtValueArrayGet(Argv,i),&S) || memchr(S.Data,0,S.Size) ||
            (!i && !S.Size)) return "credential_invalid";
        Parts[i]=S.Data;
    }
    void* Lease=NULL;
    if (!MdoAgentsProcessAcquire(NULL,&Lease)) return "credential_process_unavailable";
    char* Secret=NULL;
    MdoCredentialView View;
    cstr Failure=MdoMemoryCredentials(Owner->ProductProject,MDO_CRED_USE,NULL,Name,NULL,&View,&Secret);
    if (!Failure && ((C->pCancel && xrtCancelRequested(C->pCancel)) ||
        (C->uDeadline && MdoDeadlineExpired(C->uDeadline)))) Failure="credential_process_cancelled";
    if (!Failure) {
        xprocessconfig Process;
        xprocessrunoptions Options;
        xprocessresult Result={0};
        xprocessenv Env={"MDO_CREDENTIAL",Secret};
        xrtProcessConfigInit(&Process);
        Process.Program=Parts[0];
        Process.Args=Parts+1;
        Process.ArgCount=Count-1;
        Process.WorkDir=C->sWorkspaceRoot;
        Process.Env=&Env;
        Process.EnvCount=1;
        Process.NewGroup=true;
        Process.HideWindow=true;
        /* Neither the tool log nor a spill file may retain a child's echo. */
        Process.Stdin.Mode=Process.Stdout.Mode=Process.Stderr.Mode=XPROCESS_IO_NULL;
        xrtProcessRunOptionsInit(&Options);
        Options.Cancel=C->pCancel;
        Options.Timeout=C->uDeadline?MdoDeadlineWaitMs(C->uDeadline):XRT_WAIT_FOREVER;
        if (Options.Timeout<0 || Options.Timeout>600000) Options.Timeout=600000;
        bool Ok=xrtProcessRun(&Process,&Options,&Result);
        *Success=Ok && Result.Wait==XWAIT_OK && Result.Status.Kind==XPROCESS_EXIT_CODE &&
            Result.Status.Code==0;
        if (Ok && Result.Wait==XWAIT_OK && Result.Status.Kind==XPROCESS_EXIT_CODE)
            snprintf(Report,256u,"exit_code=%d (output suppressed for credential safety)",(int)Result.Status.Code);
        else snprintf(Report,256u,"%s. Verify effects before repeating this operation.",
            Result.Wait==XWAIT_TIMEOUT?"Process timed out":Result.Wait==XWAIT_CANCELLED?
                "Process cancelled":"Could not complete credential process");
        if (Result.Stdout) xrtSecureZero(Result.Stdout,Result.StdoutSize);
        if (Result.Stderr) xrtSecureZero(Result.Stderr,Result.StderrSize);
        xrtProcessResultUnit(&Result);
    }
    MdoSecretRelease(&Secret);
    MdoAgentsProcessRelease(NULL,Lease);
    return Failure;
}

static xwork_result MdoAgentCredentialPermissions(void* Data,const xwork_tool_context* C,
    cstr Input,xwork_permission_resource_writer* Writer,xwork_error* Error)
{
    (void)Data;
    bool Use=!strcmp(C->sToolName,"credential_exec");
    xvalue* Args=xrtJsonParse(xrtStrView(Input));
    cstr Name=MdoAgentConfigText(Args,"name");
    char Ref[96];
    snprintf(Ref,sizeof(Ref),"@credential/%s",MdoMemoryInternalId(Name,65u)?Name:"invalid");
    bool Ok=xworkPermissionResourceWriterAdd(Writer,XWORK_RESOURCE_SECRET,
        Use?XWORK_RESOURCE_ACCESS_USE:XWORK_RESOURCE_ACCESS_WRITE,Ref);
    if (Ok && Use) {
        xstrview Program;
        bool Known=xrtValueGetString(xrtValueArrayGet(MdoAgentConfigGet(Args,"argv"),0),&Program);
        Ok=xworkPermissionResourceWriterAdd(Writer,XWORK_RESOURCE_COMMAND,
            XWORK_RESOURCE_ACCESS_EXECUTE,Known && Program.Size?Program.Data:"invalid");
    }
    xrtValueRelease(Args);
    if (Ok) return XWORK_RESULT_OK;
    MdoAgentsError(Error,XWORK_ERROR_LIMIT,"Cannot describe credential permission");
    return XWORK_RESULT_ERROR;
}

static xwork_result MdoAgentCredentialCall(void* Data,const xwork_tool_context* C,
    cstr Input,xwork_tool_output* Output,xwork_error* Error)
{
    MdoAgentOwner* Owner=Data;
    bool Save=!strcmp(C->sToolName,"credential_save");
    bool Use=!strcmp(C->sToolName,"credential_exec");
    bool Success=false;
    char Report[5120]={0};
    xvalue* Args=xrtJsonParse(xrtStrView(Input));
    cstr Name=MdoAgentConfigText(Args,"name");
    cstr Failure=NULL;
    MdoCredentialView View;
    if (C->pAgent!=Owner->RootAgent || !Owner->ProductSession[0] ||
        !MdoAgentCredentialAllowed(Owner,Use?"exec":Save?"write":"read"))
        Failure="credential_disabled";
    else if (!Args || xrtValueType(Args)!=XVALUE_OBJECT ||
        ((Save || Use) && !MdoMemoryInternalId(Name,65u))) Failure="credential_invalid";
    else if (Use) Failure=MdoAgentCredentialExec(Owner,C,Args,Name,Report,&Success);
    else if (Save) {
        char* Secret=xrtValueCount(Args)==3u?MdoAgentCredentialSpan(Owner->LlmSession,
            MdoAgentConfigText(Args,"after"),MdoAgentConfigText(Args,"before")):NULL;
        Failure=Secret?MdoMemoryCredentials(Owner->ProductProject,MDO_CRED_ADD,NULL,
            Name,Secret,&View,NULL):"credential_span_invalid";
        MdoSecretRelease(&Secret);
        if (!Failure) {
            snprintf(Report,sizeof(Report),"Saved @credential/%s on this device. Record only the alias and purpose.",Name);
            Success=true;
        }
    } else {
        Failure=MdoMemoryCredentials(Owner->ProductProject,MDO_CRED_LIST,NULL,NULL,NULL,&View,NULL);
        if (!Failure && !View.Enabled) Failure="credential_disabled";
        if (!Failure) {
            size_t At=0;
            for (size_t i=0;i<View.Count;++i)
                At+=(size_t)snprintf(Report+At,sizeof(Report)-At,"@credential/%s\n",View.Names[i]);
            if (!At) strcpy(Report,"No saved project credentials.");
            Success=true;
        }
    }
    xrtValueRelease(Args);
    if (Failure) snprintf(Report,sizeof(Report),"%s. No change or process started. "
        "Do not repeat this request or put a secret in files or arguments. Continue independent work. "
        "If needed, ask the user to manage the credential in local project memory settings.",Failure);
    if (xworkToolOutputSet(Output,Success,Report)) return XWORK_RESULT_OK;
    MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"Cannot prepare credential receipt");
    return XWORK_RESULT_ERROR;
}

/* Installed only on root runs after extension, role and effect filtering,
 * outside the delegation snapshot. No additional capability for service API. */
static bool MdoAgentCredentialTools(MdoAgentSession* Session,const MdoModuleAgentInfo* Role,
    xwork_tool_effects Effects,xwork_error* Error)
{
    MdoAgentOwner* Owner=Session->Owner;
    if (!Owner->MemoryEnabled || !Owner->ProductProject[0] || !Owner->ProductSession[0]) return true;
    MdoCredentialView View;
    bool Enabled=(Effects & XWORK_TOOL_EFFECT_SECRETS) &&
        !MdoMemoryCredentials(Owner->ProductProject,MDO_CRED_LIST,NULL,NULL,NULL,&View,NULL)
        && View.Enabled;
    static const struct {cstr Name,Base,Help,Schema; xwork_tool_effects Effect;} Tools[]={
        {"credential_list","read","List this project's local credential aliases only when needed for an authorized task.",
         "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",XWORK_TOOL_EFFECT_READ},
        {"credential_save","write","Only on explicit user request, save a new local project credential. "
         "Use a nonsecret ASCII alias (letters, digits, dot, dash, underscore, max 64). "
         "Select one line's secret in the latest user message by the unique literal text immediately "
         "after which it starts (after) and before which it ends (before). Empty means start/end of message. "
         "Never put the secret in arguments or files. Use local settings if ambiguous.",
         "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"after\":{\"type\":\"string\"},"
         "\"before\":{\"type\":\"string\"}},\"required\":[\"name\",\"after\",\"before\"],\"additionalProperties\":false}",
         XWORK_TOOL_EFFECT_WORKSPACE_WRITE|XWORK_TOOL_EFFECT_SECRETS},
        {"credential_exec","exec","Run one trusted program in the workspace for the user's authorized task. "
         "Pass a bare project credential alias as name. Only this child receives environment variable MDO_CREDENTIAL. "
         "argv starts with the executable. Never print, persist or put the credential in argv. Exit status only, timeout 600s.",
         "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\","
         "\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":256}},"
         "\"required\":[\"name\",\"argv\"],\"additionalProperties\":false}",XWORK_TOOL_EFFECT_PROCESS|XWORK_TOOL_EFFECT_SECRETS}
    };
    xwork_tool_catalog* Catalog=xworkAgentToolCatalogSnapshot(Session->Agent);
    if (!Catalog) return false;
    bool Ok=true,Changed=false;
    for (size_t i=0;Ok && i<sizeof(Tools)/sizeof(*Tools);++i) {
        bool Present=false,Owned=false;
        for (size_t j=0;j<xworkToolCatalogCount(Catalog);++j) {
            xwork_tool_info Info={0};
            if (xworkToolCatalogToolAt(Catalog,j,&Info) && !strcmp(Info.sName,Tools[i].Name)) {
                Present=true;
                Owned=Info.sSource && !strcmp(Info.sSource,"mdo.credentials");
            }
        }
        bool Wanted=Enabled && !(Tools[i].Effect & ~Effects) &&
            MdoAgentsToolSelected(Role,Tools[i].Name) &&
            MdoAgentsCatalogHasTool(Catalog,Tools[i].Base,Tools[i].Effect);
        if (Wanted && !Present) {
            xwork_tool_definition Tool={0};
            Tool.sName=Tools[i].Name;
            Tool.sSource="mdo.credentials";
            Tool.sDescription=Tools[i].Help;
            Tool.sParametersJson=Tools[i].Schema;
            Tool.bStrict=true;
            Tool.uEffects=Tools[i].Effect;
            Tool.pUserData=Owner;
            Tool.OnExecute=MdoAgentCredentialCall;
            if (Tools[i].Effect & XWORK_TOOL_EFFECT_SECRETS)
                Tool.OnDescribePermissions=MdoAgentCredentialPermissions;
            Ok=xworkAgentRegisterTool(Session->Agent,&Tool,Error);
            Changed=true;
        } else if (!Wanted && Owned) {
            Ok=xworkAgentUnregisterTool(Session->Agent,Tools[i].Name,Error);
            Changed=true;
        }
    }
    xworkToolCatalogRelease(Catalog);
    if (Ok && Changed) {
        Catalog=xworkAgentToolCatalogSnapshot(Session->Agent);
        if (!Catalog) return false;
        Session->ToolCount=xworkToolCatalogCount(Catalog);
        Session->ToolCatalogGeneration=xworkToolCatalogGeneration(Catalog);
        xworkToolCatalogRelease(Catalog);
    }
    return Ok;
}

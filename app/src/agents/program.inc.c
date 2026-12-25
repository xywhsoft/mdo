static bool MdoAgentsCanDelegate(const MdoModuleAgentInfo* Parent,const MdoModuleAgentInfo* Child)
{
    if(!(Parent->Flags&MDO_AGENT_ALLOW_DELEGATION))return false;
    xvalue* Config=Parent->ConfigurationJson?xrtJsonParse(xrtStrView(Parent->ConfigurationJson)):NULL;
    const xvalue* Delegation=MdoAgentConfigGet(Config,"delegation");
    cstr Short=!strncmp(Child->Id,"subagent.",9)?Child->Id+9:!strncmp(Child->Id,"agent.",6)?Child->Id+6:Child->Id;
    const xvalue* Allow=MdoAgentConfigGet(Delegation,"allow"),*Deny=MdoAgentConfigGet(Delegation,"deny");
    bool Ok=(MdoAgentsListMatch(Allow,Child->Id,true)||MdoAgentsListMatch(Allow,Short,false)||(Child->ExtensionId&&MdoAgentsListMatch(Allow,Child->ExtensionId,false))) &&
        !MdoAgentsListMatch(Deny,Child->Id,false) && !MdoAgentsListMatch(Deny,Short,false) && !(Child->ExtensionId&&MdoAgentsListMatch(Deny,Child->ExtensionId,false));
    xrtValueRelease(Config);return Ok;
}
static bool MdoAgentsApplyMcpSelection(MdoAgentOwner* Owner,xwork_agent* Agent,const MdoModuleAgentInfo* Definition,xwork_error* Error)
{
    xvalue* Config=Definition->ConfigurationJson?xrtJsonParse(xrtStrView(Definition->ConfigurationJson)):NULL;
    bool Ok=!Config||MdoAgentsBindMcp(Owner,Definition,Config,Error);const xvalue* Selected=MdoAgentConfigGet(Config,"mcp_servers");
    if(Ok&&Selected){
        const char* Ids[128];size_t N=xrtValueCount(Selected);
        for(size_t I=0;I<N;I++){xstrview Id;xrtValueGetString(xrtValueArrayGet(Selected,I),&Id);Ids[I]=Id.Data;}
        Ok=MdoMcpConfigureRoleScoped(Agent,Owner->Workspace,Owner->ProductProject,Ids,N,Error);
    }
    else if(Ok&&Agent==Owner->RootAgent&&!Definition->HasProgram)Ok=MdoMcpConfigureAgent(Agent,Owner->Workspace,Error);
    xrtValueRelease(Config);return Ok;
}
static char* MdoAgentsLegacyPrompt(cstr Previous)
{
    char* Text=Previous?xrtStrDup(Previous):NULL;
    if(Text){
        const char* Prefix="<mdo_mcp_capabilities>\nThe following enabled MCP services";
        const char* Closing="</mdo_mcp_capabilities>";char* Start;
        /* Other context sources can follow the live block. Remove complete
         * owned blocks wherever they occur, including copies from old opens. */
        while((Start=strstr(Text,Prefix))!=NULL){
            char* End=strstr(Start+strlen(Prefix),Closing);if(!End)break;
            End+=strlen(Closing);
            if(!*End)while(Start>Text&&(Start[-1]=='\n'||Start[-1]=='\r'))Start--;
            memmove(Start,End,strlen(End)+1);
        }
    }
    return Text;
}
static MdoAgentInstance* MdoAgentsInstance(MdoAgentOwner* Owner,xwork_agent_extension_context* Native,xwork_error* Error)
{
    if(!Native->sDefinitionId)return NULL;
    xrtMutexLock(Owner->InstanceLock);
    for(MdoAgentInstance* I=Owner->Instances;I;I=I->Next)if(I->Agent==Native->pAgent){xrtMutexUnlock(Owner->InstanceLock);return I;}
    MdoAgentInstance* Instance=xrtCalloc(1,sizeof(*Instance));
    if(Instance){
        Instance->Agent=Native->pAgent;Instance->Ledger=Native->pSession;
        Instance->Model=Owner->RootModel;Instance->Definition.Size=sizeof(Instance->Definition);
        if(!MdoModuleCatalogAgentFind(Owner->Modules,Native->sDefinitionId,&Instance->Definition)){xrtFree(Instance);Instance=NULL;}
    }
    if(Instance){
        Instance->Configuration=Instance->Definition.ConfigurationJson?xrtJsonParse(xrtStrView(Instance->Definition.ConfigurationJson)):xrtValueObject();
        Instance->State=xrtValueObject();
        char SettingsError[512]={0};
        Instance->ExtensionSettings=MdoModuleAgentSettings(Native->pAgent,0,0,Instance->Definition.ExtensionId,SettingsError);
        /* Preserve recovered pre-v1 pinned contexts, while all new v1 roles
         * rebuild from their independently addressable sources. */
        if(!xrtValueCount(MdoAgentConfigGet(MdoAgentConfigGet(Instance->ExtensionSettings,"$mdo"),"templates")) &&
            !Instance->Definition.HasProgram && !MdoAgentConfigGet(Instance->Configuration,"schema") &&
            !MdoAgentConfigGet(Instance->Configuration,"context") && Native->pAgent==Owner->RootAgent){
            cstr Previous=xllmSessionGetSystemPrompt(Native->pSession);
            Instance->LegacyPrompt=MdoAgentsLegacyPrompt(Previous);
            /* The base context remains pinned. Replace our last live MCP
             * block on recovery, so restarts cannot accumulate stale copies. */
        }
        if(!Instance->Configuration||!Instance->State||!Instance->ExtensionSettings){xrtValueRelease(Instance->Configuration);xrtValueRelease(Instance->State);xrtValueRelease(Instance->ExtensionSettings);xrtFree(Instance->LegacyPrompt);xrtFree(Instance);Instance=NULL;if(SettingsError[0])MdoAgentsError(Error,XWORK_ERROR_CONTEXT,SettingsError);}
    }
    if(Instance){Instance->Next=Owner->Instances;Owner->Instances=Instance;}
    xrtMutexUnlock(Owner->InstanceLock);
    if(!Instance)MdoAgentsError(Error,XWORK_ERROR_CONTEXT,"cannot bind the role's owned runtime state");
    return Instance;
}
static void MdoAgentsFrame(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xcancel* Cancel,uint64 Deadline,xvalue* Plan,mdo_agent_context_v1* Frame)
{
    memset(Frame,0,sizeof(*Frame));Frame->Size=sizeof(*Frame);Frame->AbiVersion=MDO_MODULE_ABI_VERSION;
    Frame->AgentId=Instance->Definition.Id;Frame->ProjectId=Owner->ProductProject;
    Frame->SessionId=Owner->ProductSession;Frame->WorkspaceRoot=Owner->Workspace;
    Frame->ConfigurationJson=Instance->Definition.ConfigurationJson;
    Frame->Namespace=Owner->Namespace;Frame->MemberId=Owner->MemberId;
    Frame->CancelToken=Cancel;Frame->Deadline=Deadline;
    Frame->State=Instance->State;Frame->ContextPlan=Plan;
}
static bool MdoAgentsProgramEvent(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xwork_agent_extension_context* Native,xvalue* Plan,mdo_agent_phase Phase,xwork_error* Error)
{
    mdo_agent_context_v1 Frame;MdoAgentsFrame(Owner,Instance,Native->pCancel,Native->uDeadline,Plan,&Frame);
    Frame.ToolEvent=Native->pToolEvent;
    return MdoModuleCatalogAgentEvent(Owner->Modules,Instance->Definition.Id,Phase,&Frame,Instance->Agent,Error);
}
static bool MdoAgentsRefreshContext(MdoAgentOwner*,MdoAgentInstance*,xwork_agent_extension_context*,bool,xwork_error*);
static void MdoAgentsLifecycleNotify(MdoAgentOwner* Owner,MdoAgentActiveFrame* Active,mdo_agent_phase Phase,const xwork_event* Event){
    mdo_agent_context_v1 Frame;MdoAgentsFrame(Owner,Active->Instance,Active->Cancel,Active->Deadline,Active->Instance->Plan,&Frame);Frame.Event=Event;
    if((Phase>=MDO_AGENT_RUN_FINISHED&&Phase<=MDO_AGENT_RUN_CANCELLED)||Phase==MDO_AGENT_DELEGATE_FINISHED){
        Frame.OutcomeAvailable=true;Frame.Outcome=Active->Status==XWORK_RESULT_OK?MDO_RESULT_OK:Active->Status==XWORK_RESULT_CANCELLED?MDO_RESULT_CANCELLED:Active->Status==XWORK_RESULT_TIMEOUT?MDO_RESULT_TIMEOUT:Active->Status==XWORK_RESULT_LIMIT?MDO_RESULT_LIMIT:MDO_RESULT_ERROR;
        Frame.Error=Active->Error;
    }
    xwork_error Ignored;xworkErrorInit(&Ignored);(void)MdoModuleCatalogAgentEvent(Owner->Modules,Frame.AgentId,Phase,&Frame,Active->Instance->Agent,&Ignored);
}
static void MdoAgentsLifecycleRuntime(MdoAgentOwner* Owner,const xwork_event* Event){
    mdo_agent_phase Phase=0;
    switch(Event->eKind){
    case XWORK_EVENT_AGENT_START:Phase=MDO_AGENT_RUN_STARTED;break;
    case XWORK_EVENT_AGENT_DONE:Phase=Event->bSuccess?MDO_AGENT_RUN_FINISHED:MDO_AGENT_RUN_FAILED;break;
    case XWORK_EVENT_COMPACTION_START:Phase=MDO_AGENT_COMPACTION_STARTED;break;
    case XWORK_EVENT_COMPACTION_DONE:Phase=MDO_AGENT_COMPACTION_FINISHED;break;
    case XWORK_EVENT_COMPACTION_REJECTED:Phase=MDO_AGENT_COMPACTION_REJECTED;break;
    default:return;
    }
    /* The active stack binds callbacks to their actual synchronous run scope.
     * Nested foreground children push a new frame; background children own a
     * different thread. No workspace or role-name guessing is involved. */
    uint64 Thread=xrtThreadCurrentId();MdoAgentActiveFrame* Active=NULL;
    xrtMutexLock(Owner->InstanceLock);
    for(MdoAgentActiveFrame* A=Owner->ActiveFrames;A;A=A->Next)if(A->Thread==Thread){Active=A;break;}
    bool Notify=Active!=NULL;
    if(Active&&Phase==MDO_AGENT_RUN_STARTED){Notify=!Active->Started;Active->Started=true;}
    if(Active&&Event->eKind==XWORK_EVENT_AGENT_DONE){
        Active->Settled=true;Notify=false;
        xwork_event* D=&Active->Completion;memset(D,0,sizeof(*D));D->eKind=Event->eKind;D->uSchemaVersion=Event->uSchemaVersion;D->uEventId=Event->uEventId;
        D->uAgentId=Event->uAgentId;D->uRunId=Event->uRunId;D->uParentRunId=Event->uParentRunId;D->uAgentDepth=Event->uAgentDepth;D->uTaskId=Event->uTaskId;D->uDelegationId=Event->uDelegationId;
        D->bSuccess=Event->bSuccess;D->iOccurredAtUs=Event->iOccurredAtUs;D->tUsage=Event->tUsage;D->bMetadataTruncated=true;
    }
    xrtMutexUnlock(Owner->InstanceLock);
    if(Notify){
        if(Phase==MDO_AGENT_RUN_STARTED&&Active->Instance->Agent!=Owner->RootAgent)MdoAgentsLifecycleNotify(Owner,Active,MDO_AGENT_DELEGATE_ACCEPTED,Event);
        MdoAgentsLifecycleNotify(Owner,Active,Phase,Event);
    }
}
static xwork_result MdoAgentsLifecyclePrepare(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xwork_agent_extension_context* Native,xwork_error* Error){
    if(!MdoModuleAgentBindContext(Native->pAgent,Owner->ProductProject,Owner->ProductSession)){MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot bind the Agent configuration scope");return XWORK_RESULT_ERROR;}
    MdoAgentActiveFrame* Active=&Instance->Active;
    memset(Active,0,sizeof(*Active));
    Active->Instance=Instance;
    Active->Thread=xrtThreadCurrentId();
    Active->Cancel=Native->pCancel;
    Active->Deadline=Native->uDeadline;
    Native->pRunData=Active;
    xrtMutexLock(Owner->InstanceLock);
    Active->Next=Owner->ActiveFrames;
    Owner->ActiveFrames=Active;
    xrtMutexUnlock(Owner->InstanceLock);
    MdoModuleAgentSetMemberContext(Native->pAgent,NULL,0,Owner->Namespace,Owner->MemberId);
    MdoModuleAgentSettingsBegin(Native->pAgent);
    xrtValueRelease(Instance->ExtensionSettings);Instance->ExtensionSettings=NULL;
    Instance->RunModelCalls=0;
    memset(&Instance->Observations,0,sizeof(Instance->Observations));
    Instance->RestoreReports=Native->bResume && Instance->Agent==Owner->RootAgent;
    if(Instance->Agent==Owner->RootAgent){
        xrtMutexLock(Owner->InstanceLock);
        memcpy(Instance->Observations.Stopped,Owner->Turn.Repeat,sizeof(Owner->Turn.Repeat));
        xrtMutexUnlock(Owner->InstanceLock);
        if(Instance->Observations.Stopped[0])Instance->Observations.Repeats=4;
    }
    return MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_RUN_PREPARE,Error) &&
        MdoAgentsRefreshContext(Owner,Instance,Native,true,Error) ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static void MdoAgentsLifecycleFinish(MdoAgentOwner* Owner,const xwork_agent_extension_context* Native)
{
    MdoAgentActiveFrame* Active=Native->pRunData;
    if(!Active)return;
    Active->Status=Native->eRunResult;
    Active->Error=Native->pRunError;
    mdo_agent_phase Phase=Active->Status==XWORK_RESULT_OK ? MDO_AGENT_RUN_FINISHED :
        Active->Status==XWORK_RESULT_CANCELLED ? MDO_AGENT_RUN_CANCELLED : MDO_AGENT_RUN_FAILED;
    MdoAgentsLifecycleNotify(Owner,Active,Phase,Active->Settled?&Active->Completion:NULL);
    if(Active->Instance->Agent!=Owner->RootAgent)
        MdoAgentsLifecycleNotify(Owner,Active,MDO_AGENT_DELEGATE_FINISHED,Active->Settled?&Active->Completion:NULL);
    xrtMutexLock(Owner->InstanceLock);
    MdoAgentActiveFrame** At=&Owner->ActiveFrames;
    while(*At && *At!=Active)At=&(*At)->Next;
    if(*At)*At=Active->Next;
    memset(Active,0,sizeof(*Active));
    xrtMutexUnlock(Owner->InstanceLock);
}

static bool MdoAgentsRefreshContext(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xwork_agent_extension_context* Native,bool Force,xwork_error* Error)
{
    const xvalue* McpSpec=MdoAgentsSourceSpec(Instance->Configuration,"mcp.instructions");
    bool Refresh=Force || !Instance->Plan || xrtValueCount(MdoModuleCatalogPromptContributions(Owner->Modules)) || MdoAgentsSourceEnabled(McpSpec,MdoAgentsMcpAvailable(&Instance->Definition,Native));
    const xvalue* Context=MdoAgentConfigGet(Instance->Configuration,"context");
    for(size_t I=0;!Refresh && I<xrtValueCount(Context);I++){
        const xvalue* Spec=xrtValueObjectAt(Context,I,NULL);
        cstr Policy=MdoAgentConfigText(Spec,"refresh");if(Policy&&!strcmp(Policy,"request"))Refresh=true;
    }
    MdoMemoryIndexStamp Next[2]={0};
    Instance->MemoryChanges=MdoAgentsCheckIndexes(Owner,Instance,Next);
    if(!Refresh && !Instance->MemoryChanges)return true;
    if(Instance->MemoryChanges && Instance->LegacyPrompt &&
       !MdoAgentsRefreshLegacyMemory(Owner,Instance,Error))return false;
    xvalue* Plan=NULL;
    if(Force){xrtValueRelease(Instance->SourcePlan);Instance->SourcePlan=NULL;}
    if(!MdoAgentsContextCollect(Owner,Instance,&Instance->Definition,Native,&Plan,Error))return false;
    xvalue* SourcePlan=MdoAgentConfigClone(Plan);
    if(!SourcePlan){xrtValueRelease(Plan);return false;}
    if(!MdoAgentsProgramEvent(Owner,Instance,Native,Plan,MDO_AGENT_CONTEXT,Error)){xrtValueRelease(SourcePlan);xrtValueRelease(Plan);return false;}
    char* System=MdoAgentsContextRender(Plan,"system",Error);
    char* User=System?MdoAgentsContextRender(Plan,"user",Error):NULL;
    xllm_error ModelError;
    bool Ok=System && User && xllmSessionSetSystemPrompt(Native->pSession,System,&ModelError);
    if(Ok) {
        /* RUN_PREPARE precedes xwork's recovery check. A synthetic user
         * contribution must wait until the real turn has been admitted. */
        xrtFree(Instance->PendingRoleContext);
        Instance->PendingRoleContext=User[0]?xrtFormat("<role_context>\n%s\n</role_context>",User):NULL;
        if (User[0] && !Instance->PendingRoleContext) {
            MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot prepare role context");
            Ok=false;
        }
    }
    if(Ok){
        memcpy(Instance->MemoryIndexes,Next,sizeof(Next));
        xrtValueRelease(Instance->SourcePlan);Instance->SourcePlan=SourcePlan;SourcePlan=NULL;
        xrtMutexLock(Owner->InstanceLock);xvalue* Old=Instance->Plan;Instance->Plan=Plan;Plan=NULL;xrtMutexUnlock(Owner->InstanceLock);xrtValueRelease(Old);
    } else if(Error && Error->eCode==XWORK_ERROR_NONE)MdoAgentsModelError(Error,&ModelError,"cannot apply the role context plan");
    xrtFree(System);xrtFree(User);xrtValueRelease(SourcePlan);xrtValueRelease(Plan);return Ok;
}
static bool MdoAgentsAppendRoleContext(MdoAgentInstance* Instance,xllm_session* Session,xwork_error* Error)
{
    char* Note=Instance->PendingRoleContext;
    if (!Note) return true;
    bool Same=false;
    for (size_t i=xllmSessionEntryCount(Session);i;) {
        xllm_session_entry_view Entry={0};Entry.iSize=sizeof(Entry);
        if (!xllmSessionEntryAt(Session,--i,&Entry)) goto failed;
        const xllm_message* M=Entry.pMessage;
        if (!Entry.bActive || !(Entry.uFlags&XLLM_SESSION_ENTRY_SYNTHETIC) ||
            !M || M->eRole!=XLLM_ROLE_USER || !M->sContent ||
            strncmp(M->sContent,"<role_context>\n",15)) continue;
        Same=!strcmp(M->sContent,Note);
        break;
    }
    if (!Same && !xllmSessionAddText(Session,xllmSessionCurrentTurn(Session),
            XLLM_ROLE_USER,Note,XLLM_SESSION_ENTRY_SYNTHETIC)) goto failed;
    xrtFree(Note);
    Instance->PendingRoleContext=NULL;
    return true;
failed:
    MdoAgentsError(Error,XWORK_ERROR_CONTEXT,"cannot append role context to the active turn");
    return false;
}
#include "mcp_pins.inc.c"

static bool MdoAgentsRefreshRevocations(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xwork_error* Error)
{
    MdoModuleCatalog* Live=MdoModuleCatalogSnapshot();
    xvalue* Revoked=xrtValueObject();
    xvalue* Selections=xrtValueObject();
    bool Ok=Live&&Revoked&&Selections&&MdoAgentsMcpRevocations(Owner,Instance,Revoked);
    char Why[512]={0};
    for(size_t i=0;Ok&&i<MdoModuleCatalogToolCount(Owner->Modules);i++){
        MdoModuleToolInfo T={.Size=sizeof(T)};
        if(!MdoModuleCatalogToolAt(Owner->Modules,i,&T)||!T.ExtensionId)continue;
        cstr Kind=MdoExtensionRefKind(T.ExtensionId);
        if(!Kind)continue;
        const xvalue* Flags=xrtValueObjectGet(Selections,xrtStrView(Kind));
        if(!Flags){
            xvalue* Loaded=NULL;
            if(!MdoExtensionsProjectFlags(Owner->Workspace,Kind,&Loaded,Why)){
                Ok=false;
                break;
            }
            Ok=xrtValueObjectSetNew(Selections,xrtStrView(Kind),Loaded?Loaded:xrtValueObject());
            if(!Ok)break;
            Flags=xrtValueObjectGet(Selections,xrtStrView(Kind));
        }
        bool Enabled=true;
        const xvalue* Setting=xrtValueObjectGet(Flags,xrtStrView(T.ExtensionId));
        if(Setting&&!xrtValueGetBool(Setting,&Enabled))Enabled=false;
        if(Enabled&&MdoModuleCatalogGeneration(Owner->Modules)!=MdoModuleCatalogGeneration(Live)){
            Enabled=false;
            for(size_t j=0;j<MdoModuleCatalogToolCount(Live);j++){
                MdoModuleToolInfo Current={.Size=sizeof(Current)};
                if(MdoModuleCatalogToolAt(Live,j,&Current)&&Current.ExtensionId&&
                   !strcmp(Current.Id,T.Id)&&!strcmp(Current.ExtensionId,T.ExtensionId)){
                    Enabled=true;
                    break;
                }
            }
        }
        if(!Enabled)Ok=xrtValueObjectSetNew(Revoked,xrtStrView(T.Id),xrtValueBool(true));
    }
    MdoModuleCatalogRelease(Live);
    xrtValueRelease(Selections);
    if(!Ok){
        xrtValueRelease(Revoked);
        MdoAgentsError(Error,XWORK_ERROR_IO,Why[0]?Why:"cannot refresh project tool permissions");
        return false;
    }
    xrtValueRelease(Instance->RevokedTools);
    Instance->RevokedTools=Revoked;
    return true;
}

static bool MdoAgentsRequestOptions(MdoAgentInstance* Instance,xwork_model_route* Request,char** Extra,xwork_error* Error)
{
    const xvalue* Options=MdoAgentConfigGet(Instance->Configuration,"model_options");
    const xvalue* Value=MdoAgentConfigGet(Options,"temperature");
    if(Value){double Number=0;int64 Integer=0;if(!xrtValueGetFloat(Value,&Number)){if(!xrtValueGetInt(Value,&Integer))goto invalid;Number=(double)Integer;}if(Number<0||Number>2)goto invalid;Request->bHasTemperature=true;Request->fTemperature=Number;}
    Value=MdoAgentConfigGet(Options,"top_p");
    if(Value){double Number=0;int64 Integer=0;if(!xrtValueGetFloat(Value,&Number)){if(!xrtValueGetInt(Value,&Integer))goto invalid;Number=(double)Integer;}if(Number<0||Number>1)goto invalid;Request->bHasTopP=true;Request->fTopP=Number;}
    if (!MdoAgentConfigBool(Options,"parallel_tool_calls",true)) Request->bDisableParallel=true;
    Value=MdoAgentConfigGet(Options,"extra_body");
    if(Value){
        *Extra=xrtJsonStringify(Value,false,NULL);
        if(!*Extra)goto invalid;
        Request->sExtraBodyJson=*Extra;
    }
    cstr Choice=MdoAgentConfigText(Options,"tool_choice");
    if(Choice){if(!strcmp(Choice,"auto"))Request->eToolChoice=XLLM_TOOL_CHOICE_AUTO;else if(!strcmp(Choice,"none"))Request->eToolChoice=XLLM_TOOL_CHOICE_NONE;else if(!strcmp(Choice,"required"))Request->eToolChoice=XLLM_TOOL_CHOICE_REQUIRED;else {Request->eToolChoice=XLLM_TOOL_CHOICE_NAMED;Request->sNamedTool=Choice;}}
    return true;
invalid:MdoAgentsError(Error,XWORK_ERROR_CONTEXT,"invalid model_options in role configuration");return false;
}
static bool MdoAgentsShortHash(xsha256* Hash,char Text[17])
{
    uint8 Bytes[32];
    static const char Hex[]="0123456789abcdef";
    if(!xrtSha256Final(Hash,Bytes))return false;
    for(size_t i=0;i<8;i++){
        Text[i*2]=Hex[Bytes[i]>>4];
        Text[i*2+1]=Hex[Bytes[i]&15];
    }
    Text[16]=0;
    return true;
}

/* Compare the actual ordered model input, without retaining prompts, tool
 * parameters or results. These local digests are not provider cache keys. */
static void MdoAgentsMeasureCatalog(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    const xwork_model_view* Request,MdoModelInputEstimate* Result,bool Replacement)
{
    xsha256 Tools,System,Mcp;
    xrtSha256Init(&Tools);xrtSha256Init(&System);xrtSha256Init(&Mcp);
    Result->ToolCount=Request->iToolCount;
    for(size_t i=0;i<Request->iToolCount;i++){
        const xwork_model_tool_view* T=&Request->pTools[i];
        if(!strcmp(T->sName,"goal"))Result->GoalPresent=true;
        if(!MdoAgentRecoveryHashString(&Tools,T->sName) ||
           !MdoAgentRecoveryHashString(&Tools,T->sDescription?T->sDescription:"") ||
           !MdoAgentRecoveryHashString(&Tools,T->sParametersJson?T->sParametersJson:"") ||
           !MdoAgentRecoveryHashUInt64(&Tools,T->bStrict))return;
        if(!strncmp(T->sName,"mcp__",5)){
            Result->McpCount++;
            if(!MdoAgentRecoveryHashString(&Mcp,T->sName) ||
               !MdoAgentRecoveryHashString(&Mcp,T->sParametersJson?T->sParametersJson:""))return;
        }
    }
    for(size_t i=0;i<Request->iMessageCount;i++){
        const xwork_model_message_view* M=&Request->pMessages[i];
        if(M->eRole!=XLLM_ROLE_SYSTEM)continue;
        if(!MdoAgentRecoveryHashString(&System,M->sContent?M->sContent:"") ||
           !MdoAgentRecoveryHashUInt64(&System,M->iPartCount))return;
    }
    if(!MdoAgentsShortHash(&System,Result->SystemHash) || !MdoAgentsShortHash(&Mcp,Result->McpHash) ||
       !MdoAgentsShortHash(&Tools,Result->ToolHash))return;
    xrtMutexLock(Owner->InstanceLock);
    Result->GoalBound=Instance->Agent==Owner->RootAgent && Owner->GoalBound;
    const MdoModelInputEstimate* Last=&Instance->InputEstimate;
    cstr Change=Replacement?"model_switch":!Last->ToolHash[0]?"initial":
        !strcmp(Last->ToolHash,Result->ToolHash)?"stable":
        xrtValueCount(Instance->RevokedTools)?"scope":
        strcmp(Last->McpHash,Result->McpHash)?"mcp":"role_or_config";
    snprintf(Result->ToolChange,sizeof(Result->ToolChange),"%s",Change);
    xrtMutexUnlock(Owner->InstanceLock);
}

static xvalue* MdoAgentsMeasuredPreview(const xwork_model_view* Request,MdoModelInputEstimate* Estimate)
{
    memset(Estimate,0,sizeof(*Estimate));
    xvalue* Data=xrtValueObject(),*Messages=xrtValueArray(),*Tools=xrtValueArray();
    size_t Budget=1024u*1024u;bool Truncated=false;
    bool Ok=Data && Messages && Tools && MdoAgentsPlanPut(Data,"model",Request->sModel) &&
        MdoAgentsPlanPut(Data,"reasoning_effort",Request->sReasoningEffort);
    for(size_t I=0;Ok && I<Request->iMessageCount;I++){
        const xwork_model_message_view* Message=&Request->pMessages[I];
        uint64 Count=Message->uTokens;
        switch(Message->eRole){
        case XLLM_ROLE_SYSTEM: Estimate->System+=Count; break;
        case XLLM_ROLE_USER: Estimate->User+=Count; break;
        case XLLM_ROLE_ASSISTANT: Estimate->Assistant+=Count; break;
        case XLLM_ROLE_TOOL: Estimate->Results+=Count; break;
        }
        xvalue* Item=xrtValueObject();cstr Text=Message->sContent?Message->sContent:"";size_t N=strlen(Text);
        if(N>Budget){N=Budget;while(N&&((unsigned char)Text[N]&0xc0)==0x80)--N;Truncated=true;}Budget-=N;
        Ok=Item && xrtValueObjectSetNew(Item,XRT_STR_LITERAL("role"),xrtValueInt(Message->eRole)) &&
            xrtValueObjectSetNew(Item,XRT_STR_LITERAL("text"),xrtValueString(xrtStrViewN(Text,N))) &&
            xrtValueObjectSetNew(Item,XRT_STR_LITERAL("tool_calls"),xrtValueUInt(Message->iToolCallCount)) &&
            xrtValueObjectSetNew(Item,XRT_STR_LITERAL("parts"),xrtValueUInt(Message->iPartCount)) && xrtValueArrayAppend(Messages,Item);
        xrtValueRelease(Item);
    }
    for(size_t I=0;Ok && I<Request->iToolCount;I++){
        const xwork_model_tool_view* Tool=&Request->pTools[I];
        Ok=xrtValueArrayAppendNew(Tools,xrtValueString(xrtStrView(Tool->sName)));
    }
    Estimate->Tools=Request->uToolTokens;
    if(Ok)Ok=xrtValueObjectSet(Data,XRT_STR_LITERAL("messages"),Messages) && xrtValueObjectSet(Data,XRT_STR_LITERAL("tools"),Tools) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("estimated_input_tokens"),xrtValueUInt(Request->uDemandTokens)) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("max_output_tokens"),xrtValueUInt(Request->uMaxOutputTokens)) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("preview_truncated"),xrtValueBool(Truncated));
    xrtValueRelease(Messages);xrtValueRelease(Tools);if(!Ok){xrtValueRelease(Data);Data=NULL;}return Data;
}
/* Check the delivered request after the driver and role hooks, separately
 * from execution-time permissions. Compaction meta-requests have no tools. */
static cstr MdoAgentsGoalContract(const MdoAgentOwner* Owner, const xwork_model_view* Request,
    const xwork_tool_info* Native, bool Capable)
{
    const xwork_model_tool_view* Goal = NULL;
    for (size_t i = 0; i < Request->iToolCount; ++i) {
        const xwork_model_tool_view* Tool = &Request->pTools[i];
        if (!Tool->sName || !Tool->sName[0]) return "invalid_tool_name";
        if (strcmp(Tool->sName, "goal")) continue;
        if (Goal) return "duplicate_goal_tool";
        Goal = Tool;
    }
    if (Owner->GoalRequired && !Capable) return "goal_requires_tool_capable_model";
    if (Owner->GoalRequired && (Request->eToolChoice == XLLM_TOOL_CHOICE_NONE ||
        (Request->eToolChoice == XLLM_TOOL_CHOICE_NAMED &&
         (!Request->sNamedTool || strcmp(Request->sNamedTool, "goal"))))) return "goal_tool_choice_conflict";
    if (!Goal) return Owner->GoalRequired ? "goal_missing_from_model_request" : NULL;
    if (!Owner->GoalToolInstalled || !Native || !Native->sSource || strcmp(Native->sSource, "mdo-goals") ||
        Native->uEffects != XWORK_TOOL_EFFECT_SCHEDULE || !Native->sSerialGroup ||
        strcmp(Native->sSerialGroup, "mdo.goal")) return "goal_native_binding_missing";
    if (!Goal->sParametersJson || !Goal->sDescription || !Native->sParametersJson || !Native->sDescription ||
        strcmp(Native->sParametersJson, Owner->GoalSchema) || strcmp(Native->sDescription, Owner->GoalDescription) ||
        strcmp(Goal->sParametersJson, Owner->GoalSchema) || strcmp(Goal->sDescription, Owner->GoalDescription) ||
        Goal->bStrict != Native->bStrict) return "goal_schema_changed";
    return NULL;
}

static bool MdoAgentsValidateTools(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    const xwork_model_view* Request,xwork_error* Error)
{
    xwork_tool_catalog* Catalog = xworkAgentToolCatalogSnapshot(Instance->Agent);
    if (!Catalog) {
        MdoAgentsError(Error, XWORK_ERROR_OUT_OF_MEMORY, "cannot inspect managed tool catalog");
        return false;
    }
    cstr Reason = NULL;
    xwork_tool_info Goal = {0};
    bool Main = Instance->Agent == Owner->RootAgent;
    bool Named = Request->eToolChoice != XLLM_TOOL_CHOICE_NAMED;
    for (size_t i = 0; !Reason && i < Request->iToolCount; ++i) {
        cstr Name = Request->pTools[i].sName;
        if (!Name || !Name[0]) { Reason = "invalid_tool_name"; break; }
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(Name, Request->pTools[j].sName)) {
                Reason = !strcmp(Name, "goal") ? "duplicate_goal_tool" : "duplicate_model_tool";
                break;
            }
        if (Request->sNamedTool && !strcmp(Name, Request->sNamedTool)) Named = true;
        if (xrtValueObjectHas(Instance->RevokedTools,xrtStrView(Name))) {
            Reason = "role request includes a revoked tool";
            break;
        }
        if (strcmp(Name, "goal")) {
            if (!MdoAgentsCatalogHasTool(Catalog,Name,XWORK_TOOL_EFFECT_ALL))
                Reason = "role request names an unavailable managed tool";
        } else if (!Main) Reason = "goal_is_main_only";
        else for (size_t j = 0; j < xworkToolCatalogCount(Catalog); ++j) {
            xwork_tool_info Info = {0};
            if (xworkToolCatalogToolAt(Catalog,j,&Info) && !strcmp(Info.sName,Name)) { Goal = Info; break; }
        }
    }
    if (!Reason && Main) Reason = MdoAgentsGoalContract(Owner, Request, &Goal,
        (Instance->Model.Info.Capabilities & XLLM_CAP_TOOL_CALL_OUT) != 0);
    if (!Reason && (!Named || (!Request->iToolCount && Request->eToolChoice == XLLM_TOOL_CHOICE_REQUIRED)))
        Reason = "model_tool_choice_unavailable";
    xworkToolCatalogRelease(Catalog);
    if (Reason) MdoAgentsError(Error,XWORK_ERROR_POLICY,Reason);
    return !Reason;
}

#include "recovery.inc.c"
#include "observations.inc.c"
static xwork_result MdoAgentsExtension(void* Data,xwork_agent_extension_context* Native,xwork_error* Error)
{
    MdoAgentOwner* Owner=Data;
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RUN_FINISHED){
        MdoAgentsLifecycleFinish(Owner,Native);
        return XWORK_RESULT_OK;
    }
    /* Every descendant inherits the same owner, including runtime-only
     * roles. Reserve on dispatch so request rebuilding is free, compaction
     * counts, and parallel children cannot race through the last slot. */
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RUN_PREPARE && Native->pAgent==Owner->RootAgent){
        xrtMutexLock(Owner->InstanceLock);
        Owner->TaskCalls=Owner->Turn.Calls;
        xrtMutexUnlock(Owner->InstanceLock);
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_CONTEXT){
        xrtMutexLock(Owner->InstanceLock);
        if (Owner->TaskTokenLimit && Owner->Turn.Tokens >= Owner->TaskTokenLimit) {
            xrtMutexUnlock(Owner->InstanceLock);
            return MdoAgentsTaskLimit(Error, XWORK_ERROR_LIMIT, "mdo_task_token_limit",
                "Shared task token budget exhausted. Increase the task budget to continue.");
        }
        bool Available = !Owner->TaskCallLimit || Owner->TaskCalls < Owner->TaskCallLimit;
        xrtMutexUnlock(Owner->InstanceLock);
        if(!Available){
            return MdoAgentsTaskLimit(Error,XWORK_ERROR_LIMIT,"mdo_task_call_limit",
                "Shared task model-call limit reached across the main agent and subagents. Review progress before continuing.");
        }
    }
    if (Owner->GoalToolInstalled && Native->ePhase==XWORK_AGENT_EXTENSION_CONTEXT) {
        xrtMutexLock(Owner->InstanceLock);
        bool Available = Owner->GoalRemaining != 0u;
        xrtMutexUnlock(Owner->InstanceLock);
        if (!Available) {
            MdoAgentsError(Error, XWORK_ERROR_LIMIT, "goal token budget reached");
            return XWORK_RESULT_LIMIT;
        }
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RECOVERY)return MdoAgentsRecoveryPolicy(Owner,Native);
    /* Native SDK clients may publish their own runtime-only child definitions.
     * They retain xwork's policy and lifecycle without becoming module roles. */
    MdoModuleAgentInfo Known={0};Known.Size=sizeof(Known);
    if(!Native->sDefinitionId || !MdoModuleCatalogAgentFind(Owner->Modules,Native->sDefinitionId,&Known))return XWORK_RESULT_OK;
    MdoAgentInstance* Instance=MdoAgentsInstance(Owner,Native,Error);
    if(!Instance)return XWORK_RESULT_ERROR;
    if(Native->ePhase==XWORK_AGENT_EXTENSION_CHILD){
        if(!MdoAgentsDelegationContext(Owner,Instance,Native,Error))return XWORK_RESULT_ERROR;
        Native->pDelegationTools=Owner->DelegationTools;Native->pDelegationToolOwner=Owner->RootAgent;
        Native->bOverrideDelegationApproval=Owner->IndependentDelegation;
        Native->eDelegationApproval=Owner->ApprovalScope && Owner->DelegationApproval!=XWORK_APPROVAL_READ_ONLY?
            XWORK_APPROVAL_CALLBACK:Owner->DelegationApproval;
        if(Instance->Definition.PermissionProfile && !strcmp(Instance->Definition.PermissionProfile,"balanced") && Native->eDelegationApproval==XWORK_APPROVAL_AUTO)
            Native->eDelegationApproval=XWORK_APPROVAL_CALLBACK;
        return MdoAgentsApplyMcpSelection(Owner,Native->pAgent,&Instance->Definition,Error)?XWORK_RESULT_OK:XWORK_RESULT_ERROR;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_CHILD_READY){
        MdoAgentResolvedModel Model,ParentModel;
        xrtMutexLock(Owner->InstanceLock);
        ParentModel=Owner->RootModel;
        for(MdoAgentInstance* I=Owner->Instances;I;I=I->Next)if(I->Agent==Native->pParent)ParentModel=I->Model;
        xrtMutexUnlock(Owner->InstanceLock);
        const char* Id=Instance->Definition.Model?Instance->Definition.Model:ParentModel.Info.Id;
        bool Same=!strcmp(Id,ParentModel.Info.Id);
        const char* Effort=Instance->Definition.ReasoningEffort?Instance->Definition.ReasoningEffort:Same?ParentModel.ReasoningEffort:NULL;
        uint32 Output=Instance->Definition.MaxOutputTokens?Instance->Definition.MaxOutputTokens:Same?ParentModel.MaxOutputTokens:0;
        if(!MdoAgentsResolveModel(Owner->Models,Id,Same?ParentModel.Protocol:0,Effort,Output,&Model,Error))return XWORK_RESULT_ERROR;
        Instance->Model=Model;
        xllm_model_profile Profile;xllm_session_config Config;xllm_error ModelError;
        if(!MdoModelCatalogProfile(Owner->Models,Model.Info.Id,Model.Protocol,&Profile,&ModelError) ||
            !MdoAgentsSessionConfig(&Profile,&Instance->Definition,Model.MaxOutputTokens,&Config,&ModelError) ||
            !xllmSessionApplyProfile(Native->pSession,&Config,&Profile,&ModelError)){
            MdoAgentsModelError(Error,&ModelError,"cannot apply the child model's own session profile");return XWORK_RESULT_ERROR;
        }
        size_t Published=0;
        if(!MdoAgentsPublishSubagents(Owner,Native->pAgent,&Instance->Definition,&Model,&Published,Error))return XWORK_RESULT_ERROR;
        size_t ToolCount=0;uint64 Generation=0;
        if(!MdoAgentsApplyToolPolicy(Native->pAgent,&Instance->Definition,Instance->Definition.AllowedEffects & Owner->DelegationEffects,Owner->Workspace,&ToolCount,&Generation,Error))return XWORK_RESULT_ERROR;
        if(!MdoAgentsCheckDependencies(Owner,&Instance->Definition,Native->pAgent,Error))return XWORK_RESULT_ERROR;
        return XWORK_RESULT_OK;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_CONTEXT){
        xwork_result Progress=MdoObservationBoundary(&Instance->Observations,Owner,Native,Error);
        if(Progress!=XWORK_RESULT_OK)return Progress;
        if(Instance->RestoreReports){
            if(!MdoRestoreReports(Owner,Native->pSession,Error))return XWORK_RESULT_ERROR;
            Instance->RestoreReports=false;
        }
        if(!MdoAgentsApplyPendingModel(Owner,Instance,Native->pSession,Error))return XWORK_RESULT_ERROR;
        if(!MdoAgentsRefreshRevocations(Owner,Instance,Error))return XWORK_RESULT_ERROR;
        return MdoAgentsRefreshContext(Owner,Instance,Native,false,Error) &&
            MdoAgentsAppendRoleContext(Instance,Native->pSession,Error) ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RELEASE){
        (void)MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_INSTANCE_RELEASE,Error);
        xrtMutexLock(Owner->InstanceLock);MdoAgentInstance** At=&Owner->Instances;
        while(*At && *At!=Instance)At=&(*At)->Next;
        if(*At)*At=Instance->Next;
        xrtMutexUnlock(Owner->InstanceLock);
        MdoModuleAgentUnbindContext(Native->pAgent);
        xrtValueRelease(Instance->ExtensionSettings);xrtValueRelease(Instance->Configuration);xrtValueRelease(Instance->Plan);xrtValueRelease(Instance->SourcePlan);xrtFree(Instance->PendingRoleContext);xrtValueRelease(Instance->State);xrtValueRelease(Instance->RequestPreview);xrtValueRelease(Instance->RevokedTools);xrtFree(Instance->LegacyPrompt);xrtFree(Instance);
        return XWORK_RESULT_OK;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RUN_PREPARE)return MdoAgentsLifecyclePrepare(Owner,Instance,Native,Error);
    if(Native->ePhase==XWORK_AGENT_EXTENSION_BEFORE_TOOL || Native->ePhase==XWORK_AGENT_EXTENSION_AFTER_TOOL){
        bool Before=Native->ePhase==XWORK_AGENT_EXTENSION_BEFORE_TOOL;
        if(Before && MdoAgentSensitiveMemoryWrite(Owner->Workspace,Native->pToolEvent)){
            MdoAgentsError(Error,XWORK_ERROR_TOOL,"memory_sensitive: keep secrets out of Markdown. "
                "Use credential_save only on explicit request, or local project credential settings. "
                "Do not repeat this write. Continue the authorized task.");
            return XWORK_RESULT_ERROR;
        }
        bool Unchanged=false;
        if(!Before && Native->pAgent==Owner->RootAgent && Native->pToolEvent &&
            !strcmp(Native->pToolEvent->sToolName,"load") && Native->pToolEvent->bSuccess)
            MdoAgentsRememberMcp(Owner,Native->pToolEvent);
        if(!MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,Before?MDO_AGENT_BEFORE_TOOL:MDO_AGENT_AFTER_TOOL,Error))return XWORK_RESULT_ERROR;
        if(Before){char Why[512]={0};if(!MdoAgentsCheckDependencies(Owner,&Instance->Definition,Native->pAgent,Error))return XWORK_RESULT_ERROR;if(Native->pToolEvent&&!MdoMcpCheckTool(Native->pAgent,Native->pToolEvent->sToolName,Native->pToolEvent->sArgumentsJson,Owner->Workspace,Owner->ProductProject,Why)){MdoAgentsError(Error,XWORK_ERROR_TOOL,Why);return XWORK_RESULT_ERROR;}}
        if(Native->pToolEvent && !strcmp(Native->pToolEvent->sToolName,"agent")){
            xwork_agent_extension_context Current=*Native;xwork_hook_event Event=*Native->pToolEvent;
            if(!Before && Native->pToolOutput){Event.sOutput=Native->pToolOutput->sContent;Event.bSuccess=Native->pToolOutput->bSuccess;}
            Current.pToolEvent=&Event;
            if(!MdoAgentsProgramEvent(Owner,Instance,&Current,Instance->Plan,Before?MDO_AGENT_BEFORE_DELEGATE:MDO_AGENT_AFTER_DELEGATE,Error))return XWORK_RESULT_ERROR;
        }
        if(Owner->ReviewLock && Native->pToolEvent){
            bool External=Owner->ApprovalScope ? xworkFileScopeExternal(Owner->ApprovalScope->Files) :
                Owner->DelegationApproval==XWORK_APPROVAL_AUTO;
            xrtMutexLock(Owner->ReviewLock);
            Unchanged=MdoTurnObserve(Owner->Review,Native->pToolEvent,External);
            xrtMutexUnlock(Owner->ReviewLock);
        }
        MdoObservationTool(&Instance->Observations,Native->pToolEvent,Unchanged);
    }
    return XWORK_RESULT_OK;
}

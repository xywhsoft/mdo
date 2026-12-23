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
    xwork_agent_extension_context* Native,xvalue* Plan,mdo_agent_context_v1* Frame)
{
    memset(Frame,0,sizeof(*Frame));Frame->Size=sizeof(*Frame);Frame->AbiVersion=MDO_MODULE_ABI_VERSION;
    Frame->AgentId=Instance->Definition.Id;Frame->ProjectId=Owner->ProductProject;
    Frame->SessionId=Owner->ProductSession;Frame->WorkspaceRoot=Owner->Workspace;
    Frame->ConfigurationJson=Instance->Definition.ConfigurationJson;
    Frame->Namespace=Owner->Namespace;Frame->MemberId=Owner->MemberId;
    Frame->CancelToken=Native->pCancel;Frame->Deadline=Native->uDeadline;
    Frame->State=Instance->State;Frame->ContextPlan=Plan;Frame->Native=Native;
}
static bool MdoAgentsProgramEvent(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xwork_agent_extension_context* Native,xvalue* Plan,mdo_agent_phase Phase,xwork_error* Error)
{
    mdo_agent_context_v1 Frame;MdoAgentsFrame(Owner,Instance,Native,Plan,&Frame);
    return MdoModuleCatalogAgentEvent(Owner->Modules,Instance->Definition.Id,Phase,&Frame,Error);
}
static bool MdoAgentsRefreshContext(MdoAgentOwner*,MdoAgentInstance*,xwork_agent_extension_context*,bool,xwork_error*);
static bool MdoAgentsHistoryConfigure(MdoAgentInstance*,xwork_agent_extension_context*,bool);
static void MdoAgentsLifecycleNotify(MdoAgentOwner* Owner,MdoAgentActiveFrame* Active,mdo_agent_phase Phase,const xwork_event* Event){
    mdo_agent_context_v1 Frame;MdoAgentsFrame(Owner,Active->Instance,Active->Native,Active->Instance->Plan,&Frame);Frame.Event=Event;
    if((Phase>=MDO_AGENT_RUN_FINISHED&&Phase<=MDO_AGENT_RUN_CANCELLED)||Phase==MDO_AGENT_DELEGATE_FINISHED){
        Frame.OutcomeAvailable=true;Frame.Outcome=Active->Status==XWORK_RESULT_OK?MDO_RESULT_OK:Active->Status==XWORK_RESULT_CANCELLED?MDO_RESULT_CANCELLED:Active->Status==XWORK_RESULT_TIMEOUT?MDO_RESULT_TIMEOUT:Active->Status==XWORK_RESULT_LIMIT?MDO_RESULT_LIMIT:MDO_RESULT_ERROR;
        Frame.Error=Active->Error;
    }
    xwork_error Ignored;xworkErrorInit(&Ignored);(void)MdoModuleCatalogAgentEvent(Owner->Modules,Frame.AgentId,Phase,&Frame,&Ignored);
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
static xwork_result MdoAgentsLifecycleRun(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xwork_agent_extension_context* Native,xwork_error* Error){
    if(!MdoModuleAgentBindContext(Native->pAgent,Owner->ProductProject,Owner->ProductSession)){MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot bind the Agent configuration scope");return XWORK_RESULT_ERROR;}
    MdoAgentActiveFrame Active={0};Active.Instance=Instance;Active.Native=Native;Active.Thread=xrtThreadCurrentId();Active.Error=Error;
    xrtMutexLock(Owner->InstanceLock);Active.Next=Owner->ActiveFrames;Owner->ActiveFrames=&Active;xrtMutexUnlock(Owner->InstanceLock);
    MdoModuleAgentSetMemberContext(Native->pAgent,NULL,0,Owner->Namespace,Owner->MemberId);
    MdoModuleAgentSettingsBegin(Native->pAgent);
    xrtValueRelease(Instance->ExtensionSettings);Instance->ExtensionSettings=NULL;
    Native->bHandled=true;Instance->RunModelCalls=0;xwork_result Status=XWORK_RESULT_ERROR;
    memset(&Instance->Observations,0,sizeof(Instance->Observations));
    Instance->RestoreReports=Native->bResume && Instance->Agent==Owner->RootAgent;
    if(Instance->Agent==Owner->RootAgent){
        xrtMutexLock(Owner->InstanceLock);
        memcpy(Instance->Observations.Stopped,Owner->Turn.Repeat,sizeof(Owner->Turn.Repeat));
        xrtMutexUnlock(Owner->InstanceLock);
        if(Instance->Observations.Stopped[0])Instance->Observations.Repeats=4;
    }
    if(MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_RUN_PREPARE,Error)&&
        MdoAgentsHistoryConfigure(Instance,Native,true)&&MdoAgentsRefreshContext(Owner,Instance,Native,true,Error)){
        if(Instance->Definition.HasDriver){
            Active.Started=true;if(Instance->Agent!=Owner->RootAgent)MdoAgentsLifecycleNotify(Owner,&Active,MDO_AGENT_DELEGATE_ACCEPTED,NULL);MdoAgentsLifecycleNotify(Owner,&Active,MDO_AGENT_RUN_STARTED,NULL);
            mdo_agent_context_v1 Frame;MdoAgentsFrame(Owner,Instance,Native,Instance->Plan,&Frame);
            Status=MdoModuleCatalogAgentDrive(Owner->Modules,Frame.AgentId,&Frame,Error);
        }else Status=Native->DefaultRun(Native->pAgent,Native->sPrompt,Native->pUserMessage,Native->bResume,Native->pResumeOptions,Native->pResult,Error);
    }
    if(Status!=XWORK_RESULT_OK&&Error){if(Error->eCode==XWORK_ERROR_CANCELLED)Status=XWORK_RESULT_CANCELLED;else if(Error->eCode==XWORK_ERROR_TIMEOUT)Status=XWORK_RESULT_TIMEOUT;}
    Active.Status=Status;mdo_agent_phase Phase=Status==XWORK_RESULT_OK?MDO_AGENT_RUN_FINISHED:Status==XWORK_RESULT_CANCELLED?MDO_AGENT_RUN_CANCELLED:MDO_AGENT_RUN_FAILED;
    MdoAgentsLifecycleNotify(Owner,&Active,Phase,Active.Settled?&Active.Completion:NULL);
    if(Instance->Agent!=Owner->RootAgent)MdoAgentsLifecycleNotify(Owner,&Active,MDO_AGENT_DELEGATE_FINISHED,Active.Settled?&Active.Completion:NULL);
    xrtMutexLock(Owner->InstanceLock);MdoAgentActiveFrame** At=&Owner->ActiveFrames;while(*At&&*At!=&Active)At=&(*At)->Next;if(*At)*At=Active.Next;xrtMutexUnlock(Owner->InstanceLock);return Status;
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
    char* System=MdoAgentsContextRenderBase(Plan,"system",Error);
    char* User=System?MdoAgentsContextRenderBase(Plan,"user",Error):NULL;
    xllm_error ModelError;
    bool Ok=System && User && xllmSessionSetSystemPrompt(Native->pSession,System,&ModelError);
    if(Ok){
        memcpy(Instance->MemoryIndexes,Next,sizeof(Next));
        xrtValueRelease(Instance->SourcePlan);Instance->SourcePlan=SourcePlan;SourcePlan=NULL;
        xrtMutexLock(Owner->InstanceLock);xvalue* Old=Instance->Plan;Instance->Plan=Plan;Plan=NULL;xrtMutexUnlock(Owner->InstanceLock);xrtValueRelease(Old);
    } else if(Error && Error->eCode==XWORK_ERROR_NONE)MdoAgentsModelError(Error,&ModelError,"cannot apply the role context plan");
    xrtFree(System);xrtFree(User);xrtValueRelease(SourcePlan);xrtValueRelease(Plan);return Ok;
}
static uint32 MdoAgentsReadBatch(const MdoAgentOwner* Owner,const MdoAgentInstance* Instance,
    const xllm_request* Request)
{
    const xvalue* Options=MdoAgentConfigGet(Instance->Configuration,"model_options");
    if(Owner->ReadBatchWidth<2 || !(Instance->Model.Info.Capabilities & XLLM_CAP_PARALLEL_TOOL_CALL) ||
       !MdoAgentConfigBool(Options,"parallel_tool_calls",Request->bParallelToolCalls) ||
       MdoAgentConfigText(Options,"tool_choice"))return 0;
    return Owner->ReadBatchWidth;
}

#include "mcp_pins.inc.c"

/* History remains useful for direct references and old sessions, but a
 * verified load also survives a summary replacing the original receipt. */
static bool MdoAgentsMcpReferenced(const xllm_request* Source,const char* Name)
{
    const xllm_message* Batch=NULL;
    size_t N=strlen(Name);
    for(size_t I=0;I<Source->iMessageCount;I++){
        const xllm_message* M=&Source->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL)Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
        if(M->eRole==XLLM_ROLE_USER && M->sContent && strstr(M->sContent,Name))return true;
        for(size_t J=0;J<M->iToolCallCount;J++)
            if(M->pToolCalls[J].sName && !strcmp(M->pToolCalls[J].sName,Name))return true;
        if(M->eRole!=XLLM_ROLE_TOOL)continue;
        const char* Report=MdoHistoryPayload(M->sContent,"load");
        if(!Report || strncmp(Report,"loaded=",7))continue;
        const xllm_tool_call* Call=MdoHistoryCall(Batch,M);
        if(Call && !strcmp(Call->sName,"load") && !strncmp(Report+7,Name,N) &&
           (Report[7+N]=='\n' || Report[7+N]==0))return true;
    }
    return false;
}

static int MdoAgentsSchemaOrder(const void* Left,const void* Right)
{
    const xllm_tool* A=Left;
    const xllm_tool* B=Right;
    bool DynamicA=!strncmp(A->sName,"mcp__",5),DynamicB=!strncmp(B->sName,"mcp__",5);
    if(DynamicA!=DynamicB)return DynamicA?1:-1;
    return strcmp(A->sName,B->sName);
}

static void MdoAgentsSchemaReceipts(xllm_request* Copy)
{
    const xllm_message* Batch=NULL;
    for(size_t I=0;I<Copy->iMessageCount;I++){
        xllm_message* M=&Copy->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL)Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
        if((Copy->pbMessageBorrowed && Copy->pbMessageBorrowed[I]) ||
           M->eRole!=XLLM_ROLE_TOOL || M->iPartCount || M->sNative)continue;
        const char* Report=MdoHistoryPayload(M->sContent,"load");
        if(!Report || strncmp(Report,"loaded=mcp__",12))continue;
        const xllm_tool_call* Call=MdoHistoryCall(Batch,M);
        if(!Call || strcmp(Call->sName,"load"))continue;
        const char* End=strchr(Report,'\n');
        const char* Schema=strstr(Report,"\ninput_schema=");
        if(!End || !Schema)continue;
        for(size_t J=0;J<Copy->iToolCount;J++){
            const xllm_tool* T=&Copy->pTools[J];
            if(strlen(T->sName)!=(size_t)(End-Report-7) ||
               strncmp(T->sName,Report+7,strlen(T->sName)) ||
               !T->sParametersJson || strcmp(T->sParametersJson,Schema+14))continue;
            char* Receipt=xrtStrDupN(M->sContent,Schema-M->sContent);
            if(Receipt)(void)xllmMessageSetContent(M,Receipt);
            xrtFree(Receipt);break;
        }
    }
}

/* Keep new code out of a running role. Revocation takes effect at the next
 * request and is checked independently at execution by the tool provider. */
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

static bool MdoAgentsPrepareToolView(const xllm_request* Source,xllm_request* Copy,uint32 ReadBatch,
    bool PlanTools,const MdoAgentInstance* Instance,const xvalue* Loaded)
{
    *Copy=*Source;Copy->pMessages=NULL;Copy->iMessageCount=Copy->iMessageCap=0;
    Copy->pTools=NULL;Copy->iToolCount=Copy->iToolCap=0;
    Copy->pbMessageBorrowed=NULL;Copy->pbToolBorrowed=NULL;
    Copy->sModel=Copy->sReasoningEffort=Copy->sNamedTool=Copy->sStop=Copy->sExtraBodyJson=NULL;
    Copy->pStablePrefixOwner=NULL;Copy->uStablePrefixStamp=0;Copy->iStableMessages=0;
    if((Source->sModel&&!xllmRequestSetModel(Copy,Source->sModel)) ||
        (Source->sReasoningEffort&&!xllmRequestSetReasoningEffort(Copy,Source->sReasoningEffort)) ||
        (Source->sNamedTool&&!xllmRequestSetToolChoice(Copy,Source->eToolChoice,Source->sNamedTool)) ||
        (Source->sStop&&!xllmRequestSetStop(Copy,Source->sStop)) ||
        (Source->sExtraBodyJson&&!xllmRequestSetExtraBody(Copy,Source->sExtraBodyJson)))return false;
    for(size_t I=0;I<Source->iMessageCount;I++)if(!xllmRequestAddMessage(Copy,&Source->pMessages[I]))return false;
    bool Discover=false,Load=false;
    if(PlanTools && Source->eToolChoice==XLLM_TOOL_CHOICE_AUTO){
        for(size_t I=0;I<Source->iToolCount;I++){
            if(Instance && xrtValueObjectHas(Instance->RevokedTools,xrtStrView(Source->pTools[I].sName)))continue;
            if(!strcmp(Source->pTools[I].sName,"tools"))Discover=true;
            if(!strcmp(Source->pTools[I].sName,"load"))Load=true;
        }
    }
    for(size_t I=0;I<Source->iToolCount;I++){
        const xllm_tool* Tool=&Source->pTools[I];
        if(Instance && xrtValueObjectHas(Instance->RevokedTools,xrtStrView(Tool->sName)))continue;
        if(Discover && Load && !strncmp(Tool->sName,"mcp__",5) &&
           Tool->sParametersJson && strlen(Tool->sParametersJson)>4096u &&
           !MdoAgentsMcpPinned(Loaded,Tool) && !MdoAgentsMcpReferenced(Source,Tool->sName))continue;
        /* Pin this guidance to the existing read schema. The native batch
         * executor still approves and records each call independently. */
        char* Hint=NULL;
        if(ReadBatch>1 && !strcmp(Tool->sName,"read"))
            Hint=xrtFormat("%s For independent files, issue up to %u read calls in one response. "
                "Wait for dependencies and writes before reading their outputs.",
                Tool->sDescription?Tool->sDescription:"",(unsigned)ReadBatch);
        bool Added=xllmRequestAddTool(Copy,Tool->sName,Hint?Hint:Tool->sDescription,
            Tool->sParametersJson,Tool->bStrict);
        xrtFree(Hint);
        if(!Added)return false;
    }
    if(PlanTools && Copy->iToolCount>1)
        qsort(Copy->pTools,Copy->iToolCount,sizeof(*Copy->pTools),MdoAgentsSchemaOrder);
    return true;
}
static bool MdoAgentsPrepareCopy(const xllm_request* Source,xllm_request* Copy,uint32 ReadBatch,bool PlanTools)
{
    return MdoAgentsPrepareToolView(Source,Copy,ReadBatch,PlanTools,NULL,NULL);
}
static bool MdoAgentsRequestCopy(const xllm_request* Source,xllm_request* Copy)
{
    return MdoAgentsPrepareCopy(Source,Copy,0,false);
}
static bool MdoAgentsRequestContext(MdoAgentInstance* Instance,xllm_request* Request,xwork_error* Error)
{
    char* User=Instance->Plan?MdoAgentsContextRenderBase(Instance->Plan,"user",Error):xrtStrDup("");
    if(!User)return false;
    if(!User[0]){xrtFree(User);return true;}
    xllm_request Copy;if(!MdoAgentsRequestCopy(Request,&Copy)){xllmRequestUnit(&Copy);xrtFree(User);return false;}
    for(size_t I=0;
    I<Copy.iMessageCount;
    I++)xllmMessageUnit(&Copy.pMessages[I]);
    Copy.iMessageCount=0;
    bool Added=false,Ok=true;
    for(size_t I=0;Ok && I<Request->iMessageCount;I++){
        if(!Added && Request->pMessages[I].eRole!=XLLM_ROLE_SYSTEM){Ok=xllmRequestAddTextMessage(&Copy,XLLM_ROLE_USER,User);Added=true;}
        if(Ok)Ok=xllmRequestAddMessage(&Copy,&Request->pMessages[I]);
    }
    if(Ok&&!Added)Ok=xllmRequestAddTextMessage(&Copy,XLLM_ROLE_USER,User);
    xrtFree(User);if(!Ok){xllmRequestUnit(&Copy);return false;}
    xllmRequestUnit(Request);*Request=Copy;return true;
}
#include "plugin_prompt_request.inc.c"
static bool MdoAgentsRequestOptions(MdoAgentInstance* Instance,xllm_request* Request,xwork_error* Error)
{
    const xvalue* Options=MdoAgentConfigGet(Instance->Configuration,"model_options");
    const xvalue* Value=MdoAgentConfigGet(Options,"temperature");
    if(Value){double Number=0;int64 Integer=0;if(!xrtValueGetFloat(Value,&Number)){if(!xrtValueGetInt(Value,&Integer))goto invalid;Number=(double)Integer;}if(Number<0||Number>2)goto invalid;Request->bHasTemperature=true;Request->fTemperature=Number;}
    Value=MdoAgentConfigGet(Options,"top_p");
    if(Value){double Number=0;int64 Integer=0;if(!xrtValueGetFloat(Value,&Number)){if(!xrtValueGetInt(Value,&Integer))goto invalid;Number=(double)Integer;}if(Number<0||Number>1)goto invalid;Request->bHasTopP=true;Request->fTopP=Number;}
    Request->bParallelToolCalls=MdoAgentConfigBool(Options,"parallel_tool_calls",Request->bParallelToolCalls);
    Value=MdoAgentConfigGet(Options,"extra_body");
    if(Value){char* Json=xrtJsonStringify(Value,false,NULL);bool Ok=Json&&xllmRequestSetExtraBody(Request,Json);xrtFree(Json);if(!Ok)goto invalid;}
    cstr Choice=MdoAgentConfigText(Options,"tool_choice");
    if(Choice){if(!strcmp(Choice,"auto"))Request->eToolChoice=XLLM_TOOL_CHOICE_AUTO;else if(!strcmp(Choice,"none"))Request->eToolChoice=XLLM_TOOL_CHOICE_NONE;else if(!strcmp(Choice,"required"))Request->eToolChoice=XLLM_TOOL_CHOICE_REQUIRED;else if(!xllmRequestSetToolChoice(Request,XLLM_TOOL_CHOICE_NAMED,Choice))goto invalid;}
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
    const xllm_request* Request,MdoModelInputEstimate* Result,bool Replacement)
{
    xsha256 Tools,System,Mcp;
    xrtSha256Init(&Tools);xrtSha256Init(&System);xrtSha256Init(&Mcp);
    Result->ToolCount=Request->iToolCount;
    for(size_t i=0;i<Request->iToolCount;i++){
        const xllm_tool* T=&Request->pTools[i];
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
        const xllm_message* M=&Request->pMessages[i];
        if(M->eRole!=XLLM_ROLE_SYSTEM)continue;
        if(!MdoAgentRecoveryHashString(&System,M->sContent?M->sContent:"") ||
           !MdoAgentRecoveryHashUInt64(&System,M->iPartCount))return;
        for(size_t j=0;j<M->iPartCount;j++)
            if(!MdoAgentRecoveryHashString(&System,M->pParts[j].sText?M->pParts[j].sText:""))return;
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

static xvalue* MdoAgentsMeasuredPreview(const xllm_request* Request,MdoModelInputEstimate* Estimate)
{
    memset(Estimate,0,sizeof(*Estimate));
    xvalue* Data=xrtValueObject(),*Messages=xrtValueArray(),*Tools=xrtValueArray();
    uint64 Tokens=0;size_t Budget=1024u*1024u;bool Truncated=false;
    bool Ok=Data && Messages && Tools && MdoAgentsPlanPut(Data,"model",Request->sModel) &&
        MdoAgentsPlanPut(Data,"reasoning_effort",Request->sReasoningEffort);
    for(size_t I=0;Ok && I<Request->iMessageCount;I++){
        const xllm_message* Message=&Request->pMessages[I];
        uint64 Count=xllmEstimateMessageTokens(Message);
        Tokens+=Count;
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
        const xllm_tool* Tool=&Request->pTools[I];
        uint64 Count=xllmEstimateTextTokens(Tool->sDescription)+xllmEstimateTextTokens(Tool->sParametersJson)+16u;
        Tokens+=Count; Estimate->Tools+=Count;
        Ok=xrtValueArrayAppendNew(Tools,xrtValueString(xrtStrView(Tool->sName)));
    }
    if(Ok)Ok=xrtValueObjectSet(Data,XRT_STR_LITERAL("messages"),Messages) && xrtValueObjectSet(Data,XRT_STR_LITERAL("tools"),Tools) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("estimated_input_tokens"),xrtValueUInt(Tokens)) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("max_output_tokens"),xrtValueUInt(Request->uMaxOutputTokens)) &&
        xrtValueObjectSetNew(Data,XRT_STR_LITERAL("preview_truncated"),xrtValueBool(Truncated));
    xrtValueRelease(Messages);xrtValueRelease(Tools);if(!Ok){xrtValueRelease(Data);Data=NULL;}return Data;
}
static xvalue* MdoAgentsRequestPreview(const xllm_request* Request)
{
    MdoModelInputEstimate Estimate;
    return MdoAgentsMeasuredPreview(Request,&Estimate);
}
/* Check the delivered request after the driver and role hooks, separately
 * from execution-time permissions. Compaction meta-requests have no tools. */
static cstr MdoAgentsGoalContract(const MdoAgentOwner* Owner, const xllm_request* Request,
    const xwork_tool_info* Native, bool Capable)
{
    const xllm_tool* Goal = NULL;
    for (size_t i = 0; i < Request->iToolCount; ++i) {
        const xllm_tool* Tool = &Request->pTools[i];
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
    const xllm_request* Request,xwork_error* Error)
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
    /* Every descendant inherits the same owner, including runtime-only
     * roles. Reserve on dispatch so request rebuilding is free, compaction
     * counts, and parallel children cannot race through the last slot. */
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RUN && Native->pAgent==Owner->RootAgent){
        xrtMutexLock(Owner->InstanceLock);
        Owner->TaskCalls=Owner->Turn.Calls;
        xrtMutexUnlock(Owner->InstanceLock);
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_CONTEXT ||
       Native->ePhase==XWORK_AGENT_EXTENSION_REQUEST ||
       Native->ePhase==XWORK_AGENT_EXTENSION_MODEL_DISPATCH){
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
    if (Owner->GoalToolInstalled && (Native->ePhase == XWORK_AGENT_EXTENSION_REQUEST ||
        Native->ePhase == XWORK_AGENT_EXTENSION_MODEL_DISPATCH)) {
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
    if(Native->ePhase==XWORK_AGENT_EXTENSION_MODEL_DISPATCH){
        if(!MdoAgentsLiveRequest(Owner,Instance,Native->pRequest,Error))return XWORK_RESULT_ERROR;
        if(!MdoAgentsCheckDependencies(Owner,&Instance->Definition,Native->pAgent,Error))return XWORK_RESULT_ERROR;
        /* Includes compaction meta-requests, which must use the same role's
         * provider even when two profiles share a wire model name. */
        xrtMutexLock(Owner->InstanceLock);Instance->CurrentRequest=Native->pRequest;xrtMutexUnlock(Owner->InstanceLock);
        return XWORK_RESULT_OK;
    }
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
        /* Root creation/run preparation and CHILD configure the scope before
         * the Agent starts. Context refresh runs under the active run claim;
         * changing its scope here is forbidden by xwork. */
        if(!MdoAgentsHistoryConfigure(Instance,Native,false))return XWORK_RESULT_ERROR;
        return MdoAgentsRefreshContext(Owner,Instance,Native,false,Error)?XWORK_RESULT_OK:XWORK_RESULT_ERROR;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RELEASE){
        (void)MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_INSTANCE_RELEASE,Error);
        if(Instance->HistoryConfigured)xllmSessionSetHooks(Native->pSession,NULL);
        MdoHistoryDigestRelease(Instance->HistoryDigests);
        MdoContextCacheFree(Instance->ContextCache);
        xrtValueRelease(Instance->VisibleSkills);
        xrtMutexLock(Owner->InstanceLock);MdoAgentInstance** At=&Owner->Instances;
        while(*At && *At!=Instance)At=&(*At)->Next;
        if(*At)*At=Instance->Next;
        xrtMutexUnlock(Owner->InstanceLock);
        MdoModuleAgentUnbindContext(Native->pAgent);
        xrtValueRelease(Instance->ExtensionSettings);xrtValueRelease(Instance->Configuration);xrtValueRelease(Instance->Plan);xrtValueRelease(Instance->SourcePlan);xrtValueRelease(Instance->State);xrtValueRelease(Instance->RequestPreview);xrtValueRelease(Instance->RevokedTools);xrtFree(Instance->LegacyPrompt);xrtFree(Instance);
        return XWORK_RESULT_OK;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RUN)return MdoAgentsLifecycleRun(Owner,Instance,Native,Error);
    if(Native->ePhase==XWORK_AGENT_EXTENSION_REQUEST){
        if(!MdoAgentsLiveRequest(Owner,Instance,Native->pRequest,Error))return XWORK_RESULT_ERROR;
        uint64 Limit=0;
        if(!MdoAgentConfigNumber(MdoAgentConfigGet(Instance->Configuration,"runtime"),"max_model_calls",0,100000,&Limit) || (Limit && Instance->RunModelCalls>=Limit)){
            MdoAgentsError(Error,XWORK_ERROR_LIMIT,"role model-call budget exhausted");return XWORK_RESULT_LIMIT;
        }
        xllm_request Copy;uint32 PrepareAttempt=0;
        uint32 ReadBatch=MdoAgentsReadBatch(Owner,Instance,Native->pRequest);
        const xvalue* ModelOptions=MdoAgentConfigGet(Instance->Configuration,"model_options");
        bool PlanTools=!MdoAgentConfigText(ModelOptions,"tool_choice") && !Instance->Definition.HasDriver;
        if(!MdoAgentsRefreshRevocations(Owner,Instance,Error))return XWORK_RESULT_ERROR;
        const xvalue* Loaded=Native->pAgent==Owner->RootAgent?Owner->McpActive:NULL;
        while(!MdoAgentsPrepareToolView(Native->pRequest,&Copy,ReadBatch,PlanTools,Instance,Loaded)){
            xllmRequestUnit(&Copy);MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot copy the role request");
            if(!xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt))return XWORK_RESULT_ERROR;
        }
        xllmRequestUnit(Native->pRequest);*Native->pRequest=Copy;
        if(Owner->ReadBatchWidth==1)Native->pRequest->bParallelToolCalls=false;
        xllm_session_budget WorkingBudget;
        xllmSessionBudgetInit(&WorkingBudget);
        bool HasBudget=xllmSessionGetBudget(Native->pSession,&WorkingBudget);
        MdoContextPrepare(Owner,Instance,Native->pRequest,HasBudget?WorkingBudget.uInputBudgetTokens:0);
        PrepareAttempt=0;xworkErrorInit(Error);
        while(!MdoAgentsRequestContext(Instance,Native->pRequest,Error)){
            /* This helper is transactional and has not called a C hook. */
            if(Error&&Error->eCode!=XWORK_ERROR_NONE&&Error->eCode!=XWORK_ERROR_OUT_OF_MEMORY)return XWORK_RESULT_ERROR;
            if(!xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt))return XWORK_RESULT_ERROR;
            xworkErrorInit(Error);
        }
        MdoAgentPluginMessage PluginMessage={0};
        PrepareAttempt=0;
        while(!MdoAgentsPluginRequest(Owner,Instance,Native,&PluginMessage,false,Error)){
            if(Error&&Error->eCode!=XWORK_ERROR_OUT_OF_MEMORY)return XWORK_RESULT_ERROR;
            if(!xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt))return XWORK_RESULT_ERROR;
            xworkErrorInit(Error);
        }
        if(!MdoAgentsRequestOptions(Instance,Native->pRequest,Error) ||
            !MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_BEFORE_REQUEST,Error)){
            xrtFree(PluginMessage.Text);return XWORK_RESULT_ERROR;
        }
        PrepareAttempt=0;
        while(!MdoAgentsPluginRequest(Owner,Instance,Native,&PluginMessage,true,Error)){
            if((Error&&Error->eCode!=XWORK_ERROR_OUT_OF_MEMORY)||!xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt)){
                xrtFree(PluginMessage.Text);return XWORK_RESULT_ERROR;
            }
            xworkErrorInit(Error);
        }
        xrtFree(PluginMessage.Text);
        if(Instance->Observations.Repeats>=4 &&
            !MdoAgentsPluginMessageWrite(Native->pRequest,SIZE_MAX,
                "Repeated tool results without progress. Use the observations already available. "
                "Take a different useful step, finish, or report a concrete blocker. "
                "Further unchanged checks will stop this run.",XLLM_ROLE_SYSTEM)){
            MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot prepare tool repetition warning");
            return XWORK_RESULT_ERROR;
        }
        /* An imported text or vision model can have no tool capability.
         * Exclude schemas before estimating the request and sending it. */
        if (MdoLocalModelOwned(Instance->Model.Info.Id) &&
            !(Instance->Model.Info.Capabilities & XLLM_CAP_TOOL_CALL_OUT)) {
            xllmRequestSetToolsView(Native->pRequest,NULL,0);
            xllmRequestSetToolChoice(Native->pRequest,XLLM_TOOL_CHOICE_NONE,NULL);
            Native->pRequest->bParallelToolCalls=false;
        }
        PrepareAttempt=0;
        while(!MdoAgentsValidateTools(Owner,Instance,Native->pRequest,Error)){
            if(!Error || Error->eCode!=XWORK_ERROR_OUT_OF_MEMORY ||
               !xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt))return XWORK_RESULT_ERROR;
            xworkErrorInit(Error);
        }
        /* A role may remove or replace a schema. Only collapse the exact
         * receipt when the final owned request still contains that schema. */
        if(PlanTools)MdoAgentsSchemaReceipts(Native->pRequest);
        MdoContextSkills(Instance,Native->pRequest);
        MdoMemoryReadStats MemoryReads={0};
        MdoContextMemory(Instance,Native->pRequest,&MemoryReads);
        xvalue* Preview=NULL;PrepareAttempt=0;
        MdoModelInputEstimate Estimate;
        while(!(Preview=MdoAgentsMeasuredPreview(Native->pRequest,&Estimate))){
            MdoAgentsError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot retain the prepared request preview");
            /* The completed BEFORE_REQUEST callback is never run again. */
            if(!xworkAgentWaitRecovery(Native->pAgent,"resource",Error,++PrepareAttempt))return XWORK_RESULT_ERROR;
        }
        xllm_session_budget Budget;xllmSessionBudgetInit(&Budget);uint64 Input=0;
        if(!xllmSessionGetBudget(Native->pSession,&Budget) ||
           !MdoAgentConfigNumber(Preview,"estimated_input_tokens",0,UINT64_MAX,&Input)){
            xrtValueRelease(Preview);MdoAgentsError(Error,XWORK_ERROR_CONTEXT,"cannot inspect the role request budget");return XWORK_RESULT_ERROR;
        }
        if(Native->pRequest->uMaxOutputTokens>Instance->Model.MaxOutputTokens){
            xrtValueRelease(Preview);MdoAgentsError(Error,XWORK_ERROR_LIMIT,"role request exceeds its model output limit");return XWORK_RESULT_LIMIT;
        }
        if(Input>Budget.uInputBudgetTokens){
            Native->bCompactAndRetry=true;xrtValueRelease(Preview);return XWORK_RESULT_OK;
        }
        MdoContextMemoryPreview(Preview,&MemoryReads);
        MdoAgentsMeasureCatalog(Owner,Instance,Native->pRequest,&Estimate,false);
        xrtMutexLock(Owner->InstanceLock);xvalue* Old=Instance->RequestPreview;Instance->RequestPreview=Preview;Instance->InputEstimate=Estimate;Instance->CurrentRequest=Native->pRequest;++Instance->ModelCalls;++Instance->RunModelCalls;xrtMutexUnlock(Owner->InstanceLock);xrtValueRelease(Old);
        return XWORK_RESULT_OK;
    }
    if(Native->ePhase==XWORK_AGENT_EXTENSION_RESPONSE)
        return MdoAgentsProgramEvent(Owner,Instance,Native,Instance->Plan,MDO_AGENT_AFTER_RESPONSE,Error)?XWORK_RESULT_OK:XWORK_RESULT_ERROR;
    if(Native->ePhase==XWORK_AGENT_EXTENSION_BEFORE_TOOL || Native->ePhase==XWORK_AGENT_EXTENSION_AFTER_TOOL){
        bool Before=Native->ePhase==XWORK_AGENT_EXTENSION_BEFORE_TOOL;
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
        /* Last consumer under the agent callback lock. Observers above see
         * the real result, so a receipt never resets the repetition guard.
         * Same-batch Skill calls are ordered by their serial group. */
        if(!Before && Native->pToolEvent && !strcmp(Native->pToolEvent->sToolName,"skill") &&
           Native->pToolEvent->bSuccess && Native->pToolOutput && Native->pToolOutput->bSuccess &&
           MdoSkillAlreadyVisible(Instance,Native->pToolOutput->sContent))
            xworkToolOutputSet(Native->pToolOutput,true,MDO_SKILL_RECEIPT);
    }
    return XWORK_RESULT_OK;
}

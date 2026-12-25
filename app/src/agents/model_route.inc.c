/* xwork owns each attempt. The host lends a route until settlement and
 * admits the final, read-only model input against shared product budgets. */
typedef struct MdoAgentModelLease {
    MdoAgentOwner* Owner;
    MdoAgentInstance* Instance;
    xwork_model_route Provider;
    char* Extra;
    xwork_model_attempt_kind Kind;
    bool Root, Summary, Reserved, Online, TimerAttempt, Exchanged;
    uint64 Input, Output;
} MdoAgentModelLease;

static bool MdoAgentsRouteError(xllm_error* Error, cstr Code, cstr Message)
{
    xllmErrorInit(Error);
    Error->eCode=(!strcmp(Code,"mdo_task_call_limit") || !strcmp(Code,"mdo_task_token_limit"))
        ? XLLM_ERROR_LIMIT : XLLM_ERROR_HOOK;
    snprintf(Error->sProviderCode,sizeof(Error->sProviderCode),"%s",Code);
    snprintf(Error->sMessage,sizeof(Error->sMessage),"%s",Message);
    return false;
}

static bool MdoAgentsIncludeTool(void* Data, cstr Name)
{
    MdoAgentModelLease* Lease=Data;
    if (Lease->Instance && xrtValueObjectHas(Lease->Instance->RevokedTools,xrtStrView(Name))) return false;
    return !Lease->Provider.IncludeTool || Lease->Provider.IncludeTool(Lease->Provider.pLease,Name);
}

static xwork_model_admission MdoAgentsAdmit(void* Data, const xwork_model_view* View, xllm_error* Error)
{
    MdoAgentModelLease* Lease=Data;
    MdoAgentOwner* Owner=Lease->Owner;
    MdoAgentInstance* Instance=Lease->Instance;
    MdoModelInputEstimate Estimate={0};
    xvalue* Preview=NULL;
    if (Lease->Provider.Admit) {
        xwork_model_admission Decision=Lease->Provider.Admit(Lease->Provider.pLease,View,Error);
        if (Decision!=XWORK_MODEL_ADMIT) return Decision;
    }
    if (MdoServiceReservedSession(Owner->ProductSession)) {
        char Job[33]={0};
        bool Storage=false;
        xrtMutexLock(Owner->InstanceLock);
        if (MdoServiceReservedRun(Owner->Turn.Id)) memcpy(Job,Owner->Turn.Id,33);
        xrtMutexUnlock(Owner->InstanceLock);
        if (Job[0] && !MdoServiceWorkActive(Job,&Storage)) {
            MdoAgentsRouteError(Error,Storage?"mdo_retry_storage":"service_access_changed",
                Storage?"Cannot read service authorization.":"Service authorization no longer available.");
            if (!Storage) Error->eCode=XLLM_ERROR_CANCELLED;
            return Storage ? XWORK_MODEL_STORAGE_UNAVAILABLE : XWORK_MODEL_REFUSE;
        }
    }
    if (Instance && !Lease->Summary) {
        xwork_error Check={0};
        if (!MdoAgentsValidateTools(Owner,Instance,View,&Check)) {
            MdoAgentsRouteError(Error,"tool_policy",Check.sMessage);
            return XWORK_MODEL_REFUSE;
        }
        Preview=MdoAgentsMeasuredPreview(View,&Estimate);
        if (!Preview) { Error->eCode=XLLM_ERROR_OUT_OF_MEMORY; return XWORK_MODEL_REFUSE; }
        MdoAgentsMeasureCatalog(Owner,Instance,View,&Estimate,false);
    }
    bool Retry=Lease->Kind!=XWORK_MODEL_INITIAL;
    uint32 RetryLimit=Retry ? MdoRecoveryRetryLimit() : 0;
    xrtMutexLock(Owner->InstanceLock);
    MdoTurnRecovery* Turn=&Owner->Turn;
    uint64 Total=MdoTokenSum(View->uDemandTokens,View->uMaxOutputTokens);
    xwork_model_admission Decision=XWORK_MODEL_REFUSE;
    if (Retry && !MdoTurnCanRetry(Turn,RetryLimit)) {
        MdoAgentsRouteError(Error,"retry_limit","Automatic retries exhausted for this turn.");
        Error->eCode=XLLM_ERROR_LIMIT;
    } else if (Owner->TaskCallLimit && Owner->TaskCalls>=Owner->TaskCallLimit)
        MdoAgentsRouteError(Error,"mdo_task_call_limit","Shared task model-call limit reached.");
    else if ((Owner->GoalToolInstalled && !Owner->GoalRemaining) ||
             (Owner->TaskTokenLimit && MdoTokenSum(Turn->Tokens,Total)>Owner->TaskTokenLimit))
        MdoAgentsRouteError(Error,"mdo_task_token_limit","The remaining task budget cannot cover this request.");
    else {
        MdoTurnRecovery Next=*Turn;
        Next.Calls=Owner->TaskCalls;
        if (Next.Calls<UINT32_MAX) ++Next.Calls;
        if (Retry && Next.Retries<UINT32_MAX) ++Next.Retries;
        Next.Limit=Owner->TaskCallLimit;
        Next.Tokens=MdoTokenSum(Next.Tokens,Total);
        Next.TokenLimit=Owner->TaskTokenLimit;
        if (Owner->SaveTurn && !Owner->SaveTurn(Owner->ProductProject,Owner->ProductSession,&Next)) {
            MdoAgentsRouteError(Error,"mdo_retry_storage","Cannot reserve the shared token budget.");
            Decision=XWORK_MODEL_STORAGE_UNAVAILABLE;
        } else {
            *Turn=Next;
            Owner->TaskCalls=Next.Calls;
            Lease->Reserved=true;
            Lease->Input=View->uDemandTokens;
            Lease->Output=View->uMaxOutputTokens;
            if (Lease->Root) {
                Lease->TimerAttempt=Owner->RetryFromTimer;
                Owner->RetryFromTimer=false;
                Owner->RejectedWithoutDelivery=false;
            }
            if (Instance && !Lease->Summary) {
                ++Instance->ModelCalls;
                ++Instance->RunModelCalls;
                xvalue* Old=Instance->RequestPreview;
                Instance->RequestPreview=Preview;
                Instance->InputEstimate=Estimate;
                Preview=Old;
            }
            Decision=XWORK_MODEL_ADMIT;
            if (Lease->Root) xrtAtomic32Store(&Owner->StorageWait,MDO_AGENT_STORAGE_READY,XMEMORY_RELEASE);
        }
    }
    xrtMutexUnlock(Owner->InstanceLock);
    xrtValueRelease(Preview);
    return Decision;
}

static void MdoAgentsModelFailure(void* Data,const xllm_error* Error,bool Exchanged,
    xwork_model_failure* Failure)
{
    MdoAgentModelLease* Lease=Data;
    Lease->Exchanged=Exchanged;
    cstr Kind=MdoModelErrorKind(Error);
    cstr Action=MdoModelRecoveryAction(Kind);
    snprintf(Failure->sCategory,sizeof(Failure->sCategory),"%s",Kind);
    if (Lease->Provider.OnFailure) {
        Lease->Provider.OnFailure(Lease->Provider.pLease,Error,Exchanged,Failure);
        if (Failure->eMode==XWORK_MODEL_RETRY_DENY) return;
    }
    /* A timed wake gets one exchange. A configuration refusal needs
     * time for an operator to repair it, not a burst of short retries. */
    if (Exchanged && Lease->Root && !Lease->Online && Lease->Owner->DeferRejected &&
        !Error->tDiagnostics.bModelDataDelivered &&
        (Lease->TimerAttempt || !strcmp(Kind,"service_configuration"))) {
        Failure->eMode=XWORK_MODEL_RETRY_DENY;
        return;
    }
    /* Only a managed account can replace a rejected credential. API keys,
     * allowance refusals and business errors never trigger account renewal. */
    if (Lease->Online && Lease->Owner->OnlineBinding.Release &&
        !xrtCancelRequested(Lease->Owner->OnlineBinding.Pin.Cancel) &&
        ((!Exchanged && (!strcmp(Kind,"profile_login_pending") || !strcmp(Kind,"profile_login_unavailable"))) ||
         (Exchanged && (!strcmp(Kind,"login_required") ||
            (Error->iHttpStatus==401 && !strcmp(Kind,"authentication_failed")))))) {
        Failure->eMode=XWORK_MODEL_RETRY_REACQUIRE;
        return;
    }
    if (!strcmp(Action,"check_allowance") || !strcmp(Action,"check_account") ||
        !strcmp(Action,"check_request")) Failure->eMode=XWORK_MODEL_RETRY_DENY;
}

static void MdoAgentsReleaseModel(void* Data, xllm_result Result,
    const xllm_usage* Usage, uint64_t EstimatedOutput, const xllm_error* Error)
{
    MdoAgentModelLease* Lease=Data;
    MdoAgentOwner* Owner=Lease->Owner;
    if (Lease->Provider.Release) Lease->Provider.Release(Lease->Provider.pLease,Result,Usage,EstimatedOutput,Error);
    if (Lease->Reserved) {
        uint64 Reserved=MdoTokenSum(Lease->Input,Lease->Output), Used=0, Estimated=0;
        if (Usage) {
            if (Usage->uReported & XLLM_USAGE_TOTAL) Used=Usage->uTotalTokens;
            else {
                if (Usage->uReported & XLLM_USAGE_INPUT) Used=Usage->uInputTokens;
                else Estimated=Lease->Input;
                if (Usage->uReported & XLLM_USAGE_OUTPUT) Used=MdoTokenSum(Used,Usage->uOutputTokens);
                else Estimated=MdoTokenSum(Estimated,EstimatedOutput);
                Used=MdoTokenSum(Used,Estimated);
            }
        } else if (Error && (Error->tDiagnostics.bModelDataDelivered ||
                   Error->eCode==XLLM_ERROR_OUTPUT_LIMIT || Error->eCode==XLLM_ERROR_TIMEOUT ||
                   Error->eCode==XLLM_ERROR_INCOMPLETE_RESPONSE)) Used=Estimated=Reserved;
        xrtMutexLock(Owner->InstanceLock);
        MdoTurnRecovery* Turn=&Owner->Turn;
        /* Admission reserves the budget up front. Only settled attempts belong
         * in the live workbench counts. A cancelled start may have no exchange. */
        if (Lease->Root && (Usage || Lease->Exchanged || (Error && Error->tDiagnostics.uAttemptCount))) {
            ++Owner->LiveModels;
            if (!Lease->Summary && Lease->Kind!=XWORK_MODEL_RETRY) ++Owner->LiveTurns;
        }
        Turn->Tokens=MdoTokenSum(Turn->Tokens>=Reserved?Turn->Tokens-Reserved:0,Used);
        Turn->EstimatedTokens=MdoTokenSum(Turn->EstimatedTokens,Estimated);
        if (Usage) {
            Owner->InputTokens=MdoTokenSum(Owner->InputTokens,Usage->uInputTokens);
            Owner->OutputTokens=MdoTokenSum(Owner->OutputTokens,Usage->uOutputTokens);
        }
        if (Lease->Root && !Lease->Online && !Lease->Summary && Owner->DeferRejected && Result==XLLM_RESULT_ERROR && Error &&
            !Error->tDiagnostics.bModelDataDelivered && Error->iHttpStatus>=400 &&
            !xllmErrorIsContextLimit(Error)) Owner->RejectedWithoutDelivery=true;
        /* Failure leaves the conservative checkpoint. A paid reply is final. */
        if (Owner->SaveTurn && !Owner->SaveTurn(Owner->ProductProject,Owner->ProductSession,Turn))
            xrtClearError();
        xrtMutexUnlock(Owner->InstanceLock);
    }
    xrtFree(Lease->Extra);
    xrtFree(Lease);
}

static bool MdoAgentsAcquireModel(void* Data,const xwork_model_attempt* Attempt,
    xwork_model_route* Route,xllm_error* Error)
{
    MdoAgentOwner* Owner=Data;
    MdoAgentModelLease* Lease=xrtCalloc(1,sizeof(*Lease));
    if (!Lease) { Error->eCode=XLLM_ERROR_OUT_OF_MEMORY; return false; }
    Lease->Owner=Owner;
    Lease->Root=Attempt->pAgent==Owner->RootAgent;
    Lease->Summary=Attempt->ePurpose==XWORK_MODEL_SUMMARY;
    Lease->Kind=Attempt->eKind;
    Route->Release=MdoAgentsReleaseModel;
    Route->OnFailure=MdoAgentsModelFailure;
    Route->pLease=Lease;
    xrtMutexLock(Owner->InstanceLock);
    if (Lease->Root) Owner->ModelWait=NULL;
    for (MdoAgentInstance* I=Owner->Instances;I;I=I->Next)
        if (I->Agent==Attempt->pAgent) { Lease->Instance=I; break; }
    MdoAgentInstance* Instance=Lease->Instance;
    const MdoAgentResolvedModel* Model=Instance ? &Instance->Model : Lease->Root ? &Owner->RootModel : NULL;
    uint64 Left=Owner->TaskTokenLimit ?
        (Owner->Turn.Tokens<Owner->TaskTokenLimit ? Owner->TaskTokenLimit-Owner->Turn.Tokens : 0) : UINT64_MAX;
    xrtMutexUnlock(Owner->InstanceLock);
    xwork_error Check={0};
    if (Instance) {
        uint64 Limit=0;
        if (!Lease->Summary && (!MdoAgentConfigNumber(MdoAgentConfigGet(Instance->Configuration,"runtime"),
            "max_model_calls",0,100000,&Limit) || (Limit && Instance->RunModelCalls>=Limit)))
            return MdoAgentsRouteError(Error,"mdo_task_call_limit","Role model-call budget exhausted.");
        if (!MdoAgentsCheckDependencies(Owner,&Instance->Definition,Attempt->pAgent,&Check))
            return MdoAgentsRouteError(Error,"role_dependency",Check.sMessage);
    }
    MdoModelClientOptions Options;
    MdoModelClientOptionsInit(&Options);
    Options.ProjectId=Owner->ProductProject;
    Options.SessionId=Owner->ProductSession;
    Options.ChildAgent=Lease->Root?0:Attempt->uAgentId;
    /* The agent serializes its own attempts. Parallel children have their own
     * request identifiers. A new prompt, including a repair, starts a new id. */
    char* Id=Lease->Root ? Owner->RootRequestId : Instance ? Instance->ModelRequestId : NULL;
    if (Id) {
        if ((Attempt->eKind!=XWORK_MODEL_RETRY || !Id[0]) && !MdoModelRequestId(Id))
            return MdoAgentsRouteError(Error,"profile_headers_invalid","Cannot generate a model request identifier.");
        Options.RequestId=Id;
    }
    MdoConfigTransportSettings Transport={0};
    Transport.Size=sizeof(Transport);
    bool Configured=MdoConfigGetTransportSettings(&Transport);
    xllm_client* Client=NULL;
    size_t Matches=0;
    xrtMutexLock(Owner->RouteLock);
    MdoAgentRoute* Match=NULL;
    for (size_t i=0;i<Owner->RouteCount;i++) {
        MdoAgentRoute* Candidate=&Owner->Routes[i];
        if (Model) {
            if (strcmp(Model->Info.Id,Candidate->ModelId) || Model->Protocol!=Candidate->Protocol ||
                strcmp(Model->ReasoningEffort,Candidate->ReasoningEffort)) continue;
        } else {
            if (Attempt->sModel && strcmp(Attempt->sModel,Candidate->WireModel)) continue;
            if (Attempt->sReasoningEffort && strcmp(Attempt->sReasoningEffort,Candidate->ReasoningEffort)) continue;
        }
        Match=Candidate;
        ++Matches;
    }
    if (Matches!=1) {
        xrtMutexUnlock(Owner->RouteLock);
        return MdoAgentsRouteError(Error,"model_route",Matches?"Ambiguous model route.":"Model route unavailable.");
    }
    Options.ModelId=Match->ModelId;
    Options.Protocol=Match->Protocol;
    Options.ReasoningEffort=Match->ReasoningEffort;
    Options.MaxOutputTokens=Match->MaxOutputTokens;
    cstr WireModel=Match->WireModel;
    Lease->Online=!Owner->ExternalAcquire && MdoModelIsOnline(Owner->Models,Options.ModelId);
    if (Lease->Online && !MdoModelBindOnline(&Owner->OnlineBinding,Error)) {
        xrtMutexUnlock(Owner->RouteLock);
        return false;
    }
    bool Cache=!Owner->ExternalAcquire && Configured && !Lease->Online &&
        !MdoLocalModelOwned(Options.ModelId) && !MdoModelUsesSystemProxy(Owner->Models,Options.ModelId);
    if (Cache && !Match->Client) {
        Match->Client=MdoModelClientCreate(Owner->Models,&Options,NULL,Error);
        Match->ClientTransportRevision=Transport.Revision;
    }
    if (Cache && Match->ClientTransportRevision==Transport.Revision) Client=Match->Client;
    xrtMutexUnlock(Owner->RouteLock);
    if (Cache && !Client && Error->eCode!=XLLM_ERROR_NONE) return false;
    uint64 Member=0;
    if (Owner->ExternalAcquire) {
        if (!Owner->ExternalAcquire(Owner->ExternalModelData,Attempt,&Lease->Provider,Error)) return false;
    } else {
        bool Bound=MdoModelAcquireRoute(Owner->Models,Client,&Options,Attempt->pCancel,Attempt->uDeadline,
                                       &Member,&Lease->Provider,Error);
        if (Lease->Online && (xrtCancelRequested(Owner->OnlineBinding.Pin.Cancel) ||
            (Bound && Member!=Owner->OnlineBinding.Pin.MemberId))) {
            MdoAgentsRouteError(Error,"account_changed","Account changed during the task.");
            Error->eCode=XLLM_ERROR_CANCELLED;
            return false;
        }
        if (!Bound) return false;
    }
    *Route=Lease->Provider;
    Route->pLease=Lease;
    Route->Release=MdoAgentsReleaseModel;
    Route->Admit=MdoAgentsAdmit;
    Route->OnFailure=MdoAgentsModelFailure;
    if (Route->IncludeTool || (Instance && xrtValueCount(Instance->RevokedTools)))
        Route->IncludeTool=MdoAgentsIncludeTool;
    if (!Route->sModel) Route->sModel=WireModel;
    {
        Route->sReasoningEffort=Options.ReasoningEffort;
        if (Owner->ReadBatchWidth==1) Route->bDisableParallel=true;
        if (Model && !(Model->Info.Capabilities&XLLM_CAP_TOOL_CALL_OUT)) Route->bDisableTools=true;
        if (Instance && !MdoAgentsRequestOptions(Instance,Route,&Lease->Extra,&Check))
            return MdoAgentsRouteError(Error,"role_options",Check.sMessage);
    }
    uint32 Cap=Model?Model->MaxOutputTokens:Options.MaxOutputTokens;
    if (Left>Attempt->uEstimatedInputTokens && Left-Attempt->uEstimatedInputTokens<Cap)
        Cap=(uint32)(Left-Attempt->uEstimatedInputTokens);
    if ((!Lease->Summary || Left!=UINT64_MAX) && (!Route->uOutputLimit || Cap<Route->uOutputLimit))
        Route->uOutputLimit=Cap;
    return true;
}

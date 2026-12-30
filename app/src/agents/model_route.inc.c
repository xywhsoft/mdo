/* xwork owns each attempt. The host lends a route until settlement and
 * admits the final, read-only model input against shared product budgets. */
typedef struct MdoAgentModelLease {
    MdoAgentOwner* Owner;
    MdoAgentInstance* Instance;
    xwork_model_route Provider;
    char* Extra;
    xwork_model_attempt_kind Kind;
    bool Root, Summary, Reserved, Online, TimerAttempt, Exchanged;
    bool HeaderEof, HeaderEofDisabled, ToolDraft, IdleStream;
    uint64 Input, Output, Deadline;
} MdoAgentModelLease;

/* InstanceLock protects admission and the matching settlement. Native
 * agents without a product instance still have xwork's per-agent cap. */
static bool MdoAgentsCanRetry(const MdoAgentModelLease* Lease, uint32 Limit)
{
    if (Lease->Summary) return Limit!=0;
    if (Lease->Root) return MdoTurnCanRetry(&Lease->Owner->Turn,Limit);
    return Lease->Instance ? Lease->Instance->RetryStreak<Limit : Limit!=0;
}

static uint32 MdoAgentsStreamUsed(const MdoAgentModelLease* Lease)
{
    const MdoTurnRecovery* Turn=&Lease->Owner->Turn;
    return Lease->Root ? MdoTurnStreamStreak(Turn) :
        Lease->Instance ? Lease->Instance->StreamRetries : 0u;
}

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
    bool Retry=Lease->Kind==XWORK_MODEL_RETRY || Lease->Kind==XWORK_MODEL_CORRECTION;
    bool Stream=Lease->Kind==XWORK_MODEL_STREAM_RETRY;
    bool Repair=Lease->Kind==XWORK_MODEL_ARGUMENT_CORRECTION;
    uint32 RetryLimit=Retry ? MdoRecoveryRetryLimit() : 0;
    uint32 StreamLimit=Stream ? MdoStreamRetryLimit() : 0;
    /* Consult the live owner outside InstanceLock. An in-flight edit may
     * have revoked this attempt or changed its budget in either direction. */
    uint64 GoalLeft=UINT64_MAX;
    if (!MdoAgentsGoalLimit(Owner,&GoalLeft)) {
        xrtValueRelease(Preview);
        MdoAgentsRouteError(Error,"goal_admission_changed","Goal ownership changed before dispatch.");
        Error->eCode=XLLM_ERROR_CANCELLED;
        return XWORK_MODEL_REFUSE;
    }
    xrtMutexLock(Owner->InstanceLock);
    MdoTurnRecovery* Turn=&Owner->Turn;
    uint64 Total=MdoTokenSum(View->uDemandTokens,View->uMaxOutputTokens);
    xwork_model_admission Decision=XWORK_MODEL_REFUSE;
    if (Repair && Turn->ArgumentCorrections) {
        /* Another agent may have claimed the turn's correction meanwhile. */
        MdoAgentsRouteError(Error,"argument_correction_limit","Tool argument correction already used.");
    } else if (Stream && MdoAgentsStreamUsed(Lease)>=StreamLimit) {
        MdoAgentsRouteError(Error,"stream_retry_limit","Draft replacement budget exhausted for this turn.");
        Error->eCode=XLLM_ERROR_LIMIT;
    } else if (Retry && !MdoAgentsCanRetry(Lease,RetryLimit)) {
        MdoAgentsRouteError(Error,"retry_limit","Automatic retries exhausted for this turn.");
        Error->eCode=XLLM_ERROR_LIMIT;
    } else if (Owner->TaskCallLimit && Owner->TaskCalls>=Owner->TaskCallLimit)
        MdoAgentsRouteError(Error,"mdo_task_call_limit","Shared task model-call limit reached.");
    else if ((GoalLeft!=UINT64_MAX && Turn->Usage.Effective>=GoalLeft) ||
             (Owner->TaskTokenLimit && MdoTokenSum(Turn->Tokens,Total)>Owner->TaskTokenLimit))
        MdoAgentsRouteError(Error,"mdo_task_token_limit","The remaining task budget cannot cover this request.");
    else {
        MdoTurnRecovery Next=*Turn;
        Next.Calls=Owner->TaskCalls;
        if (Next.Calls<UINT32_MAX) ++Next.Calls;
        if (Retry && Next.Retries<UINT32_MAX) {
            ++Next.Retries;
            if (!Lease->Root || Lease->Summary) ++Next.RetryBase;
        }
        if (Stream && Next.StreamRetries<UINT32_MAX) {
            ++Next.StreamRetries;
            if (!Lease->Root) ++Next.ChildStreams;
        }
        if (Repair) ++Next.ArgumentCorrections;
        Next.Limit=Owner->TaskCallLimit;
        Next.Tokens=MdoTokenSum(Next.Tokens,Total);
        Next.TokenLimit=Owner->TaskTokenLimit;
        if (Owner->SaveTurn && !Owner->SaveTurn(Owner->ProductProject,Owner->ProductSession,&Next)) {
            MdoAgentsRouteError(Error,"mdo_retry_storage","Cannot reserve the shared token budget.");
            Decision=XWORK_MODEL_STORAGE_UNAVAILABLE;
        } else {
            *Turn=Next;
            if (Instance && !Lease->Root && !Lease->Summary) {
                if (Retry) ++Instance->RetryStreak;
                if (Stream) ++Instance->StreamRetries;
            }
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

/* HTTP success followed by a broken body, before the first model event.
 * Regenerate only direct custom drafts. Other routes own their receipts. */
static bool MdoAgentsBrokenBody(const MdoAgentModelLease* Lease, const xllm_error* Error)
{
    const xllm_diagnostics* D = &Error->tDiagnostics;
    return !Lease->Online && !Lease->Summary && !Lease->Owner->ExternalAcquire &&
        Error->eCode == XLLM_ERROR_NETWORK && !D->bModelDataDelivered &&
        D->uResponseStatus == 200 && !strcmp(D->sTransportPhase,"body") &&
        !strcmp(D->sTransportError,"http_protocol") && !Error->sProviderCode[0] && !Error->sProviderType[0];
}

static void MdoAgentsFailurePolicy(void* Data,const xllm_error* Error,bool Exchanged,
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
    /* The managed gateway records an upstream HTTP refusal under the
     * original key. A repeat with that key would return 409. Only a typed
     * refusal before delivery can start a new request here. Never rotate
     * on an interrupted upload or on a gateway admission limit. */
    bool Quota=!strcmp(Kind,"service_quota_exceeded");
    if (Lease->Online && Exchanged && Error->iHttpStatus==429 &&
        (Quota || !strcmp(Kind,"upstream_rate_limited"))) {
        MdoAgentOwner* Owner=Lease->Owner;
        uint32 Limit=MdoRecoveryRetryLimit();
        xrtMutexLock(Owner->InstanceLock);
        bool Available=MdoAgentsCanRetry(Lease,Limit) &&
            (!Owner->TaskCallLimit || Owner->TaskCalls<Owner->TaskCallLimit);
        xrtMutexUnlock(Owner->InstanceLock);
        if (!Available || Error->tDiagnostics.bModelDataDelivered ||
            !Error->tDiagnostics.bIdempotencyKeyPresent ||
            Failure->eMode!=XWORK_MODEL_RETRY_DEFAULT ||
            !Owner->OnlineBinding.Release || xrtCancelRequested(Owner->OnlineBinding.Pin.Cancel)) {
            Failure->eMode=XWORK_MODEL_RETRY_DENY;
            return;
        }
        if (Quota && Failure->uMinimumDelayMs<MDO_PROVIDER_QUOTA_RETRY_MS)
            Failure->uMinimumDelayMs=MDO_PROVIDER_QUOTA_RETRY_MS;
        if (Lease->Root) Owner->RootRequestId[0]=0;
        else if (Lease->Instance) Lease->Instance->ModelRequestId[0]=0;
        return; /* xwork waits, then admission reserves one ordinary retry. */
    }
    if (Error->eCode==XLLM_ERROR_TOOL_ARGUMENTS) {
        /* Only xllm can certify a complete generation rejected before hooks.
         * Never infer this from provider prose or an ordinary parse error. */
        if (Exchanged && !Lease->Summary && Failure->eMode==XWORK_MODEL_RETRY_DEFAULT) {
            xrtMutexLock(Lease->Owner->InstanceLock);
            bool Available=!Lease->Owner->Turn.ArgumentCorrections;
            xrtMutexUnlock(Lease->Owner->InstanceLock);
            Failure->eMode=Available ? XWORK_MODEL_RETRY_ARGUMENTS : XWORK_MODEL_RETRY_DENY;
        }
        return;
    }
    /* Replacing an unconfirmed generation can cost another inference. Only
     * direct, fully sent requests without a single response byte qualify.
     * The managed gateway owns its status probes and keyed retries. */
    if (Exchanged && !Lease->Online && !Lease->Summary && !Lease->Owner->ExternalAcquire &&
        Failure->eMode==XWORK_MODEL_RETRY_DEFAULT && xworkModelHeaderEof(Error) &&
        !strcmp(Kind,"network")) {
        Lease->HeaderEof=true;
        if (!MdoRegenerateOnHeaderEof()) {
            Lease->HeaderEofDisabled=true;
            Failure->eMode=XWORK_MODEL_RETRY_DENY;
            return;
        }
    }
    /* xwork may replace only the current generation before tool dispatch.
     * A new lease must pass budget, goal and permission checks again. */
    bool Direct=Exchanged && !Lease->Summary && !Lease->Online && !Lease->Owner->ExternalAcquire &&
        Lease->Kind!=XWORK_MODEL_CORRECTION && Lease->Kind!=XWORK_MODEL_ARGUMENT_CORRECTION &&
        Failure->eMode==XWORK_MODEL_RETRY_DEFAULT;
    /* Require parser evidence, never infer a safe replacement from HTTP 200,
     * free-form provider text, or a normalized "other" tag. */
    Lease->ToolDraft=Direct && !strcmp(Kind,"service_unavailable") && xworkModelToolDraftFault(Error);
    Lease->IdleStream=Direct && xworkModelIdleStream(Error);
    bool Stalled=Lease->IdleStream || (Error->eCode==XLLM_ERROR_TIMEOUT && Error->tDiagnostics.bOpenDraft);
    bool Broken=MdoAgentsBrokenBody(Lease,Error);
    if (Exchanged && (Lease->HeaderEof || Lease->ToolDraft || Stalled || Broken || Error->eCode==XLLM_ERROR_INCOMPLETE_RESPONSE ||
        (Error->eCode==XLLM_ERROR_NETWORK && Error->tDiagnostics.bModelDataDelivered))) {
        if (!Lease->Summary) {
            if (Failure->eMode!=XWORK_MODEL_RETRY_DEFAULT) return;
            if ((!Error->tDiagnostics.bModelDataDelivered && Lease->Online) ||
                (!Stalled && !Lease->ToolDraft && strcmp(Kind,"network") && strcmp(Kind,"invalid_response"))) {
                Failure->eMode=XWORK_MODEL_RETRY_DENY;
                return;
            }
            /* Check before announcing a retry. Calls and tokens remain shared. */
            uint32 Limit=MdoStreamRetryLimit();
            xrtMutexLock(Lease->Owner->InstanceLock);
            uint32 Used=MdoAgentsStreamUsed(Lease);
            xrtMutexUnlock(Lease->Owner->InstanceLock);
            Failure->eMode=Used>=Limit ? XWORK_MODEL_RETRY_DENY :
                Lease->HeaderEof ? XWORK_MODEL_RETRY_HEADER_EOF_STEP : XWORK_MODEL_RETRY_STREAM_STEP;
            if ((Lease->HeaderEof || Lease->ToolDraft ||
                 (Stalled && !Error->tDiagnostics.uLastProgressKind)) && Used<Limit) {
                uint32 Delay=1000u << (Used<5u ? Used : 5u);
                if (Failure->uMinimumDelayMs<Delay) Failure->uMinimumDelayMs=Delay;
            }
            Failure->uStreamRetryLimit=Limit;
            if (Broken && Failure->uMinimumDelayMs<1000u) Failure->uMinimumDelayMs=1000u;
            return;
        }
        if (Lease->Online) {
            if (Lease->Root) Lease->Owner->RootRequestId[0]=0;
            else if (Lease->Instance) Lease->Instance->ModelRequestId[0]=0;
        }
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
    /* A resumed worker has fresh xwork counters but the same durable streak.
     * Keep the actual upstream error instead of a wait followed by a local refusal. */
    if (Failure->eMode==XWORK_MODEL_RETRY_DEFAULT && xllmErrorRetryable(Error)) {
        uint32 Limit=MdoRecoveryRetryLimit();
        xrtMutexLock(Lease->Owner->InstanceLock);
        if (!MdoAgentsCanRetry(Lease,Limit)) Failure->eMode=XWORK_MODEL_RETRY_DENY;
        xrtMutexUnlock(Lease->Owner->InstanceLock);
    }
}

static void MdoAgentsModelFailure(void* Data,const xllm_error* Error,bool Exchanged,
    xwork_model_failure* Failure)
{
    MdoAgentModelLease* L=Data;
    MdoAgentOwner* O=L->Owner;
    MdoRetryTrace T={0};
    /* A typed upstream refusal may retire this ID during policy selection. */
    cstr Id=L->Root ? O->RootRequestId : L->Instance ? L->Instance->ModelRequestId : NULL;
    if (Id && strlen(Id)==32u && strspn(Id,"0123456789abcdef")==32u) memcpy(T.LocalId,Id,33);
    MdoAgentsFailurePolicy(Data,Error,Exchanged,Failure);
    if (!Exchanged || !Error->tDiagnostics.uStartedMs || (!L->Root && !L->Instance)) return;
    T.StartedMs=Error->tDiagnostics.uStartedMs;
    strcpy(T.Code,MdoSessionFailureTag(Error->sProviderCode));
    strcpy(T.Type,MdoSessionFailureTag(Error->sProviderType));
    uint32 Normal=MdoRecoveryRetryLimit(),Stream=MdoStreamRetryLimit();
    bool Draft=L->HeaderEof || L->ToolDraft || L->IdleStream || MdoAgentsBrokenBody(L,Error) ||
        Error->eCode==XLLM_ERROR_INCOMPLETE_RESPONSE ||
        (Error->eCode==XLLM_ERROR_TIMEOUT && Error->tDiagnostics.bOpenDraft) ||
        (Error->eCode==XLLM_ERROR_NETWORK && Error->tDiagnostics.bModelDataDelivered);
    uint32 Delay=Error->tDiagnostics.uRetryAfterMs;
    if (Delay<Failure->uMinimumDelayMs) Delay=Failure->uMinimumDelayMs;
    cstr Action=MdoModelRecoveryAction(MdoModelErrorKind(Error));
    xrtMutexLock(O->InstanceLock);
    uint64 Used=L->Root ? MdoTurnRetryStreak(&O->Turn) : L->Instance->RetryStreak;
    if (L->Summary) Used=Error->tDiagnostics.uAttemptCount ? Error->tDiagnostics.uAttemptCount-1u : 0u;
    uint32 Streams=MdoAgentsStreamUsed(L);
    T.OrdinaryLeft=Used<Normal ? Normal-(uint32)Used : 0;
    T.StreamLeft=Streams<Stream ? Stream-Streams : 0;
    T.StreamUsed=Streams;
    T.HasStreamUsed=!L->Summary && Draft;
    cstr Decision="not_retryable";
    if (O->TaskCallLimit && O->TaskCalls>=O->TaskCallLimit) Decision="task_call_limit";
    else if (!strcmp(Action,"check_request")) Decision="check_request";
    else if (L->HeaderEofDisabled) Decision="header_eof_disabled";
    else if (L->Summary && Draft && !T.OrdinaryLeft) Decision=Normal ? "summary_exhausted" : "summary_disabled";
    else if (L->Summary && Error->eCode==XLLM_ERROR_INCOMPLETE_RESPONSE &&
             Failure->eMode==XWORK_MODEL_RETRY_DENY) Decision="summary_exhausted";
    else if (!L->Summary && Draft && !T.StreamLeft) Decision=Stream ? "stream_exhausted" : "stream_disabled";
    else if (Failure->eMode==XWORK_MODEL_RETRY_DENY &&
             (!strcmp(Action,"check_account") || !strcmp(Action,"check_allowance"))) Decision="provider_refusal";
    else if (!T.OrdinaryLeft && !Draft && xllmErrorRetryable(Error))
        Decision=Normal ? "ordinary_exhausted" : "ordinary_disabled";
    else if (Delay>60000u) Decision="retry_after_limit";
    else if (L->Deadline && L->Deadline!=XLLM_DEADLINE_NEVER &&
             xllmClockUs()+(uint64)(Delay?Delay:100u)*1000u>=L->Deadline) Decision="deadline";
    else if (Failure->eMode==XWORK_MODEL_RETRY_DENY) Decision="policy_denied";
    else if (!Draft && Error->tDiagnostics.bModelDataDelivered) Decision="unclassified_stream";
    else if (L->Summary && Draft) Decision="summary_retry";
    else if (Draft || xllmErrorRetryable(Error)) Decision="eligible";
    strcpy(T.Decision,Decision);
    if (L->Root) O->RootTrace=T;
    else L->Instance->RetryTrace=T;
    xrtMutexUnlock(O->InstanceLock);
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
        } else if (Error && (Lease->HeaderEof || MdoAgentsBrokenBody(Lease,Error) ||
                   Error->tDiagnostics.bModelDataDelivered ||
                   Error->eCode==XLLM_ERROR_OUTPUT_LIMIT || Error->eCode==XLLM_ERROR_TIMEOUT ||
                   Error->eCode==XLLM_ERROR_INCOMPLETE_RESPONSE)) Used=Estimated=Reserved;
        xrtMutexLock(Owner->InstanceLock);
        MdoTurnRecovery* Turn=&Owner->Turn;
        /* Admission reserves the budget up front. Only settled attempts belong
         * in the live workbench counts. A cancelled start may have no exchange. */
        if (Lease->Root && (Usage || Lease->Exchanged || (Error && Error->tDiagnostics.uAttemptCount))) {
            ++Owner->LiveModels;
            if (!Lease->Summary && Lease->Kind!=XWORK_MODEL_RETRY && Lease->Kind!=XWORK_MODEL_STREAM_RETRY &&
                Lease->Kind!=XWORK_MODEL_RECONNECT) ++Owner->LiveTurns;
        }
        Turn->Tokens=MdoTokenSum(Turn->Tokens>=Reserved?Turn->Tokens-Reserved:0,Used);
        Turn->EstimatedTokens=MdoTokenSum(Turn->EstimatedTokens,Estimated);
        /* The reservation included maximum output. Classify a token stop
         * only after replacing it with the settled use. */
        if (Owner->TaskTokenLimit && Turn->Tokens>=Owner->TaskTokenLimit && Error) {
            MdoRetryTrace* T=Lease->Root ? &Owner->RootTrace : Lease->Instance ? &Lease->Instance->RetryTrace : NULL;
            if (T && T->StartedMs && T->StartedMs==Error->tDiagnostics.uStartedMs &&
                (!strcmp(T->Decision,"eligible") || !strcmp(T->Decision,"summary_retry"))) strcpy(T->Decision,"task_token_limit");
        }
        /* One receipt per route release, covering children, corrections,
         * compaction and failed attempts that returned billable usage. */
        if (Usage) {
            bool Known=(Usage->uReported & XLLM_USAGE_TOTAL) ||
                ((Usage->uReported & XLLM_USAGE_INPUT) && (Usage->uReported & XLLM_USAGE_OUTPUT));
            MdoUsageRecord(&Turn->Usage,Usage->uTotalTokens,Usage->uInputTokens,Usage->uOutputTokens,
                (Usage->uReported & XLLM_USAGE_CACHE_READ) ? Usage->uCachedInputTokens : 0u,Known);
        } else if (Estimated || Result==XLLM_RESULT_OK)
            MdoUsageRecord(&Turn->Usage,0u,0u,0u,0u,false);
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
    Lease->Deadline=Attempt->uDeadline;
    Route->Release=MdoAgentsReleaseModel;
    Route->OnFailure=MdoAgentsModelFailure;
    Route->pLease=Lease;
    xrtMutexLock(Owner->InstanceLock);
    if (Lease->Root) {
        Owner->ModelWait=NULL;
        Owner->RootTrace.StartedMs=0;
    }
    for (MdoAgentInstance* I=Owner->Instances;I;I=I->Next)
        if (I->Agent==Attempt->pAgent) { Lease->Instance=I; break; }
    MdoAgentInstance* Instance=Lease->Instance;
    if (Instance) {
        Instance->ModelAgentId=Attempt->uAgentId;
        Instance->RetryTrace.StartedMs=0;
    }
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
        if (Attempt->eKind==XWORK_MODEL_RECONNECT && !Id[0])
            return MdoAgentsRouteError(Error,"request_already_exists","Original request identity unavailable.");
        if (((Attempt->eKind!=XWORK_MODEL_RETRY && Attempt->eKind!=XWORK_MODEL_RECONNECT) ||
             !Id[0]) && !MdoModelRequestId(Id))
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
        if (Attempt->eKind==XWORK_MODEL_RECONNECT &&
            (!Lease->Online || !MdoModelCheckReceipt(&Lease->Provider,Attempt->uDeadline,Error)))
            return false;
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

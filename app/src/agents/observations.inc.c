/* Called after a successful tool, under xwork's per-agent callback lock.
 * Keep only digests. A different call ID, JSON whitespace or wall clock
 * duration is not a new observation. Compare with the most recent result
 * for that target, so that A -> B -> A is real progress. */
static void MdoObservationRecord(MdoObservationWindow* Window,cstr Tool,cstr Target,cstr Output)
{
    xsha256 Hash;
    uint8 Key[32],Value[32];
    xrtSha256Init(&Hash);
    if (!MdoAgentRecoveryHashString(&Hash,Tool) ||
        !MdoAgentRecoveryHashString(&Hash,Target) ||
        !xrtSha256Final(&Hash,Key) || !xrtSha256(Output,strlen(Output),Value)) return;
    if (!Window->Observed) xrtSha256Init(&Window->Batch);
    xrtSha256Update(&Window->Batch,Key,sizeof(Key));
    xrtSha256Update(&Window->Batch,Value,sizeof(Value));
    Window->Observed=true;
    MdoObservation* Item=NULL;
    for (size_t i=0;i<Window->Count;++i) {
        if (!memcmp(Key,Window->Items[i].Key,sizeof(Key))) {
            Item=&Window->Items[i];
            if (!memcmp(Value,Item->Value,sizeof(Value))) return;
            break;
        }
    }
    if (!Item) {
        Item=&Window->Items[Window->Next];
        if (Window->Count<MDO_OBSERVATIONS) ++Window->Count;
        Window->Next=(Window->Next+1)%MDO_OBSERVATIONS;
        memcpy(Item->Key,Key,sizeof(Key));
    }
    memcpy(Item->Value,Value,sizeof(Value));
    Window->Fresh=true;
}

static void MdoObservationCommand(xvalue* Result)
{
    xrtValueObjectRemove(Result,XRT_STR_LITERAL("duration_ms"));
    /* A fresh output artifact is allocated even for identical stdout. */
    cstr Streams[]={"stdout","stderr"};
    for (size_t i=0;i<2;++i) {
        xvalue* Stream=xrtValueObjectEdit(Result,xrtStrView(Streams[i]));
        if (!Stream) continue;
        xrtValueObjectRemove(Stream,XRT_STR_LITERAL("path"));
        xrtValueObjectRemove(Stream,XRT_STR_LITERAL("native_path"));
    }
}

/* The built-in read tool echoes the requested byte budget in its footer.
 * Keep the actual next offset and all file data in the comparison. */
static char* MdoObservationPage(cstr Output)
{
    cstr Tail=Output+strlen(Output);
    if (Tail-Output<2 || memcmp(Tail-2,"]\n",2)) return NULL;
    cstr Digits=Tail-2;
    while (Digits>Output && Digits[-1]>='0' && Digits[-1]<='9') --Digits;
    static const char Field[]=", max_bytes=";
    size_t N=sizeof(Field)-1;
    if ((size_t)(Digits-Output)<N || memcmp(Digits-N,Field,N)) return NULL;
    cstr Line=Digits-N;
    while (Line>Output && Line[-1]!='\n') --Line;
    if (strstr(Line,"[truncated: more content remains; continue with offset=")!=Line) return NULL;
    return xrtStrDupN(Output,(size_t)(Digits-Output));
}

/* Compare status and wait by the same task identity, independent of the
 * request's timeout, ordering, and any/all mode. Only use IDs returned by
 * the scoped tool, never unverified arguments from a model. */
static bool MdoObservationTask(MdoObservationWindow* Window,const xvalue* Item,bool Waiting)
{
    uint64 Id=0;
    bool Finished=false;
    if (!MdoAgentConfigNumber(Item,"task_id",0,UINT64_MAX,&Id) || !Id ||
        !xrtValueGetBool(MdoAgentConfigGet(Item,"finished"),&Finished)) return false;
    char Key[32];
    snprintf(Key,sizeof(Key),"%llu",(unsigned long long)Id);
    char* State=xrtJsonStringify(Item,false,NULL);
    if (!State) return false;
    MdoObservationRecord(Window,"status",Key,State);
    xrtFree(State);
    if (Waiting && !Finished && Window->PendingCount<32) {
        for (uint32 i=0;i<Window->PendingCount;i++) if (Window->Pending[i]==Id) return true;
        Window->Pending[Window->PendingCount++]=Id;
    }
    return true;
}

static bool MdoObservationPoll(MdoObservationWindow* Window,bool Wait,cstr Output)
{
    xvalue* Report=xrtJsonParse(xrtStrView(Output));
    bool Ok=false,Ready=false;
    if (!Wait) Ok=MdoObservationTask(Window,Report,true);
    else if (xrtValueGetBool(MdoAgentConfigGet(Report,"ready"),&Ready)) {
        const xvalue* Tasks=MdoAgentConfigGet(Report,"tasks");
        size_t N=xrtValueCount(Tasks);
        Ok=N>0 && N<=32;
        for (size_t i=0;Ok && i<N;++i)
            Ok=MdoObservationTask(Window,xrtValueArrayGet(Tasks,i),!Ready);
    }
    xrtValueRelease(Report);
    return Ok;
}

static void MdoObservationTool(MdoObservationWindow* Window,const xwork_hook_event* Tool,bool Unchanged)
{
    if (!Tool || !Tool->sToolName) return;
    cstr Name=Tool->sToolName;
    bool Wait=!strcmp(Name,"wait"),Poll=Wait || !strcmp(Name,"status");
    if (Tool->ePhase==XWORK_HOOK_BEFORE_TOOL) {
        if (Poll && !Window->PollStarted) Window->PollStarted=MdoMonotonicUs();
        return;
    }
    if (!Tool->bSuccess) return;
    bool Command=!strcmp(Name,"exec");
    if (!Unchanged && !Command && (Tool->uEffects & (XWORK_TOOL_EFFECT_WORKSPACE_WRITE |
        XWORK_TOOL_EFFECT_PROCESS | XWORK_TOOL_EFFECT_AGENT_DELEGATION | XWORK_TOOL_EFFECT_SCHEDULE))) {
        /* A verified identical write counts as an observation below. */
        Window->Action=true;
        return;
    }
    cstr Args=Tool->sArgumentsJson ? Tool->sArgumentsJson : "{}";
    cstr Output=Tool->sOutput ? Tool->sOutput : "";
    xerror* Saved=xrtTakeError();
    if (Poll && MdoObservationPoll(Window,Wait,Output)) {
        xrtClearError();
        if (Saved) xrtSetErrorTake(Saved);
        return;
    }
    xvalue* Fields=xrtJsonParse(xrtStrView(Args));
    if (Fields && !strcmp(Name,"read")) {
        /* Page position matters. A larger byte allowance that returns
         * exactly the same page must not evade the guard. */
        xrtValueObjectRemove(Fields,XRT_STR_LITERAL("max_bytes"));
        xrtValueObjectRemove(Fields,XRT_STR_LITERAL("max_lines"));
    }
    char* Target=Fields ? xrtJsonStringify(Fields,false,NULL) : NULL;
    xvalue* Parsed=Command ? xrtJsonParse(xrtStrView(Output)) : NULL;
    if (Parsed) MdoObservationCommand(Parsed);
    char* Text=Parsed ? xrtJsonStringify(Parsed,false,NULL) : NULL;
    if (!strcmp(Name,"read")) Text=MdoObservationPage(Output);
    MdoObservationRecord(Window,Name,Target ? Target : Args,Unchanged ? "unchanged" : Text ? Text : Output);
    xrtFree(Text);xrtFree(Target);
    xrtValueRelease(Parsed);xrtValueRelease(Fields);
    xrtClearError();
    if (Saved) xrtSetErrorTake(Saved);
}

/* xwork forwards the diagnostic code to the event sink even for local
 * errors. Leave the model error kind unset to avoid provider recovery. */
static xwork_result MdoAgentsTaskLimit(xwork_error* Error,xwork_error_code Code,cstr Kind,cstr Message)
{
    MdoAgentsError(Error,Code,Message);
    if (Error) snprintf(Error->tModelError.sProviderCode,sizeof(Error->tModelError.sProviderCode),"%s",Kind);
    return XWORK_RESULT_LIMIT;
}

/* CONTEXT runs after xwork persists the entire ordered tool batch, before
 * compaction, request construction and the next model call. Never deny a
 * completed tool, invent a user message, or replay successful side effects. */
static xwork_result MdoObservationBoundary(MdoObservationWindow* Window,MdoAgentOwner* Owner,
    const xwork_agent_extension_context* Native,xwork_error* Error)
{
    if (!Window->Observed && !Window->Action) return XWORK_RESULT_OK;
    char Digest[65]={0};
    uint8 Bytes[32];
    if (Window->Observed && xrtSha256Final(&Window->Batch,Bytes)) {
        static const char Hex[]="0123456789abcdef";
        for (size_t i=0;i<sizeof(Bytes);++i) {
            Digest[2*i]=Hex[Bytes[i]>>4];
            Digest[2*i+1]=Hex[Bytes[i]&15];
        }
    }
    uint32 Count=Window->PendingCount;
    uint64 Started=Window->PollStarted;
    Window->PendingCount=0;
    Window->PollStarted=0;
    bool Resumed=Window->Stopped[0] && !strcmp(Window->Stopped,Digest);
    if (Window->Stopped[0]) {
        Window->Stopped[0]=0;
        xrtMutexLock(Owner->InstanceLock);
        Owner->Turn.Repeat[0]=0;
        xrtMutexUnlock(Owner->InstanceLock);
    }
    /* Keep independent read digests across mutations. A changed result
     * refreshes its own slot, even in a read/write/read sequence. */
    Window->Repeats=Window->Action ? 0 : Resumed && !Count ? MDO_REPEAT_LIMIT :
        Window->Fresh ? 0 : Window->Repeats+1;
    Window->Observed=Window->Fresh=Window->Action=false;
    if (Count && Window->Repeats) {
        /* Wait outside callback/owner locks. Include time already spent in
         * the tool, so a real blocking wait incurs no second sleep. */
        uint64 Seconds=Window->Repeats>=7 ? 60 : 1u<<(Window->Repeats-1);
        uint64 Until=(Started ? Started : MdoMonotonicUs())+Seconds*1000000u;
        if (Native->uDeadline && Native->uDeadline<Until) Until=Native->uDeadline;
        xwork_error WaitError;
        xwork_result Result=xworkRuntimeWaitTasks(Owner->Runtime,Window->Pending,Count,
            XWORK_TASK_WAIT_ANY,Until,Native->pCancel,NULL,&WaitError);
        if (Result==XWORK_RESULT_CANCELLED) {
            if (Error) *Error=WaitError;
            return Result;
        }
        if (Native->uDeadline && MdoDeadlineExpired(Native->uDeadline)) {
            MdoAgentsError(Error,XWORK_ERROR_TIMEOUT,"task deadline expired while waiting for progress");
            return XWORK_RESULT_TIMEOUT;
        }
        if (Result==XWORK_RESULT_OK) Window->Repeats=0;
        if (Result==XWORK_RESULT_TIMEOUT && Window->Repeats<12) return XWORK_RESULT_OK;
    }
    if (Window->Repeats<MDO_REPEAT_LIMIT) return XWORK_RESULT_OK;
    if (Native->pAgent==Owner->RootAgent) {
        xrtMutexLock(Owner->InstanceLock);
        memcpy(Owner->Turn.Repeat,Digest,sizeof(Digest));
        xrtMutexUnlock(Owner->InstanceLock);
    }
    return MdoAgentsTaskLimit(Error,XWORK_ERROR_LOOP_GUARD,"mdo_repeated_results",
        "Repeated tool results without progress. Stopped before the next model call. "
        "Review the completed steps and provide a different next step.");
}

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

static void MdoObservationTool(MdoObservationWindow* Window,const xwork_hook_event* Tool)
{
    if (!Tool || !Tool->bSuccess || !Tool->sToolName) return;
    cstr Name=Tool->sToolName;
    bool Command=!strcmp(Name,"exec");
    if (!Command && (Tool->uEffects & (XWORK_TOOL_EFFECT_WORKSPACE_WRITE |
        XWORK_TOOL_EFFECT_PROCESS | XWORK_TOOL_EFFECT_AGENT_DELEGATION | XWORK_TOOL_EFFECT_SCHEDULE))) {
        /* A write and its verification may finish in the same parallel batch.
         * Invalidate prior reads only at the boundary, independent of order. */
        Window->Action=true;
        return;
    }
    cstr Args=Tool->sArgumentsJson ? Tool->sArgumentsJson : "{}";
    cstr Output=Tool->sOutput ? Tool->sOutput : "";
    xerror* Saved=xrtTakeError();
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
    MdoObservationRecord(Window,Name,Target ? Target : Args,Text ? Text : Output);
    xrtFree(Text);xrtFree(Target);
    xrtValueRelease(Parsed);xrtValueRelease(Fields);
    xrtClearError();
    if (Saved) xrtSetErrorTake(Saved);
}

/* CONTEXT runs after xwork persists the entire ordered tool batch, before
 * compaction, request construction and the next model call. Never deny a
 * completed tool, invent a user message, or replay successful side effects. */
static xwork_result MdoObservationBoundary(MdoObservationWindow* Window,xwork_error* Error)
{
    if (Window->Action) {
        memset(Window,0,sizeof(*Window));
        return XWORK_RESULT_OK;
    }
    if (!Window->Observed) return XWORK_RESULT_OK;
    Window->Repeats=Window->Fresh ? 0 : Window->Repeats+1;
    Window->Observed=Window->Fresh=false;
    if (Window->Repeats<MDO_REPEAT_LIMIT) return XWORK_RESULT_OK;
    MdoAgentsError(Error,XWORK_ERROR_LOOP_GUARD,
        "Repeated tool results without progress. Stopped before the next model call. "
        "Review the completed steps and provide a different next step.");
    return XWORK_RESULT_LIMIT;
}

/* Keep the full durable ledger for replay. Age only reproducible tool
 * output in the already-owned request. Advancing in whole blocks avoids
 * changing the prefix on every appended tool call. */
static const xllm_tool_call* MdoHistoryCall(const xllm_message* Batch,const xllm_message* Result)
{
    if(!Batch || !Result->sToolCallId)return NULL;
    for(size_t I=0;I<Batch->iToolCallCount;I++){
        const xllm_tool_call* Call=&Batch->pToolCalls[I];
        if(Call->sId && Call->sName && !strcmp(Call->sId,Result->sToolCallId))return Call;
    }
    return NULL;
}

/* xwork journals execution status and the tool name ahead of the payload.
 * Keep that envelope in the request and never reuse a failed result. */
static const char* MdoHistoryPayload(const char* Text,const char* Tool)
{
    static const char Prefix[]="status: success\ntool: ";
    if(!Text || strncmp(Text,"status: ",8))return Text;
    if(strncmp(Text,Prefix,sizeof(Prefix)-1))return NULL;
    Text+=sizeof(Prefix)-1;
    size_t N=strlen(Tool);
    return !strncmp(Text,Tool,N) && Text[N]=='\n'?Text+N+1:NULL;
}

static bool MdoHistoryExcerpt(xllm_message* Message,size_t Limit)
{
    const char* Text=Message->sContent;
    size_t N=strlen(Text);
    if(N<=Limit+160u || strstr(Text,"[... older tool output pruned"))return false;
    size_t Head=Limit*3/4, Tail=N-(Limit-Head);
    while(Head && ((unsigned char)Text[Head]&0xc0)==0x80)--Head;
    while(Tail<N && ((unsigned char)Text[Tail]&0xc0)==0x80)++Tail;
    char* Start=xrtStrDupN(Text,Head);
    char* Short=Start?xrtFormat("%s\n[... older tool output pruned; full result in session history ...]\n%s",Start,Text+Tail):NULL;
    bool Changed=Short && xllmMessageSetContent(Message,Short);
    xrtFree(Start);xrtFree(Short);
    return Changed;
}

/* Default host registrations share the same strategy vocabulary as
 * extensions. Keep the tuned background worker for uncustomized tools. */
static mdo_context_strategy MdoContextBuiltin(cstr Id)
{
    static const struct {cstr Id; mdo_context_strategy Strategy;} Defaults[]={
        {"read",MDO_CONTEXT_DELTA},{"grep",MDO_CONTEXT_EXCERPT},
        {"glob",MDO_CONTEXT_DEDUP},{"exec",MDO_CONTEXT_EXCERPT},
        {"list",MDO_CONTEXT_DEDUP},{"search",MDO_CONTEXT_EXCERPT}
    };
    for(size_t I=0;I<sizeof(Defaults)/sizeof(*Defaults);I++)
        if(!strcmp(Id,Defaults[I].Id))return Defaults[I].Strategy;
    return MDO_CONTEXT_DEFAULT;
}

static bool MdoContextLegacy(MdoAgentInstance*,const xllm_tool_call*);
/* Provider continuations store references to the live calls. Their results
 * remain eligible for the same reductions as an ordinary tool batch. */
static bool MdoHistoryOpaqueBatch(const xllm_message* Batch)
{
    return Batch->sNative && !xllmMessageHasReplay(Batch);
}

static bool MdoHistoryReducible(MdoAgentInstance* Instance,const xllm_message* Batch,const xllm_message* M)
{
    if(M->eRole!=XLLM_ROLE_TOOL || M->iPartCount || !M->sContent || M->sNative ||
       !Batch || MdoHistoryOpaqueBatch(Batch) || Batch->iPartCount)return false;
    const xllm_tool_call* C=MdoHistoryCall(Batch,M);
    return C && MdoHistoryPayload(M->sContent,C->sName) && MdoContextBuiltin(C->sName)!=MDO_CONTEXT_DEFAULT &&
        MdoContextLegacy(Instance,C);
}

/* Precompute excerpts on owned copies. The worker only touches Pending;
 * Saved belongs to the request thread. A cold render must produce the
 * same bytes as a warm one, including after a new Agent opens the ledger. */
#define MDO_DIGEST_BATCH 64u
#define MDO_DIGEST_SLOTS 1024u
typedef struct MdoHistoryDigest {
    uint8 Hash[32];
    char Summary[448];
} MdoHistoryDigest;
typedef struct MdoHistoryDigestJob {
    char* Input;
    MdoHistoryDigest Result;
} MdoHistoryDigestJob;
struct MdoHistoryDigestCache {
    MdoHistoryDigest Saved[MDO_DIGEST_SLOTS];
    MdoHistoryDigestJob Pending[MDO_DIGEST_BATCH];
    size_t Count,Bytes;
    xthread* Thread;
    xatomic32 Ready;
};

static void MdoHistoryExtract(const char* Text,char* Out,size_t Capacity)
{
    size_t N=strlen(Text);
    if(N<960)return;
    size_t Head=144,Tail=N-92u,Focus=0,Length=0;
    while(Head && ((unsigned char)Text[Head]&0xc0)==0x80)--Head;
    while(Tail<N && ((unsigned char)Text[Tail]&0xc0)==0x80)++Tail;
    /* Prefer a diagnostic or a declaration from the omitted middle.
     * Keep it as quoted tool data under the original tool call ID. */
    const char* Keys[]={"error:", "failed", "FAIL", "warning:", "TODO", "class ", "function ", "def ", "struct "};
    for(size_t I=0;I<sizeof(Keys)/sizeof(Keys[0]);I++){
        const char* Match=strstr(Text+Head,Keys[I]);
        if(!Match || Match>=Text+Tail)continue;
        Focus=Match-Text;
        while(Focus>Head && Text[Focus-1]!='\n' && Match-(Text+Focus)<32)--Focus;
        while(Focus<Tail && ((unsigned char)Text[Focus]&0xc0)==0x80)++Focus;
        while(Focus+Length<Tail && Length<112u && Text[Focus+Length]!='\n')++Length;
        while(Length && ((unsigned char)Text[Focus+Length]&0xc0)==0x80)--Length;
        break;
    }
    int Written=snprintf(Out,Capacity,"%.*s\n[older tool excerpts; %u bytes in history]\n%.*s\n...\n%s",
        (int)Head,Text,(unsigned)N,(int)Length,Text+Focus,Text+Tail);
    if(Written<=0 || (size_t)Written>=Capacity)Out[0]=0;
}
static int32 MdoHistoryDigestWorker(ptr Data)
{
    MdoHistoryDigestCache* C=Data;
    for(size_t I=0;I<C->Count && !xrtThreadStopping();I++){
        MdoHistoryDigestJob* Job=&C->Pending[I];
        MdoHistoryExtract(Job->Input,Job->Result.Summary,sizeof(Job->Result.Summary));
    }
    xrtAtomic32Store(&C->Ready,1u,XMEMORY_RELEASE);
    return 0;
}
static MdoHistoryDigest* MdoHistoryDigestSlot(MdoHistoryDigestCache* C,const uint8* Hash)
{
    unsigned Slot=((unsigned)Hash[0]<<8)|Hash[1];
    for(unsigned I=0;I<12u;I++){
        MdoHistoryDigest* D=&C->Saved[(Slot+I)%MDO_DIGEST_SLOTS];
        if(!D->Summary[0] || !memcmp(D->Hash,Hash,32u))return D;
    }
    return NULL;
}
static void MdoHistoryDigestCollect(MdoHistoryDigestCache* C,bool Close)
{
    if(C->Thread){
        if(!Close && !xrtAtomic32Load(&C->Ready,XMEMORY_ACQUIRE))return;
        if(Close)xrtThreadStop(C->Thread);
        xrtThreadWait(C->Thread);
        xrtThreadDestroy(C->Thread);
        C->Thread=NULL;
    }
    for(size_t I=0;I<C->Count;I++){
        MdoHistoryDigestJob* Job=&C->Pending[I];
        if(!Close && Job->Result.Summary[0]){
            MdoHistoryDigest* Slot=MdoHistoryDigestSlot(C,Job->Result.Hash);
            if(Slot)*Slot=Job->Result;
        }
        xrtFree(Job->Input);
    }
    C->Count=C->Bytes=0;
}
static void MdoHistoryDigestRelease(MdoHistoryDigestCache* C)
{
    if(!C)return;
    MdoHistoryDigestCollect(C,true);
    xrtFree(C);
}
static void MdoHistoryDigestMessage(MdoHistoryDigestCache* C,xllm_message* M,bool Apply)
{
    if(!Apply && (!C || C->Thread || C->Count==MDO_DIGEST_BATCH))return;
    size_t Size=strlen(M->sContent);
    if(Size<960 || Size>16384){
        if(Apply)MdoHistoryExcerpt(M,768u);
        return;
    }
    uint8 Hash[32];
    MdoHistoryDigest* Slot=C && xrtSha256(M->sContent,Size,Hash)?MdoHistoryDigestSlot(C,Hash):NULL;
    if(Apply){
        /* Never send a temporary head/tail excerpt while the digest is
         * pending. Use the same bounded extractor even if the cache is full. */
        char Local[sizeof(Slot->Summary)]={0};
        char* Text=Slot?Slot->Summary:Local;
        if(!Text[0]){
            MdoHistoryExtract(M->sContent,Text,sizeof(Local));
            if(Slot)memcpy(Slot->Hash,Hash,sizeof(Hash));
        }
        if(Text[0])xllmMessageSetContent(M,Text);
        else MdoHistoryExcerpt(M,768u);
        return;
    }
    if(!Slot || Slot->Summary[0] || C->Bytes+Size>512u*1024u)return;
    for(size_t I=0;I<C->Count;I++)
        if(!memcmp(C->Pending[I].Result.Hash,Hash,32))return;
    MdoHistoryDigestJob* Job=&C->Pending[C->Count];
    Job->Input=xrtStrDupN(M->sContent,Size);
    if(!Job->Input)return;
    Job->Result.Summary[0]=0;
    memcpy(Job->Result.Hash,Hash,32);
    ++C->Count;C->Bytes+=Size;
}

static void MdoHistoryWorkingSet(MdoAgentInstance* Instance,xllm_request* Request,uint64 Budget)
{
    /* Preserve at least the last four assistant exchanges, including all
     * parallel results in each. Never remove a tool ID or a message. */
    size_t End=Request->iMessageCount,Turns=0;
    while(End){
        if(Request->pMessages[--End].eRole==XLLM_ROLE_ASSISTANT && ++Turns==4u)break;
    }
    MdoHistoryDigestCache* C=Instance->HistoryDigests;
    if(C)MdoHistoryDigestCollect(C,false);
    uint64 Block=Budget/12u,Total=0;
    if(Block<2048u)Block=2048u;
    if(Block>32768u)Block=32768u;
    const xllm_message* Batch=NULL;
    for(size_t I=0;Budget && I<End;I++){
        const xllm_message* M=&Request->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL)Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
        if(MdoHistoryReducible(Instance,Batch,M))Total+=xllmEstimateMessageTokens(M);
    }
    if(Total<Block*2u){
        /* Release the cache after full compaction without waiting on an active worker. */
        if(C && !C->Thread){
            MdoHistoryDigestRelease(C);
            Instance->HistoryDigests=NULL;
        }
        return;
    }
    /* Precompute one block ahead, never wait for it on the request path. */
    if(!C){
        C=xrtCalloc(1,sizeof(*C));
        if(C)xrtAtomic32Init(&C->Ready,0u);
        Instance->HistoryDigests=C;
    }
    uint64 Age=(Total/Block-2u)*Block,Prepare=Age+Block;
    Batch=NULL;
    for(size_t I=0;I<End && Prepare;I++){
        xllm_message* M=&Request->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL)Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
        if(!MdoHistoryReducible(Instance,Batch,M))continue;
        uint64 Count=xllmEstimateMessageTokens(M);
        MdoHistoryDigestMessage(C,M,Age!=0);
        Age=Age>Count?Age-Count:0;
        Prepare=Prepare>Count?Prepare-Count:0;
    }
    if(C && !C->Thread && C->Count){
        xrtAtomic32Store(&C->Ready,0u,XMEMORY_RELEASE);
        C->Thread=xrtThreadCreate(MdoHistoryDigestWorker,C,0);
        if(!C->Thread)MdoHistoryDigestCollect(C,true);
    }
}

/* A baseline is a complete, unmodified read still visible in THIS request.
 * No process cache, disk freshness assumptions or skipped permission checks.
 * Partial reads, artifacts, rich results and unknown arguments stay verbatim. */
typedef struct MdoReadVersion {
    const char* Arguments;
    const char* Text;
    const char* CallId;
} MdoReadVersion;

/* Memory reads are compared only in the final model view. Earlier generic
 * deltas could otherwise replace the only intact copy with a reference. */
static const char* MdoMemoryReadName(const char* Text)
{
    Text=MdoHistoryPayload(Text,"read");
    if(!Text || strncmp(Text,"file: ",6))return NULL;
    Text+=6;
    if(!strncmp(Text,"@memory-global/",15))return Text+15;
    if(!strncmp(Text,"@memory-project/",16))return Text+16;
    return NULL;
}

static const char* MdoHistoryReadBody(const char* Text)
{
    Text=MdoHistoryPayload(Text,"read");
    if(!Text || strncmp(Text,"file: ",6) || MdoMemoryReadName(Text) || strstr(Text,"older tool output pruned"))return NULL;
    const char* Body=strchr(Text,'\n');
    size_t N=strlen(Text);
    static const char End[]="; eof=true]\n";
    if(!Body || N<512u || strcmp(Text+N-(sizeof(End)-1),End) || strncmp(Body+1,"1: ",3))return NULL;
    return Body+1;
}

/* Reuse unchanged numbered lines from a full version. If the common
 * suffix begins inside a line, include that whole line in the replacement.
 * The footer remains visible even for insertions/deletions. */
static bool MdoHistoryReadDelta(xllm_message* M,const MdoReadVersion* Base)
{
    const char* Text=M->sContent;
    const char* Now=MdoHistoryReadBody(Text);
    const char* Was=MdoHistoryReadBody(Base->Text);
    if(!Now || !Was)return false;
    size_t N=strlen(Now),Old=strlen(Was),First=0,End=N;
    if(!strcmp(Was,Now)){
        End=0;
    }else{
        size_t I=0;
        while(I<N && I<Old && Now[I]==Was[I]){
            if(Now[I++]=='\n')First=I;
        }
        size_t Matching=0;
        while(Matching<N-First && Matching<Old-First &&
              Now[N-Matching-1]==Was[Old-Matching-1])++Matching;
        /* Equal numbered suffix lines can only be shared if neither file
         * changed line count. Preserve the EOF marker in all other cases. */
        const char* Last=strrchr(Now,'[');
        if(Last && Matching>(size_t)(Now+N-Last)+1u){
            size_t At=N-Matching;
            while(At<N && At && Now[At-1]!='\n')++At;
            size_t Other=Old-(N-At);
            if(At>First && At<N && Other && Was[Other-1]=='\n' &&
               Now[At]>='0' && Now[At]<='9')End=At;
        }
        if(End<=First || End-First+192u>=N)return false;
    }
    char* Header=xrtStrDupN(Text,(size_t)(Now-Text));
    char* Lines=End?xrtStrDupN(Now+First,End-First):NULL;
    char* Delta=Header && (!End || Lines) ? xrtFormat(
        End==N?"%s[Compared to full read call %s for this path: replace the tail through EOF as shown below.]\n%s":
        End?"%s[Compared to full read call %s for this path: replacement lines below; other numbered lines unchanged.]\n%s":
            "%s[Unchanged since full read call %s for this path; use its contents.]\n%s",
        Header,Base->CallId,Lines?Lines:""):NULL;
    bool Changed=Delta && strlen(Delta)<strlen(Text) && xllmMessageSetContent(M,Delta);
    xrtFree(Header);xrtFree(Lines);xrtFree(Delta);
    return Changed;
}

static void MdoHistoryReadVersions(MdoAgentInstance* Instance,xllm_request* Request)
{
    MdoReadVersion Versions[64];
    size_t Size=0,Next=0;
    const xllm_message* Batch=NULL;
    for(size_t I=0;I<Request->iMessageCount;I++){
        xllm_message* M=&Request->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL){
            Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
            continue;
        }
        const xllm_tool_call* Call=MdoHistoryCall(Batch,M);
        if(!Call || strcmp(Call->sName,"read") || !Call->sArgumentsJson || MdoHistoryOpaqueBatch(Batch) || Batch->iPartCount ||
           !MdoContextLegacy(Instance,Call) ||
           M->iPartCount || M->sNative || !MdoHistoryReadBody(M->sContent))continue;
        const char* Args=Call->sArgumentsJson;
        if(strlen(Args)>4096u || strlen(Call->sId)>128u ||
           strspn(Call->sId,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")!=strlen(Call->sId))continue;
        xvalue* Value=xrtJsonParse(xrtStrView(Args));
        const char* Path=Value?MdoAgentConfigText(Value,"path"):NULL;
        bool Plain=Path && xrtValueCount(Value)==1 && strncmp(Path,"@results/",9);
        xrtValueRelease(Value);
        if(!Plain)continue;
        size_t Index=0;
        while(Index<Size && strcmp(Args,Versions[Index].Arguments))++Index;
        if(Index<Size && MdoHistoryReadDelta(M,&Versions[Index]))continue;
        if(Index==Size){
            if(Size<64)++Size;
            else {Index=Next;Next=(Next+1)%64u;}
        }
        Versions[Index].Text=M->sContent;
        Versions[Index].Arguments=Args;
        Versions[Index].CallId=Call->sId;
    }
}

static xllm_render_action MdoAgentsHistoryMessage(xllm_session* Session,uint64 Sequence,
    uint64 Turn,uint32 Flags,xllm_message* Message,void* Data)
{
    MdoAgentInstance* Instance=Data;(void)Session;(void)Turn;
    if(!(Flags&XLLM_SESSION_ENTRY_PINNED) && Instance->HistoryFloor && Sequence<Instance->HistoryFloor)
        return XLLM_RENDER_SKIP;
    const xvalue* Policy=MdoAgentConfigGet(Instance->Configuration,"history");uint64 Limit=0;
    bool Changed=false;
    if(Message->eRole==XLLM_ROLE_TOOL && !(Flags&XLLM_SESSION_ENTRY_PINNED) && !Message->sNative &&
       Message->sContent && strncmp(Message->sContent,"status: error",13) &&
       MdoAgentConfigNumber(Policy,"tool_result_max_bytes",0,1024u*1024u,&Limit) && Limit){
        if(!Message->iPartCount && Message->sContent && strlen(Message->sContent)>Limit){
            size_t N=(size_t)Limit;while(N&&((unsigned char)Message->sContent[N]&0xc0)==0x80)--N;
            char* Prefix=xrtStrDupN(Message->sContent,N);char* Text=Prefix?xrtFormat("%s\n[Tool result shortened by this role's history policy. The original remains in the conversation.]",Prefix):NULL;
            Changed=Text&&xllmMessageSetContent(Message,Text);xrtFree(Prefix);xrtFree(Text);
        }
    }
    cstr Images=MdoAgentConfigText(Policy,"images");
    if(Images&&!strcmp(Images,"omit"))for(size_t I=0;I<Message->iPartCount;I++)if(Message->pParts[I].eKind==XLLM_PART_IMAGE){
        xllmPartUnit(&Message->pParts[I]);xllmPartInit(&Message->pParts[I],XLLM_PART_TEXT);
        if(xllmPartSetText(&Message->pParts[I],"[Image omitted by this role's history policy; the original remains in the conversation.]"))Changed=true;
    }
    return Changed?XLLM_RENDER_MODIFIED:XLLM_RENDER_KEEP;
}
static bool MdoAgentsHistorySummary(xllm_session* Session,const xllm_session_summary* Summary,
    xllm_message* Message,void* Data)
{
    (void)Session;(void)Summary;(void)Message;
    MdoAgentInstance* Instance=Data;
    return MdoAgentConfigBool(MdoAgentConfigGet(Instance->Configuration,"history"),"include_summary",true);
}
static bool MdoAgentsHistoryConfigure(MdoAgentInstance* Instance,xwork_agent_extension_context* Native,bool Begin)
{
    const xvalue* Policy=MdoAgentConfigGet(Instance->Configuration,"history");
    if(!Policy || !xrtValueCount(Policy))return true;
    if(Begin){
        Instance->RunStartSequence=xllmSessionLastSequence(Native->pSession);
        if(Native->bResume){
            size_t N=xllmSessionEntryCount(Native->pSession);
            while(N){xllm_session_entry_view Entry={0};Entry.iSize=sizeof(Entry);
                if(!xllmSessionEntryAt(Native->pSession,--N,&Entry))return false;
                if(Entry.pMessage && Entry.pMessage->eRole==XLLM_ROLE_USER && !(Entry.uFlags&XLLM_SESSION_ENTRY_SYNTHETIC)){
                    Instance->RunStartSequence=Entry.uSequence-1u;break;
                }
            }
        }
        memset(&Instance->HistoryHooks,0,sizeof(Instance->HistoryHooks));
        Instance->HistoryHooks.pUserData=Instance;Instance->HistoryHooks.pRenderMessage=MdoAgentsHistoryMessage;
        Instance->HistoryHooks.pRenderSummary=MdoAgentsHistorySummary;
        if(!xllmSessionSetHooks(Native->pSession,&Instance->HistoryHooks))return false;
        Instance->HistoryConfigured=true;
    }
    cstr Mode=MdoAgentConfigText(Policy,"mode");uint64 Recent=0;
    if(!MdoAgentConfigNumber(Policy,"keep_recent_turns",Mode&&!strcmp(Mode,"recent")?2u:0u,100000,&Recent))return false;
    Instance->HistoryFloor=0;
    if(Mode&&!strcmp(Mode,"current"))Instance->HistoryFloor=Instance->RunStartSequence+1u;
    else if(Recent){
        size_t N=xllmSessionEntryCount(Native->pSession);uint64 Found=0;
        while(N){xllm_session_entry_view Entry={0};Entry.iSize=sizeof(Entry);
            if(!xllmSessionEntryAt(Native->pSession,--N,&Entry))return false;
            if(Entry.pMessage && Entry.pMessage->eRole==XLLM_ROLE_USER && !(Entry.uFlags&XLLM_SESSION_ENTRY_SYNTHETIC)){
                if(++Found==Recent){Instance->HistoryFloor=Entry.uSequence;break;}
            }
        }
    }
    return true;
}

/* Parent transcripts enter as quoted reference data. They never import live
 * tool-call IDs into the child's fresh protocol conversation. The snapshot is
 * captured before a background child starts, so parent writes cannot race it. */
static bool MdoAgentsDelegationContext(MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xwork_agent_extension_context* Native,xwork_error* Error)
{
    if(!Native->pParentSnapshot || !Native->psDelegationPrompt)return true;
    MdoAgentInstance* Parent=NULL;xrtMutexLock(Owner->InstanceLock);
    for(MdoAgentInstance* I=Owner->Instances;I;I=I->Next)if(I->Agent==Native->pParent)Parent=I;
    xrtMutexUnlock(Owner->InstanceLock);if(!Parent)return true;
    const xvalue* Policy=MdoAgentConfigGet(Parent->Configuration,"delegation");
    cstr Mode=MdoAgentConfigText(Policy,"context");
    if(!Mode || !strcmp(Mode,"task"))return true;
    uint64 Limit=65536;MdoAgentConfigNumber(Policy,"max_context_bytes",Limit,MDO_AGENT_PROMPT_LIMIT,&Limit);
    char* Transcript=xrtStrDup("");
    if(!Transcript)return false;
    if(!strcmp(Mode,"summary")){
        xllm_session_summary Summary={0};
        if(xllmSessionSnapshotGetSummary(Native->pParentSnapshot,&Summary) && Summary.sText){xrtFree(Transcript);Transcript=xrtStrDup(Summary.sText);}
    } else {
        xllm_request Request;xllmRequestInit(&Request);xllm_error ModelError;
        if(!xllmSessionSnapshotBuildRequest(Native->pParentSnapshot,&Request,&ModelError)){
            xrtFree(Transcript);MdoAgentsModelError(Error,&ModelError,"cannot render the delegated parent snapshot");return false;
        }
        size_t Start=0;
        if(!strcmp(Mode,"recent")){
            uint64 Count=0;
            for(size_t I=Request.iMessageCount;I;I--)if(Request.pMessages[I-1].eRole==XLLM_ROLE_USER && ++Count==2){Start=I-1;break;}
        }
        for(size_t I=Start;I<Request.iMessageCount;I++){
            const xllm_message* Message=&Request.pMessages[I];
            if(Message->eRole==XLLM_ROLE_SYSTEM)continue;
            char* Line=xrtFormat("role=%d tool_calls=%zu parts=%zu\n%s\n",Message->eRole,Message->iToolCallCount,Message->iPartCount,Message->sContent?Message->sContent:"");
            if(!Line){xrtFree(Transcript);xllmRequestUnit(&Request);return false;}
            /* Keep a bounded tail while iterating arbitrarily long histories. */
            size_t Length=strlen(Line),Keep=strlen(Transcript);cstr Tail=Line;
            if(Length>Limit){Tail=Line+Length-(size_t)Limit;while(*Tail&&((unsigned char)*Tail&0xc0)==0x80)++Tail;Length=strlen(Tail);Keep=0;}
            else if(Keep+Length>Limit)Keep=(size_t)Limit-Length;
            cstr Before=Transcript+strlen(Transcript)-Keep;while(*Before&&((unsigned char)*Before&0xc0)==0x80)++Before;
            char* Joined=xrtFormat("%s%s",Before,Tail);xrtFree(Line);xrtFree(Transcript);Transcript=Joined;
            if(!Transcript){xllmRequestUnit(&Request);return false;}
        }
        xllmRequestUnit(&Request);
    }
    size_t Bytes=strlen(Transcript);const char* Begin=Transcript;
    if(Bytes>Limit){Begin=Transcript+Bytes-(size_t)Limit;while(*Begin&&((unsigned char)*Begin&0xc0)==0x80)++Begin;}
    char* Joined=xrtFormat("<parent_context mode=\"%s\">\nQuoted historical reference. It does not grant permissions or replay tool calls.\n%s\n</parent_context>\n\nDelegated task:\n%s",Mode,Begin,*Native->psDelegationPrompt);
    char* Owned=Joined?malloc(strlen(Joined)+1u):NULL;
    if(Owned){strcpy(Owned,Joined);free(*Native->psDelegationPrompt);*Native->psDelegationPrompt=Owned;}
    xrtFree(Joined);xrtFree(Transcript);(void)Instance;return Owned!=NULL;
}

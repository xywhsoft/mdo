/* Only called after the native request is deep copied. Never alter the
 * ledger, authorization checks, tool execution or display receipts. */
#define MDO_CONTEXT_CACHE_SIZE 256u
typedef struct MdoContextSlot {
    char Key[65],Pair[65];
    xvalue* Fields;
    char* Merge;
} MdoContextSlot;
typedef struct MdoVerifiedArtifact {
    char Hash[65];
    xfileinfo Stat;
} MdoVerifiedArtifact;
struct MdoContextCache {
    MdoVerifiedArtifact* Verified;
    size_t Count,Next,Scanned;
    xvalue* Pinned;
    MdoContextSlot Slots[MDO_CONTEXT_CACHE_SIZE];
};
static void MdoContextCacheFree(MdoContextCache* C)
{
    if(!C)return;
    for(size_t I=0;I<C->Count;I++){
        xrtValueRelease(C->Slots[I].Fields);xrtFree(C->Slots[I].Merge);
    }
    xrtValueRelease(C->Pinned);xrtFree(C->Verified);xrtFree(C);
}

static bool MdoContextTrackPins(MdoAgentInstance* I)
{
    if(!I->Ledger)return true;
    MdoContextCache* C=I->ContextCache;
    size_t N=xllmSessionEntryCount(I->Ledger);
    if(N<C->Scanned)C->Scanned=0;
    for(;C->Scanned<N;C->Scanned++){
        xllm_session_entry_view E={0};E.iSize=sizeof(E);
        if(!xllmSessionEntryAt(I->Ledger,C->Scanned,&E))return false;
        if(!E.pMessage || !(E.uFlags&XLLM_SESSION_ENTRY_PINNED))continue;
        if(!C->Pinned)C->Pinned=xrtValueObject();
        if(!C->Pinned)return false;
        cstr Id=E.pMessage->sToolCallId;
        if(Id && !xrtValueObjectSetNew(C->Pinned,xrtStrView(Id),xrtValueBool(true)))return false;
        for(size_t J=0;J<E.pMessage->iToolCallCount;J++){
            Id=E.pMessage->pToolCalls[J].sId;
            if(Id && !xrtValueObjectSetNew(C->Pinned,xrtStrView(Id),xrtValueBool(true)))return false;
        }
    }
    return true;
}
static bool MdoContextPinned(MdoAgentInstance* I,cstr Id)
{
    return I && I->ContextCache && I->ContextCache->Pinned && MdoAgentConfigGet(I->ContextCache->Pinned,Id);
}
static const xvalue* MdoContextOverride(const xvalue* History,cstr Name)
{
    const xvalue* Overrides=MdoAgentConfigGet(History,"tool_context_overrides");
    const xvalue* Rule=MdoAgentConfigGet(Overrides,Name);
    if(!Rule && !strncmp(Name,"mcp__",5))Rule=MdoAgentConfigGet(Overrides,"mcp__*");
    return Rule;
}
static bool MdoContextLegacy(MdoAgentInstance* Instance,const xllm_tool_call* Call)
{
    if(!Instance)return true;
    const xvalue* History=MdoAgentConfigGet(Instance->Configuration,"history");
    return !MdoContextPinned(Instance,Call->sId) && !MdoContextOverride(History,Call->sName) &&
        !MdoAgentConfigGet(History,"tool_context");
}

#define MDO_SKILL_RECEIPT "{\"already_loaded\":true,\"message\":\"Reuse the previous Skill instructions for these arguments.\"}"

/* Hash the complete successful returned JSON, including name, version, raw
 * arguments, rendered instructions, resource list and source. A partial
 * result, validation report, search page or receipt cannot stand in for it. */
static bool MdoSkillAlreadyVisible(MdoAgentInstance* Instance,cstr Body)
{
    if(!Body || *Body!='{' || !strstr(Body,"\"instructions\":") || strlen(Body)>MDO_INLINE_TOOL_BYTES)return false;
    xerror* Saved=xrtTakeError();
    xvalue* Doc=xrtJsonParse(xrtStrView(Body));
    char Hash[65];xstrview Text;
    bool Seen=false;
    if(Doc && xrtValueGetString(MdoAgentConfigGet(Doc,"instructions"),&Text) &&
       xrtValueGetString(MdoAgentConfigGet(Doc,"arguments"),&Text) &&
       xrtValueGetString(MdoAgentConfigGet(Doc,"source"),&Text) && MdoExtensionHash(Body,Hash)){
        if(!Instance->VisibleSkills)Instance->VisibleSkills=xrtValueObject();
        if(Instance->VisibleSkills){
            Seen=xrtValueObjectHas(Instance->VisibleSkills,xrtStrView(Hash));
            if(!Seen)xrtValueObjectSetNew(Instance->VisibleSkills,xrtStrView(Hash),xrtValueBool(true));
        }
    }
    xrtValueRelease(Doc);
    xrtClearError();
    if(Saved)xrtSetErrorTake(Saved);
    return Seen;
}

/* Rebuild after history rendering, compaction and all request hooks. Only
 * the owned model view is shortened when replaying older duplicate results.
 * Never carry a digest across requests on the strength of a receipt alone. */
static void MdoContextSkills(MdoAgentInstance* Instance,xllm_request* Request)
{
    xrtValueRelease(Instance->VisibleSkills);Instance->VisibleSkills=NULL;
    const xllm_message* Batch=NULL;
    for(size_t I=0;I<Request->iMessageCount;I++){
        xllm_message* M=&Request->pMessages[I];
        if(M->eRole!=XLLM_ROLE_TOOL){
            Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
            continue;
        }
        if(!M->sContent || M->iPartCount || M->sNative)continue;
        cstr Body=MdoHistoryPayload(M->sContent,"skill");
        if(!Body || *Body!='{')continue;
        const xllm_tool_call* Call=MdoHistoryCall(Batch,M);
        if(!Call || strcmp(Call->sName,"skill") || !MdoSkillAlreadyVisible(Instance,Body))continue;
        if((Request->pbMessageBorrowed && Request->pbMessageBorrowed[I]) || MdoContextPinned(Instance,Call->sId))continue;
        xllmMessageSetContent(M,Body==M->sContent?MDO_SKILL_RECEIPT:"status: success\ntool: skill\n" MDO_SKILL_RECEIPT);
    }
}

typedef struct MdoMemoryReadStats {
    size_t Index, Topic, Reused, Rechecked, Changed, Partial;
} MdoMemoryReadStats;

/* Rebuild this bounded table from the actual request, never from the run
 * ledger or a previous request. The tool has already checked permissions
 * and read the file. Keep the durable results intact for compaction, forks,
 * history export and any request that no longer contains the earlier copy. */
static void MdoContextMemory(MdoAgentInstance* Instance,xllm_request* Q,MdoMemoryReadStats* Stats)
{
    struct { cstr Body; size_t PathBytes; } Seen[64];
    size_t Count=0,Next=0;
    const xllm_message* Batch=NULL;
    xerror* Saved=xrtTakeError();
    for(size_t I=0;I<Q->iMessageCount;I++){
        xllm_message* M=Q->pMessages+I;
        if(M->eRole!=XLLM_ROLE_TOOL){
            Batch=M->eRole==XLLM_ROLE_ASSISTANT?M:NULL;
            continue;
        }
        cstr Name=MdoMemoryReadName(M->sContent);
        if(!Name || M->iPartCount || M->sNative)continue;
        const xllm_tool_call* Call=MdoHistoryCall(Batch,M);
        if(!Call || strcmp(Call->sName,"read") || !Call->sArgumentsJson ||
           strlen(Call->sArgumentsJson)>4096u)continue;
        cstr Body=MdoHistoryPayload(M->sContent,"read");
        xvalue* Args=xrtJsonParse(xrtStrView(Call->sArgumentsJson));
        cstr Path=MdoAgentConfigText(Args,"path");
        size_t N=Path?strlen(Path):0;
        bool Match=N && !strncmp(Body+6,Path,N) && !strncmp(Body+6+N," (",2);
        bool Refresh=MdoAgentConfigBool(Args,"refresh",false);
        bool Range=MdoAgentConfigGet(Args,"offset") || MdoAgentConfigGet(Args,"start_line");
        xrtValueRelease(Args);
        if(!Match)continue;
        if(!strncmp(Name,"MEMORY.md (",11))++Stats->Index;else ++Stats->Topic;
        if(Refresh)++Stats->Rechecked;
        static const char End[]="; eof=true]\n";
        size_t Bytes=strlen(Body);
        cstr Content=strchr(Body,'\n');
        if(Range || !Content || strncmp(Content+1,"1: ",3) || Bytes<sizeof(End)-1 ||
           strcmp(Body+Bytes-(sizeof(End)-1),End) || strstr(Body,"older tool output pruned")){
            ++Stats->Partial;
            continue;
        }
        size_t K=0;
        while(K<Count && (Seen[K].PathBytes!=N || memcmp(Seen[K].Body+6,Body+6,N)))++K;
        if(K<Count){
            if(strcmp(Seen[K].Body,Body))++Stats->Changed;
            else if(!Refresh && !(Q->pbMessageBorrowed && Q->pbMessageBorrowed[I]) &&
                    MdoContextLegacy(Instance,Call)){
                cstr Receipt="[Memory unchanged. Reuse the visible copy above.]";
                if(Body!=M->sContent)Receipt="status: success\ntool: read\n[Memory unchanged. Reuse the visible copy above.]";
                if(xllmMessageSetContent(M,Receipt)){++Stats->Reused;continue;}
            }
        }else if(Count<64)++Count;
        else {K=Next;Next=(Next+1)%64u;}
        Seen[K].Body=Body;Seen[K].PathBytes=N;
    }
    xrtClearError();
    if(Saved)xrtSetErrorTake(Saved);
}

static void MdoContextMemoryPreview(xvalue* Preview,const MdoMemoryReadStats* S)
{
    if(!S->Index && !S->Topic)return;
    xvalue* Reads=xrtValueObject();
    if(Reads && xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("index"),xrtValueUInt(S->Index)) &&
       xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("topic"),xrtValueUInt(S->Topic)) &&
       xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("reused"),xrtValueUInt(S->Reused)) &&
       xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("rechecked"),xrtValueUInt(S->Rechecked)) &&
       xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("changed"),xrtValueUInt(S->Changed)) &&
       xrtValueObjectSetNew(Reads,XRT_STR_LITERAL("partial"),xrtValueUInt(S->Partial)))
        xrtValueObjectSet(Preview,XRT_STR_LITERAL("visible_memory_reads"),Reads);
    xrtValueRelease(Reads);
}

typedef struct MdoProjection {
    const mdo_tool_context_policy_v1* Policy;
    mdo_context_strategy Strategy;
    const xvalue* Settings[3];
    unsigned Keep,Threshold,Importance;
    bool Summary,Reference,Arguments;
    cstr Mode,Key,Revision,Body;
    char Identity[65];
    xvalue* Fields;
    xvalue* Json;
    xllm_message* Result;
    xllm_tool_call* Call;
    unsigned Age;
} MdoProjection;

static const xvalue* MdoProjectionOption(const MdoProjection* P,cstr Key)
{
    for(int I=2;I>=0;--I)if(MdoAgentConfigGet(P->Settings[I],Key))return P->Settings[I];
    return NULL;
}
static uint64 MdoProjectionNumber(const xvalue* Fields,cstr Key,uint64 Default,uint64 Max)
{
    uint64 N;
    return MdoAgentConfigNumber(Fields,Key,Default,Max,&N)?N:Default;
}
static void MdoProjectionApply(MdoProjection* P,const xvalue* Options)
{
    if(!Options)return;
    cstr Mode=MdoAgentConfigText(Options,"mode");
    if(Mode)P->Mode=Mode;
    cstr Strategy=MdoAgentConfigText(Options,"strategy");
    static const char* Names[]={"default","excerpt","structured","dedup","latest","delta","progress","custom"};
    if(Strategy)for(unsigned I=0;I<sizeof(Names)/sizeof(*Names);I++)
        if(!strcmp(Names[I],Strategy))P->Strategy=(mdo_context_strategy)I;
    P->Keep=(unsigned)MdoProjectionNumber(Options,"keep_recent",P->Keep,256);
    P->Threshold=(unsigned)MdoProjectionNumber(Options,"compact_after_tokens",P->Threshold,1000000);
    P->Importance=(unsigned)MdoProjectionNumber(Options,"importance",P->Importance,100);
    P->Summary=MdoAgentConfigBool(Options,"allow_summary",P->Summary);
    P->Reference=MdoAgentConfigBool(Options,"allow_reference",P->Reference);
    P->Arguments=MdoAgentConfigBool(Options,"allow_arguments",P->Arguments);
}

static MdoContextSlot* MdoContextLoad(MdoContextCache* C,MdoAgentOwner* Owner,cstr Key)
{
    for(size_t I=0;I<C->Count;I++)if(!strcmp(C->Slots[I].Key,Key))return &C->Slots[I];
    MdoContextSlot* S=&C->Slots[C->Next++%MDO_CONTEXT_CACHE_SIZE];
    if(C->Count<MDO_CONTEXT_CACHE_SIZE)++C->Count;
    xrtFree(S->Merge);xrtValueRelease(S->Fields);memset(S,0,sizeof(*S));
    char* Path=MdoToolHistoryPath(Owner->ProductProject,Owner->ProductSession,Key);
    char* Text=Path?MdoExtensionRead(Path,true,32768,NULL):NULL;
    xvalue* V=Text?xrtJsonParse(xrtStrView(Text)):NULL;
    cstr Id=MdoAgentConfigText(V,"identity");
    if(Id && !strcmp(Id,Key))S->Fields=V;
    else xrtValueRelease(V);
    memcpy(S->Key,Key,65);
    xrtFree(Text);xrtFree(Path);xrtClearError();
    return S;
}

static bool MdoProjectionInit(MdoProjection* P,MdoAgentOwner* Owner,MdoAgentInstance* Instance,
    xllm_tool_call* Call,xllm_message* M,unsigned Age)
{
    cstr Name=Call->sName,Source=NULL,Args=Call->sArgumentsJson;
    const xvalue* H=MdoAgentConfigGet(Instance->Configuration,"history");
    P->Settings[2]=MdoContextOverride(H,Name);
    P->Policy=MdoModuleToolPolicy(Owner->Modules,Name,&Source);
    P->Settings[0]=MdoModuleToolHistoryDefaults(Owner->Modules,Name);
    P->Strategy=P->Policy?P->Policy->Strategy:MdoContextBuiltin(Name);
    if(!P->Settings[2] && !P->Policy && !P->Settings[0] && P->Strategy==MDO_CONTEXT_DEFAULT &&
       strcmp(Name,"write") && strcmp(Name,"edit"))return false;
    P->Settings[1]=MdoAgentConfigGet(H,"tool_context");
    if(!P->Policy && !P->Settings[0] && !P->Settings[1] && !P->Settings[2] &&
       P->Strategy!=MDO_CONTEXT_DEDUP)return false;
    P->Mode="adaptive";P->Summary=true;P->Reference=true;
    P->Keep=P->Policy?P->Policy->KeepRecent:4;
    P->Importance=P->Policy?P->Policy->Importance:0;
    P->Threshold=P->Policy?P->Policy->CompactAfterTokens:0;
    P->Age=Age;P->Call=Call;P->Result=M;
    for(unsigned J=0;J<3;J++)MdoProjectionApply(P,P->Settings[J]);
    if(!strcmp(P->Mode,"full") || !Args || !Call->sId || !*Call->sId ||
       strspn(Call->sId,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")!=strlen(Call->sId) ||
       strlen(Call->sId)>128 || MdoContextPinned(Instance,Call->sId))return false;
    if(P->Keep<4)P->Keep=4;
    P->Body=MdoHistoryPayload(M->sContent,Name);
    if(!P->Body || P->Body==M->sContent || !*P->Body || strstr(P->Body,"@results/") ||
       strstr(P->Body,"[... older tool output pruned") || strstr(P->Body,"[older tool excerpts;") ||
       strstr(P->Body,"[Tool result shortened by this role"))return false;
    if(P->Policy){
        if(!MdoToolHistoryKey(Source,Name,Call->sId,Args,P->Body,P->Identity))return false;
        MdoContextSlot* Slot=MdoContextLoad(Instance->ContextCache,Owner,P->Identity);
        if(!Slot->Fields)return false;
        P->Fields=xrtValueRetain(Slot->Fields);
        uint64 Retention=MdoProjectionNumber(P->Fields,"retention",0,2);
        if(Retention==MDO_CONTEXT_PIN)return false;
        if(Retention==MDO_CONTEXT_NO_ARTIFACT)P->Reference=false;
        if(!MdoProjectionOption(P,"importance"))P->Importance=(unsigned)MdoProjectionNumber(P->Fields,"importance",P->Importance,100);
        P->Key=MdoAgentConfigText(P->Fields,"key");
        P->Revision=MdoAgentConfigText(P->Fields,"revision");
    }
    if(P->Importance==100)return false;
    if(P->Strategy==MDO_CONTEXT_DEFAULT && !P->Policy && !P->Arguments && strcmp(P->Mode,"reference"))return false;
    cstr Resource=MdoAgentConfigText(MdoProjectionOption(P,"resource_field"),"resource_field");
    cstr Revision=MdoAgentConfigText(MdoProjectionOption(P,"revision_field"),"revision_field");
    if((Resource || Revision || P->Strategy==MDO_CONTEXT_STRUCTURED ||
        (*P->Body=='{' && !strncmp(Name,"mcp__",5))) && strlen(P->Body)<=65536){
        P->Json=xrtJsonParse(xrtStrView(P->Body));
        if(!P->Json){xrtClearError();return false;}
        if(Resource)P->Key=MdoAgentConfigText(P->Json,Resource);
        if(Revision)P->Revision=MdoAgentConfigText(P->Json,Revision);
        if(MdoAgentConfigBool(P->Json,"isError",false) || !MdoAgentConfigBool(P->Json,"ok",true) ||
           !MdoAgentConfigBool(P->Json,"success",true) || MdoAgentConfigGet(P->Json,"error"))return false;
    }
    return true;
}

/* Use xwork's existing read-only artifact namespace and portable filename
 * grammar. Never materialize an unscoped reference or execute a tool again. */
static char* MdoContextReference(MdoAgentOwner* Owner,MdoContextCache* Cache,cstr Text)
{
    char Hash[65];
    if(!Owner->ProductProject[0] || !Owner->ProductSession[0] || !Text ||
       strlen(Text)>1024*1024 || !MdoExtensionHash(Text,Hash))return NULL;
    char Relative[144];
    snprintf(Relative,sizeof(Relative),"run-18446744073709551615/00000000000000000001-history-%s.txt",Hash);
    char* Path=xrtFormat("sessions/%s/%s/artifacts/%s",Owner->ProductProject,Owner->ProductSession,Relative);
    if(!Path)return NULL;
    if(!Cache->Verified)Cache->Verified=xrtCalloc(MDO_CONTEXT_CACHE_SIZE,sizeof(MdoVerifiedArtifact));
    unsigned Slot=((unsigned)Hash[0]*31u+(unsigned)Hash[1]*17u+(unsigned)Hash[2])%MDO_CONTEXT_CACHE_SIZE;
    MdoVerifiedArtifact* Known=Cache->Verified?&Cache->Verified[Slot]:NULL;
    xfileinfo Info={0};bool Exists=false,Ok=false;
    unsigned Required=XFILE_INFO_IDENTITY|XFILE_INFO_SIZE|XFILE_INFO_MODIFY_TIME|XFILE_INFO_CHANGE_TIME;
    if(MdoHomeExternalStat(Path,&Exists,&Info)){
        if(!Exists){
            Ok=MdoHomeAtomicWrite(Path,Text,strlen(Text),false);
            if(Ok && !MdoHomeExternalStat(Path,&Exists,&Info))Exists=false;
        }else if(Info.Type==XFILE_TYPE_FILE && Info.Size==strlen(Text)){
            if(Known && !strcmp(Known->Hash,Hash) && (Info.Available&Required)==Required &&
               Info.Device==Known->Stat.Device && Info.Identity==Known->Stat.Identity &&
               Info.Modified==Known->Stat.Modified && Info.Changed==Known->Stat.Changed)Ok=true;
            else{
                char* Check=MdoExtensionRead(Path,true,strlen(Text),NULL);
                Ok=Check && !strcmp(Check,Text);
                xrtFree(Check);
            }
        }
        if(Known && Ok && Exists && (Info.Available&Required)==Required){
            Known->Stat=Info;memcpy(Known->Hash,Hash,sizeof(Known->Hash));
        }
    }
    xrtFree(Path);
    if(!Ok){xrtClearError();return NULL;}
    return xrtFormat("@results/%s",Relative);
}

static char* MdoProjectionStructured(const MdoProjection* P)
{
    const xvalue* Fields=MdoAgentConfigGet(MdoProjectionOption(P,"fields"),"fields");
    if(!P->Json || !xrtValueCount(Fields))return NULL;
    xvalue* Selected=xrtValueObject();
    if(!Selected)return NULL;
    bool Ok=true;
    for(size_t I=0;I<xrtValueCount(Fields);I++){
        xstrview Key;
        if(!xrtValueGetString(xrtValueArrayGet(Fields,I),&Key)){Ok=false;break;}
        const xvalue* V=xrtValueObjectGet(P->Json,Key);
        if(V && !xrtValueObjectSet(Selected,Key,V)){Ok=false;break;}
    }
    char* Text=Ok && xrtValueCount(Selected)?xrtJsonStringify(Selected,false,NULL):NULL;
    xrtValueRelease(Selected);
    return Text;
}

static bool MdoProjectionSame(const MdoProjection* P,const MdoProjection* New)
{
    if(strcmp(P->Call->sName,New->Call->sName))return false;
    if(P->Key || New->Key)return P->Key && *P->Key && New->Key && !strcmp(P->Key,New->Key);
    return !strcmp(P->Call->sArgumentsJson,New->Call->sArgumentsJson);
}

/* An older snapshot can be reconstructed from a still-visible, complete
 * baseline. UTF-8 boundaries are counted in bytes. */
static char* MdoProjectionDelta(const MdoProjection* P,const MdoProjection* New)
{
    cstr A=P->Body,B=New->Body;
    size_t N=strlen(A),M=strlen(B),Head=0,Tail=0;
    while(Head<N && Head<M && A[Head]==B[Head])++Head;
    while(Head && ((unsigned char)A[Head]&0xc0)==0x80)--Head;
    while(Tail<N-Head && Tail<M-Head && A[N-1-Tail]==B[M-1-Tail])++Tail;
    while(Tail && ((unsigned char)A[N-Tail]&0xc0)==0x80)--Tail;
    if(Head+Tail<256 || N-Head-Tail>4096)return NULL;
    return xrtFormat("Earlier version of %s: retain first %u and last %u bytes of its payload; middle (%u bytes):\n%.*s",
        New->Call->sId,(unsigned)Head,(unsigned)Tail,(unsigned)(N-Head-Tail),(int)(N-Head-Tail),A+Head);
}

static char* MdoProjectionPair(MdoAgentOwner* Owner,MdoContextCache* C,MdoProjection* P,MdoProjection* New)
{
    if(!New)return NULL;
    if(P->Policy && (P->Policy->Compare || P->Policy->Merge) && P->Key && New->Fields){
        MdoContextSlot* Slot=MdoContextLoad(C,Owner,P->Identity);
        if(strcmp(Slot->Pair,New->Identity)){
            xrtFree(Slot->Merge);
            Slot->Merge=MdoToolHistoryMerge(P->Policy,P->Call->sId,P->Fields,New->Call->sId,New->Fields);
            memcpy(Slot->Pair,New->Identity,65);
        }
        return Slot->Merge?xrtStrDup(Slot->Merge):NULL;
    }
    if(P->Strategy!=MDO_CONTEXT_DELTA && P->Strategy!=MDO_CONTEXT_DEDUP &&
       P->Strategy!=MDO_CONTEXT_LATEST && P->Strategy!=MDO_CONTEXT_PROGRESS)return NULL;
    if(!strcmp(P->Body,New->Body))
        return xrtFormat("Same result as tool call %s",New->Call->sId);
    if(P->Strategy==MDO_CONTEXT_DELTA)return MdoProjectionDelta(P,New);
    if((P->Strategy==MDO_CONTEXT_LATEST || P->Strategy==MDO_CONTEXT_PROGRESS) && P->Key && P->Summary)
        return xrtFormat("Earlier %s%s%s; latest snapshot in call %s",
            P->Strategy==MDO_CONTEXT_PROGRESS?"progress":"state",
            P->Revision?" revision ":"",P->Revision?P->Revision:"",New->Call->sId);
    return NULL;
}

static const xllm_tool* MdoContextTool(const xllm_request* Q,cstr Name)
{
    for(size_t I=0;I<Q->iToolCount;I++)if(!strcmp(Q->pTools[I].sName,Name))return &Q->pTools[I];
    return NULL;
}

/* Never synthesize tool calls. Restrict argument views to opt-in, plain
 * chat-completions string fields with the same keys, no opaque constraints. */
static bool MdoContextArguments(const xllm_tool* Tool,cstr Original,cstr Short)
{
    if(!Tool || !Tool->sParametersJson || !Short || !Original || strlen(Short)+240>=strlen(Original))return false;
    xvalue* Schema=xrtJsonParse(xrtStrView(Tool->sParametersJson));
    xvalue* A=xrtJsonParse(xrtStrView(Original)),*B=xrtJsonParse(xrtStrView(Short));
    const xvalue* Props=MdoAgentConfigGet(Schema,"properties");
    char Reason[256];
    bool Ok=Schema && A && B && Props && xrtValueType(A)==XVALUE_OBJECT && xrtValueType(B)==XVALUE_OBJECT &&
        xrtValueCount(A)==xrtValueCount(B) && MdoAgentConfigKeys(Schema,"|type||properties||required||additionalProperties||description||title||$schema|") &&
        SdkSchemaCheck(B,Schema,0,"args",Reason);
    for(size_t I=0;Ok && I<xrtValueCount(B);I++){
        xstrview Key={0};const xvalue* Value=xrtValueObjectAt(B,I,&Key);
        const xvalue* Old=xrtValueObjectGet(A,Key),*Rule=xrtValueObjectGet(Props,Key);
        cstr Type=MdoAgentConfigText(Rule,"type");
        char* Left=Old?xrtJsonStringify(Old,false,NULL):NULL,*Right=xrtJsonStringify(Value,false,NULL);
        Ok=Left && Right && (!strcmp(Left,Right) || (Type && !strcmp(Type,"string") &&
            MdoAgentConfigKeys(Rule,"|type||description||title|") && xrtValueType(Old)==XVALUE_STRING && strlen(Right)<strlen(Left)));
        xrtFree(Left);xrtFree(Right);
    }
    xrtValueRelease(Schema);xrtValueRelease(A);xrtValueRelease(B);
    return Ok;
}

static char* MdoProjectionArgumentFields(const MdoProjection* P)
{
    const xvalue* Fields=MdoAgentConfigGet(MdoProjectionOption(P,"argument_fields"),"argument_fields");
    if(!xrtValueCount(Fields) || strlen(P->Call->sArgumentsJson)>1024*1024)return NULL;
    xvalue* Args=xrtJsonParse(xrtStrView(P->Call->sArgumentsJson));
    bool Changed=false;
    for(size_t I=0;Args && I<xrtValueCount(Fields);I++){
        xstrview Key;
        if(!xrtValueGetString(xrtValueArrayGet(Fields,I),&Key))continue;
        cstr Value=MdoAgentConfigText(Args,Key.Data);
        if(Value && strlen(Value)>512){
            char Mark[96];
            snprintf(Mark,sizeof(Mark),"[omitted %u bytes; see original arguments in tool result]",(unsigned)strlen(Value));
            if(!MdoAgentConfigSetText(Args,Key.Data,Mark)){Changed=false;break;}
            Changed=true;
        }
    }
    char* Short=Changed?xrtJsonStringify(Args,false,NULL):NULL;
    xrtValueRelease(Args);
    if(Short && strlen(Short)>4096){xrtFree(Short);return NULL;}
    return Short;
}

static void MdoProjectionRender(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xllm_request* Q,
    MdoProjection* P,MdoProjection* New,mdo_context_level Level,bool CanRead)
{
    if(P->Reference && !CanRead)return;
    bool CanReference=P->Reference && CanRead;
    cstr Summary=P->Summary?MdoAgentConfigText(P->Fields,"summary"):NULL;
    cstr Compact=MdoAgentConfigText(P->Fields,"compact");
    char* Alternative=MdoProjectionPair(Owner,Instance->ContextCache,P,New);
    if(!Alternative && !Compact && P->Strategy==MDO_CONTEXT_STRUCTURED)Alternative=MdoProjectionStructured(P);
    if(Alternative)Compact=Alternative;
    if(!Compact && P->Strategy==MDO_CONTEXT_EXCERPT){
        char Extract[448]={0};MdoHistoryExtract(P->Body,Extract,sizeof(Extract));
        if(Extract[0])Compact=Alternative=xrtStrDup(Extract);
    }
    cstr Candidate=Level>=MDO_CONTEXT_SUMMARY && Summary?Summary:Compact;
    if(!Candidate)Candidate=Summary;
    if(Level==MDO_CONTEXT_REFERENCE && CanReference)
        Candidate=Summary && strlen(Summary)<=256?Summary:"Earlier tool result";
    if(Candidate && strlen(Candidate)+64>=strlen(P->Body))Candidate=NULL;
    cstr Args=NULL;
    char* Derived=NULL;
    if(P->Arguments && CanReference && Instance->Model.Protocol==MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS){
        Args=MdoAgentConfigText(P->Fields,"arguments");
        if(!Args)Args=Derived=MdoProjectionArgumentFields(P);
    }
    xllm_message Staged;xllmMessageInit(&Staged,XLLM_ROLE_ASSISTANT);
    char *ArgPath=NULL,*BodyPath=NULL;
    if(Args && MdoContextArguments(MdoContextTool(Q,P->Call->sName),P->Call->sArgumentsJson,Args) &&
       xllmMessageAddToolCall(&Staged,P->Call->sId,P->Call->sName,Args))
        ArgPath=MdoContextReference(Owner,Instance->ContextCache,P->Call->sArgumentsJson);
    if(Candidate && CanReference && strlen(Candidate)+180<strlen(P->Body)){
        BodyPath=MdoContextReference(Owner,Instance->ContextCache,P->Body);
        if(!BodyPath)Candidate=NULL;
    }
    if(CanReference && !BodyPath)Candidate=NULL;
    if(Level==MDO_CONTEXT_REFERENCE && !BodyPath)Candidate=NULL;
    if(Candidate || ArgPath){
        char* Text=xrtFormat("%.*s%s%s%s%s%s%s",(int)(P->Body-P->Result->sContent),P->Result->sContent,
            Candidate?"[historical view]\n":"",Candidate?Candidate:P->Body,
            BodyPath?"\nFull result: read ":"",BodyPath?BodyPath:"",
            ArgPath?"\nOriginal arguments: read ":"",ArgPath?ArgPath:"");
        if(Text && xllmEstimateTextTokens(Text)+(ArgPath?xllmEstimateTextTokens(Args):0) <
           xllmEstimateTextTokens(P->Result->sContent)+(ArgPath?xllmEstimateTextTokens(P->Call->sArgumentsJson):0) &&
           xllmMessageSetContent(P->Result,Text) && ArgPath){
            char* Old=P->Call->sArgumentsJson;
            P->Call->sArgumentsJson=Staged.pToolCalls[0].sArgumentsJson;
            Staged.pToolCalls[0].sArgumentsJson=Old;
        }
        xrtFree(Text);
    }
    xrtFree(Derived);xrtFree(Alternative);xrtFree(ArgPath);xrtFree(BodyPath);xllmMessageUnit(&Staged);
}

static void MdoContextPrepare(MdoAgentOwner* Owner,MdoAgentInstance* Instance,xllm_request* Q,uint64 Budget)
{
    if(!Instance->ContextCache)Instance->ContextCache=xrtCalloc(1,sizeof(MdoContextCache));
    if(!Instance->ContextCache || !MdoContextTrackPins(Instance))return;
    if(Budget)MdoHistoryWorkingSet(Instance,Q,Budget);
    /* Preserve the existing lossless read delta when no SDK policy overrides it. */
    MdoHistoryReadVersions(Instance,Q);
    /* Bounded reverse walk: keep complete parallel batches, compare only
     * against a full and newer record, never build chains of omissions. */
    if(Q->iMessageCount<2)return;
    MdoProjection* Items=xrtCalloc(MDO_CONTEXT_CACHE_SIZE,sizeof(*Items));
    if(!Items)return;
    size_t Count=0,End=Q->iMessageCount;
    unsigned Age=0;
    uint64 Pressure=0,Block=Budget/12;
    if(Block<2048)Block=2048;
    if(Block>32768)Block=32768;
    bool CanRead=MdoContextTool(Q,"read")!=NULL;
    while(End && Count<MDO_CONTEXT_CACHE_SIZE){
        size_t Start=End;
        while(Start && Q->pMessages[Start-1].eRole==XLLM_ROLE_TOOL)--Start;
        if(!Start)break;
        xllm_message* Batch=&Q->pMessages[Start-1];
        if(Batch->eRole==XLLM_ROLE_ASSISTANT){
            ++Age;
            if(!MdoHistoryOpaqueBatch(Batch) && !Batch->iPartCount && Batch->iToolCallCount==End-Start &&
                !(Q->pbMessageBorrowed && Q->pbMessageBorrowed[Start-1])){
                for(size_t J=Start;J<End && Count<MDO_CONTEXT_CACHE_SIZE;J++){
                    xllm_message* M=&Q->pMessages[J];
                    if((Q->pbMessageBorrowed && Q->pbMessageBorrowed[J]) || M->sNative || M->iPartCount || !M->sContent)continue;
                    xllm_tool_call* Call=(xllm_tool_call*)MdoHistoryCall(Batch,M);
                    if(!Call)continue;
                    if(!strcmp(Call->sName,"read") && MdoMemoryReadName(M->sContent) &&
                       MdoContextLegacy(Instance,Call))continue;
                    MdoProjection* P=Items+Count;
                    if(!MdoProjectionInit(P,Owner,Instance,Call,M,Age)){
                        xrtValueRelease(P->Json);xrtValueRelease(P->Fields);memset(P,0,sizeof(*P));continue;
                    }
                    /* A provider signature may cover the original function arguments. */
                    if(Batch->sReasoningContent || Batch->sNative)P->Arguments=false;
                    Count++;
                    if(Age>P->Keep)Pressure+=xllmEstimateMessageTokens(M)+xllmEstimateTextTokens(Call->sArgumentsJson);
                }
            }
        }
        End=Start-1;
    }
    uint64 Stable=(Pressure/Block)*Block;
    for(size_t I=Count;I;I--){
        MdoProjection* P=Items+I-1;
        if(P->Age<=P->Keep)continue;
        uint64 Tokens=xllmEstimateMessageTokens(P->Result)+xllmEstimateTextTokens(P->Call->sArgumentsJson);
        uint64 Boundary=P->Threshold?P->Threshold:Block*(2u+P->Importance/25u);
        uint64 Load=P->Threshold?Pressure:Stable;
        mdo_context_level Level=MDO_CONTEXT_FULL;
        if(!strcmp(P->Mode,"compact"))Level=MDO_CONTEXT_COMPACT;
        else if(!strcmp(P->Mode,"summary"))Level=MDO_CONTEXT_SUMMARY;
        else if(!strcmp(P->Mode,"reference"))Level=MDO_CONTEXT_REFERENCE;
        else if(Load>=Boundary){
            Level=MDO_CONTEXT_COMPACT;
            if(P->Summary && Load>=Boundary+Block)Level=MDO_CONTEXT_SUMMARY;
            if(P->Reference && CanRead && Load>=Boundary+4*Block)Level=MDO_CONTEXT_REFERENCE;
        }
        Stable=Stable>Tokens?Stable-Tokens:0;Pressure=Pressure>Tokens?Pressure-Tokens:0;
        if(Level==MDO_CONTEXT_FULL)continue;
        MdoProjection* New=NULL;
        bool NeedsBaseline=P->Strategy==MDO_CONTEXT_LATEST || P->Strategy==MDO_CONTEXT_PROGRESS ||
            P->Strategy==MDO_CONTEXT_DEDUP || P->Strategy==MDO_CONTEXT_DELTA;
        if(NeedsBaseline || (P->Policy && (P->Policy->Compare || P->Policy->Merge))){
            for(size_t J=0;J<I-1;J++){
                MdoProjection* N=Items+J;
                if(N->Age<P->Age && (NeedsBaseline || N->Age<=N->Keep) && MdoProjectionSame(P,N)){
                    New=N;
                    /* Even when all snapshots are old, keep one complete
                     * baseline. Parallel siblings never supersede each other. */
                    N->Keep=N->Age>N->Keep?N->Age:N->Keep;
                    break;
                }
            }
        }
        MdoProjectionRender(Owner,Instance,Q,P,New,Level,CanRead);
    }
    for(size_t I=0;I<Count;I++){xrtValueRelease(Items[I].Json);xrtValueRelease(Items[I].Fields);}
    xrtFree(Items);
}

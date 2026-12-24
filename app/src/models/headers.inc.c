/* Header values live only through the synchronous call. xllm copies the
 * borrowed fields before dispatch. Do not mutate a cached client or request. */
typedef struct MdoModelHeaderSet {
    xllm_header Fields[2u*MDO_HEADER_LIMIT+8u];
    char* Owned[2u*MDO_HEADER_LIMIT+8u];
    size_t Count;
} MdoModelHeaderSet;

typedef struct MdoHeaderContext {
    cstr Provider, Model, Protocol, Key, Request, Session;
    bool Discovery;
} MdoHeaderContext;

static void MdoHeadersRelease(MdoModelHeaderSet* Set)
{
    for (size_t i=0; i<Set->Count; ++i) MdoSecretRelease(&Set->Owned[i]);
}

bool MdoModelRequestId(char Id[33])
{
    uint8 Random[16];
    if (!xrtSecureRandom(Random,sizeof(Random))) return false;
    for (size_t i=0; i<16; ++i) snprintf(Id+2*i,3,"%02x",Random[i]);
    return true;
}

static bool MdoHeadersSession(const MdoModelClientOptions* Options, cstr Provider,
    cstr Request, char Out[33])
{
    xsha256 H;
    uint8 D[32];
    const char* Parts[]={"mdo.model.session.v1",Provider,Options->ProjectId,
        Options->SessionId && *Options->SessionId ? Options->SessionId : Request};
    xrtSha256Init(&H);
    for (size_t i=0; i<4; ++i) {
        cstr S=Parts[i] ? Parts[i] : "";
        if (!xrtSha256Update(&H,S,strlen(S)+1u)) return false;
    }
    if (!xrtSha256Update(&H,&Options->ChildAgent,sizeof(Options->ChildAgent)) ||
        !xrtSha256Final(&H,D)) return false;
    for (size_t i=0; i<16; ++i) snprintf(Out+2*i,3,"%02x",D[i]);
    return true;
}

static char* MdoHeadersExpand(cstr Template, const MdoHeaderContext* C)
{
#if defined(__ANDROID__) || defined(ANDROID)
    cstr Platform="android";
#elif defined(_WIN32)
    cstr Platform="windows";
#elif defined(__APPLE__)
    cstr Platform="macos";
#else
    cstr Platform="linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    cstr Arch="arm64";
#elif defined(__x86_64__) || defined(_M_X64) || defined(_WIN64)
    cstr Arch="x64";
#else
    cstr Arch="other";
#endif
    const char* Values[]={"mdo",MDO_VERSION_TEXT,"mdo/" MDO_VERSION_TEXT,Platform,Arch,
        C->Session,C->Request,C->Model,C->Provider,C->Protocol,C->Key};
    char Buffer[MDO_HEADER_BYTES+1u];
    size_t N=0;
    char* Result=NULL;
    for (cstr P=Template; P && *P; ) {
        cstr Start=strstr(P,"${");
        size_t Count=Start ? (size_t)(Start-P) : strlen(P);
        if (Count>MDO_HEADER_BYTES-N) goto done;
        memcpy(Buffer+N,P,Count); N+=Count;
        if (!Start) break;
        cstr End=strchr(Start+2,'}');
        if (!End) goto done;
        size_t Index=MdoHeaderVariable(Start+2,End);
        if (Index>=MDO_HEADER_VARIABLES || !Values[Index] || !*Values[Index]) goto done;
        Count=strlen(Values[Index]);
        if (Count>MDO_HEADER_BYTES-N) goto done;
        memcpy(Buffer+N,Values[Index],Count); N+=Count;
        P=End+1;
    }
    Buffer[N]=0;
    if (MdoHeaderSafe(Buffer)) Result=xrtStrDup(Buffer);
done:
    xrtSecureZero(Buffer,sizeof(Buffer));
    return Result;
}

static bool MdoHeadersMatches(const xvalue* Rule, const MdoHeaderContext* C)
{
    cstr P=MdoHeaderText(Rule,"protocol"), S=MdoHeaderText(Rule,"scope");
    return (!P || !strcmp(P,C->Protocol)) &&
        (!S || !strcmp(S,"all") || !strcmp(S,C->Discovery?"discovery":"inference"));
}

static const xvalue* MdoHeadersFind(const xvalue* Rows, cstr Name, const MdoHeaderContext* C)
{
    for (size_t i=0; i<xrtValueCount(Rows); ++i) {
        const xvalue* Rule=xrtValueArrayGet(Rows,i);
        if (MdoHeaderSame(Name,MdoHeaderText(Rule,"name")) && MdoHeadersMatches(Rule,C)) return Rule;
    }
    return NULL;
}

static bool MdoHeadersEnabled(const xvalue* Rule)
{
    bool Enabled=true;
    const xvalue* Flag=xrtValueObjectGet(Rule,XRT_STR_LITERAL("enabled"));
    return !Flag || (xrtValueGetBool(Flag,&Enabled) && Enabled);
}

static char* MdoHeadersUA(const xvalue* Provider, const xvalue* Model, const MdoHeaderContext* C)
{
    const xvalue* Rule=MdoHeadersFind(Model,"User-Agent",C);
    if (!Rule) Rule=MdoHeadersFind(xrtValueObjectGet(Provider,XRT_STR_LITERAL("headers")),"User-Agent",C);
    return Rule && MdoHeadersEnabled(Rule) ? MdoHeadersExpand(MdoHeaderText(Rule,"value"),C) :
        xrtStrDup("mdo/" MDO_VERSION_TEXT);
}

static bool MdoHeadersPut(MdoModelHeaderSet* Set,cstr Name,char* Value)
{
    for (size_t i=0; i<Set->Count; ++i)
        if (MdoHeaderSame(Set->Fields[i].sName,Name)) { MdoSecretRelease(&Value); return false; }
    if (!MdoHeaderSafe(Value) || Set->Count>=sizeof(Set->Fields)/sizeof(Set->Fields[0])) {
        MdoSecretRelease(&Value); return false;
    }
    size_t i=Set->Count++;
    Set->Fields[i].sName=Name;
    Set->Fields[i].sValue=Set->Owned[i]=Value;
    return true;
}

/* A stale saved key must not block an anonymous route or an unrelated
 * header using its own secret. Only resolve the effective authentication. */
static bool MdoHeadersUsesKey(const xvalue* Provider,const xvalue* Model,const MdoHeaderContext* C)
{
    const xvalue* Rules=xrtValueObjectGet(Provider,XRT_STR_LITERAL("headers"));
    const xvalue* Layers[]={Model,Rules};
    for (size_t l=0;l<2;++l) for (size_t i=0;i<xrtValueCount(Layers[l]);++i) {
        const xvalue* Row=xrtValueArrayGet(Layers[l],i);
        cstr Value=MdoHeaderText(Row,"value");
        if (Value && strstr(Value,"${credential.api_key}") && MdoHeadersMatches(Row,C) &&
            MdoHeadersEnabled(Row) && !(l && MdoHeadersFind(Model,MdoHeaderText(Row,"name"),C))) return true;
    }
    cstr Auth=MdoHeaderText(Provider,"auth_mode"), Field=MdoHeaderText(Provider,"auth_header");
    if (!Auth) Auth="auto";
    if (!strcmp(Auth,"custom") || !strcmp(Auth,"none")) return false;
    bool Raw=!strcmp(Auth,"api-key") || (!strcmp(Auth,"auto") && !strcmp(C->Protocol,"anthropic-messages"));
    cstr Name=Raw ? (Field?Field:"x-api-key") : "Authorization";
    return !MdoHeadersFind(Model,Name,C) && !MdoHeadersFind(Rules,Name,C);
}

bool MdoModelDiscoveryUsesKey(const xvalue* Provider,cstr Protocol)
{
    MdoHeaderContext C={.Protocol=Protocol,.Discovery=true};
    return MdoHeadersUsesKey(Provider,NULL,&C);
}

static bool MdoHeadersBuild(MdoModelHeaderSet* Set, const xvalue* Provider, const xvalue* Model,
    const MdoHeaderContext* C)
{
    const xvalue* Rules=xrtValueObjectGet(Provider,XRT_STR_LITERAL("headers"));
    cstr Auth=MdoHeaderText(Provider,"auth_mode"), Field=MdoHeaderText(Provider,"auth_header");
    bool Anthropic=!strcmp(C->Protocol,"anthropic-messages");
    if (!Auth) Auth="auto";
    if (C->Discovery && !MdoHeadersPut(Set,"User-Agent",MdoHeadersUA(Provider,NULL,C))) return false;
    /* Resolve only winning rules. Disabled model rows mask inherited fields
     * without touching their secrets. User-Agent is supplied by the pool. */
    const xvalue* Layers[]={Model,Rules};
    for (size_t l=0; l<2; ++l) {
        for (size_t i=0; i<xrtValueCount(Layers[l]); ++i) {
            const xvalue* Row=xrtValueArrayGet(Layers[l],i);
            cstr Name=MdoHeaderText(Row,"name");
            if (!MdoHeadersMatches(Row,C) || MdoHeaderSame(Name,"User-Agent") ||
                !MdoHeadersEnabled(Row) || (l && MdoHeadersFind(Model,Name,C))) continue;
            cstr Ref=MdoHeaderText(Row,"secret_ref");
            char* Value=NULL;
            if (Ref) {
                if (!MdoSecretResolve(xrtStrView(Ref),MDO_HEADER_BYTES,&Value)) return false;
            } else Value=MdoHeadersExpand(MdoHeaderText(Row,"value"),C);
            if (!MdoHeadersPut(Set,Name,Value)) return false;
        }
    }
    if (Anthropic && !MdoHeadersFind(Model,"anthropic-version",C) && !MdoHeadersFind(Rules,"anthropic-version",C) &&
        !MdoHeadersPut(Set,"anthropic-version",xrtStrDup("2023-06-01"))) return false;
    if (!strcmp(Auth,"custom") || !strcmp(Auth,"none")) return true;
    bool Automatic=!strcmp(Auth,"auto");
    bool Raw=!strcmp(Auth,"api-key") || (Automatic && Anthropic);
    cstr Name=Raw ? (Field ? Field : "x-api-key") : "Authorization";
    if (MdoHeadersFind(Model,Name,C) || MdoHeadersFind(Rules,Name,C)) return true;
    if (!C->Key || !*C->Key) return Automatic;
    return MdoHeadersPut(Set,Name,MdoHeadersExpand(Raw?"${credential.api_key}":"Bearer ${credential.api_key}",C));
}

bool MdoModelDiscoveryHeaders(xhttprequest* Request,const xvalue* Provider,cstr Protocol,cstr Key)
{
    MdoModelHeaderSet Set={0};
    char Id[33];
    MdoHeaderContext C={MdoHeaderText(Provider,"id"),NULL,Protocol,Key,Id,Id,true};
    bool Ok=MdoModelRequestId(Id) && MdoHeadersBuild(&Set,Provider,NULL,&C);
    for (size_t i=0; Ok && i<Set.Count; ++i)
        Ok=xrtHttpRequestAddHeader(Request,xrtStrView(Set.Fields[i].sName),xrtStrView(Set.Fields[i].sValue));
    MdoHeadersRelease(&Set);
    return Ok;
}

/* The SDK cannot see credentials resolved after client creation. Bind
 * continuations to the effective header values, using the stable rule for
 * per-request tracing headers. Never put raw credentials in session data. */
static bool MdoHeadersReplayIdentity(const MdoModelHeaderSet* Set,const MdoProviderEntry* Provider,
    const MdoModelEntry* Model,const MdoHeaderContext* C,char Out[65])
{
    const xvalue* Rules=xrtValueObjectGet(Provider->Http,XRT_STR_LITERAL("headers"));
    xsha256 Hash;
    uint8 Digest[32];
    xrtSha256Init(&Hash);
    if(!xrtSha256Update(&Hash,Provider->Id,strlen(Provider->Id)+1u))return false;
    if(C->Key&&!xrtSha256Update(&Hash,C->Key,strlen(C->Key)+1u))return false;
    for(size_t i=0;i<Set->Count;++i){
        cstr Name=Set->Fields[i].sName,Value=Set->Fields[i].sValue;
        const xvalue* Row=MdoHeadersFind(Model->Headers,Name,C);
        if(!Row)Row=MdoHeadersFind(Rules,Name,C);
        cstr Template=Row?MdoHeaderText(Row,"value"):NULL;
        if(Template && (strstr(Template,"${request.id}") || strstr(Template,"${session.id}")))
            Value=Template;
        if(!Name||!Value||!xrtSha256Update(&Hash,Name,strlen(Name)+1u)||
            !xrtSha256Update(&Hash,Value,strlen(Value)+1u))return false;
    }
    if(!xrtSha256Final(&Hash,Digest))return false;
    for(size_t i=0;i<sizeof(Digest);i++)snprintf(Out+2*i,3,"%02x",Digest[i]);
    xrtSecureZero(Digest,sizeof(Digest));
    return true;
}

static bool MdoHeadersPrepare(const MdoModelCatalog* Catalog, const MdoModelClientOptions* Options,
    char RequestId[33], xllm_request* Request, MdoModelHeaderSet* Set, xllm_error* Error)
{
    const MdoModelEntry* Model=Options->ModelId && *Options->ModelId ?
        MdoModelsLookup(Catalog,Options->ModelId) : Catalog->DefaultModelIndex<Catalog->ModelCount ?
        &Catalog->Models[Catalog->DefaultModelIndex] : NULL;
    const MdoProviderEntry* Provider=Model ? MdoModelsFindProvider(Catalog,Model->ProviderId) : NULL;
    if (!Provider) return false;
    if ((!Provider->Http && !Model->Headers) || MdoModelsLocalOwned(Model->Id) ||
        MdoModelIsOnline(Catalog,Model->Id)) return true;
    char Session[33];
    if ((!RequestId[0] && !MdoModelRequestId(RequestId)) ||
        !MdoHeadersSession(Options,Provider->Id,RequestId,Session)) goto invalid;
    if (Request->iExtraHeaderCount>6) goto invalid;
    for (size_t i=0; i<Request->iExtraHeaderCount; ++i) Set->Fields[Set->Count++]=Request->pExtraHeaders[i];
    char* Secret=NULL;
    MdoHeaderContext C={Provider->Id,Model->WireModel,
        MdoModelProtocolName(Options->Protocol ? Options->Protocol : Model->DefaultProtocol),
        NULL,RequestId,Session,false};
    if (MdoHeadersUsesKey(Provider->Http,Model->Headers,&C)) {
        Secret=MdoModelsResolveCredential(Provider,Error);
        if (!Secret) return false;
        C.Key=Secret;
    }
    bool Ok=MdoHeadersBuild(Set,Provider->Http,Model->Headers,&C) &&
        MdoHeadersReplayIdentity(Set,Provider,Model,&C,Request->sReplayIdentity);
    MdoSecretRelease(&Secret);
    if (!Ok) goto invalid;
    Request->pExtraHeaders=Set->Fields;
    Request->iExtraHeaderCount=Set->Count;
    return true;
invalid:
    MdoModelProfileErrorInit(Error,"profile_headers_invalid",
        "Check HTTP header templates, credential references and authentication mode");
    return false;
}

xllm_result MdoModelPinnedComplete(const MdoModelCatalog* Catalog,xllm_client* Client,
    const MdoModelClientOptions* Options,const xllm_request* Request,
    const xllm_stream_callbacks* Callbacks,xllm_response** Response,xllm_error* Error)
{
    char Id[33]={0};
    xllm_request View=*Request;
    MdoModelHeaderSet Set={0};
    xllm_result Result=XLLM_RESULT_ERROR;
    if (MdoHeadersPrepare(Catalog,Options,Id,&View,&Set,Error))
        Result=MdoModelComplete(Client,&View,Callbacks,Response,Error);
    MdoHeadersRelease(&Set);
    return Result;
}

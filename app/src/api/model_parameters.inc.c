/* Field-level discovery. The bundled registry is advisory, never a claim that
 * a proxy implements every upstream feature. Unknown and false stay distinct. */
static bool MdoParameterTextEqual(const xvalue* Value, cstr Text)
{
    xstrview S = {0}; return Text && xrtValueGetString(Value, &S) &&
        S.Size == strlen(Text) && !memcmp(S.Data, Text, S.Size);
}

static bool MdoParameterContains(const xvalue* List, cstr Text)
{
    for (size_t i = 0; i < xrtValueCount(List); ++i)
        if (MdoParameterTextEqual(xrtValueArrayGet(List, i), Text)) return true;
    return false;
}

static bool MdoParameterSet(xvalue* Fields, cstr Name, const xvalue* Value,
    cstr Source, cstr Url, const xvalue* Date)
{
    if (!Value || xrtValueObjectHas(Fields, xrtStrView(Name))) return true;
    xvalue* Field = xrtValueObject();
    bool Ok = Field && xrtValueObjectSet(Field, XRT_STR_LITERAL("value"), (xvalue*)Value) &&
        MdoApiValueSetString(Field, "source", Source) && MdoApiValueSetString(Field, "url", Url ? Url : "") &&
        (!Date || xrtValueObjectSet(Field, XRT_STR_LITERAL("checked_at"), (xvalue*)Date)) &&
        xrtValueObjectSet(Fields, xrtStrView(Name), Field);
    xrtValueRelease(Field); return Ok;
}

static uint32 MdoParameterTokenCount(const xvalue* Value)
{
    uint64 U; int64 I;
    if (xrtValueGetUInt(Value, &U) && U <= UINT32_MAX) return (uint32)U;
    if (xrtValueGetInt(Value, &I) && I > 0 && I <= UINT32_MAX) return (uint32)I;
    return 0;
}

static xvalue* MdoParameterApiFields(const xvalue* Row)
{
    xvalue* Fields = xrtValueObject(); xvalue* Reasoning = NULL;
    const xvalue* Top = xrtValueObjectGet(Row, XRT_STR_LITERAL("top_provider"));
    const xvalue* Context = xrtValueObjectGet(Top, XRT_STR_LITERAL("context_length"));
    if (!MdoParameterTokenCount(Context)) Context = xrtValueObjectGet(Row, XRT_STR_LITERAL("context_length"));
    if (!MdoParameterTokenCount(Context)) Context = xrtValueObjectGet(Row, XRT_STR_LITERAL("context_window"));
    const xvalue* Input = xrtValueObjectGet(Row, XRT_STR_LITERAL("max_input_tokens"));
    const xvalue* Output = xrtValueObjectGet(Top, XRT_STR_LITERAL("max_completion_tokens"));
    if (!MdoParameterTokenCount(Output)) Output = xrtValueObjectGet(Row, XRT_STR_LITERAL("max_tokens"));
    if (!MdoParameterTokenCount(Output)) Output = xrtValueObjectGet(Row, XRT_STR_LITERAL("max_output_tokens"));
    const xvalue* Limit=xrtValueObjectGet(Row,XRT_STR_LITERAL("limit"));
    if (!MdoParameterTokenCount(Context)) Context=xrtValueObjectGet(Limit,XRT_STR_LITERAL("context"));
    if (!MdoParameterTokenCount(Input)) Input=xrtValueObjectGet(Limit,XRT_STR_LITERAL("input"));
    if (!MdoParameterTokenCount(Output)) Output=xrtValueObjectGet(Limit,XRT_STR_LITERAL("output"));
    /* Anthropic publishes an input limit, not a shared input+output window. */
    if (MdoParameterTokenCount(Input)) {
        xrtValueObjectSet(Fields, XRT_STR_LITERAL("max_input_tokens"), (xvalue*)Input);
        if (!MdoParameterTokenCount(Context)) {
            Context = Input;
            MdoApiValueSetString(Fields, "window_mode", "split-input-output");
        }
    }
    if (MdoParameterTokenCount(Context)) xrtValueObjectSet(Fields, XRT_STR_LITERAL("context_tokens"), (xvalue*)Context);
    if (MdoParameterTokenCount(Output)) xrtValueObjectSet(Fields, XRT_STR_LITERAL("max_output_tokens"), (xvalue*)Output);
    const xvalue* Caps = xrtValueObjectGet(Row, XRT_STR_LITERAL("capabilities"));
    const xvalue* Thinking = xrtValueObjectGet(Caps, XRT_STR_LITERAL("thinking"));
    const xvalue* Effort = xrtValueObjectGet(Caps, XRT_STR_LITERAL("effort"));
    bool Supported;
    if (xrtValueGetBool(xrtValueObjectGet(Thinking, XRT_STR_LITERAL("supported")), &Supported)) {
        Reasoning = xrtValueObject(); MdoApiValueSetString(Reasoning, "kind", Supported ? "adaptive" : "none");
        xrtValueObjectSet(Reasoning, XRT_STR_LITERAL("declared"), (xvalue*)Thinking);
    }
    if (xrtValueGetBool(xrtValueObjectGet(Effort, XRT_STR_LITERAL("supported")), &Supported) && Supported) {
        if (!Reasoning) Reasoning = xrtValueObject();
        MdoApiValueSetString(Reasoning, "kind", "effort"); xvalue* Levels = xrtValueArray();
        static const char* const Names[] = {"low", "medium", "high", "xhigh", "max"};
        for (size_t i = 0; i < 5; ++i) {
            bool Enabled = false;
            if (xrtValueGetBool(xrtValueObjectGet(Effort, xrtStrView(Names[i])), &Enabled) && Enabled)
                MdoApiValueAppendString(Levels, Names[i]);
        }
        if (!xrtValueCount(Levels)) {
            xrtValueRelease(Reasoning); Reasoning = NULL;
        } else MdoApiValueSetTake(Reasoning, "efforts", &Levels);
        xrtValueRelease(Levels);
    }
    if (Reasoning) { xrtValueObjectSet(Fields, XRT_STR_LITERAL("reasoning"), Reasoning); xrtValueRelease(Reasoning); }
    const xvalue* Tools = xrtValueObjectGet(Caps, XRT_STR_LITERAL("tool_calling"));
    if (!Tools) Tools=xrtValueObjectGet(Caps,XRT_STR_LITERAL("tools"));
    if (xrtValueType(Tools) == XVALUE_OBJECT) Tools = xrtValueObjectGet(Tools, XRT_STR_LITERAL("supported"));
    if (xrtValueGetBool(Tools, &Supported)) xrtValueObjectSet(Fields, XRT_STR_LITERAL("tools"), (xvalue*)Tools);
    const xvalue* Modalities=xrtValueObjectGet(Row,XRT_STR_LITERAL("input_modalities"));
    if(!Modalities)Modalities=xrtValueObjectGet(xrtValueObjectGet(Row,XRT_STR_LITERAL("architecture")),XRT_STR_LITERAL("input_modalities"));
    if(xrtValueType(Modalities)==XVALUE_ARRAY&&xrtValueCount(Modalities)<=5){
        bool Valid=true;const char* Allowed[]={"text","image","audio","video","file"};
        for(size_t I=0;I<xrtValueCount(Modalities);I++){
            bool Found=false;for(size_t J=0;J<5;J++)if(MdoParameterTextEqual(xrtValueArrayGet(Modalities,I),Allowed[J]))Found=true;
            if(!Found)Valid=false;
        }
        if(Valid)xrtValueObjectSet(Fields,XRT_STR_LITERAL("input_modalities"),(xvalue*)Modalities);
    } else {
        const xvalue* Image=xrtValueObjectGet(xrtValueObjectGet(Caps,XRT_STR_LITERAL("image_input")),XRT_STR_LITERAL("supported"));
        bool Enabled;
        if(xrtValueGetBool(Image,&Enabled)){
            xvalue* List=xrtValueArray();MdoApiValueAppendString(List,"text");if(Enabled)MdoApiValueAppendString(List,"image");
            xrtValueObjectSet(Fields,XRT_STR_LITERAL("input_modalities"),List);xrtValueRelease(List);
        }
    }
    /* OpenCode describes accepted MIME types and uses a nested effort list.
     * Never import base URLs, credentials or SDK instructions from a model row. */
    const xvalue* InputTypes=xrtValueObjectGet(xrtValueObjectGet(Row,XRT_STR_LITERAL("modalities")),XRT_STR_LITERAL("input"));
    if (!Modalities && xrtValueType(InputTypes)==XVALUE_ARRAY && xrtValueCount(InputTypes)<=128) {
        xvalue* List=xrtValueArray();
        const char* Kinds[]={"text","image","audio","video","file"};
        for (size_t k=0;k<5;++k) for (size_t i=0;i<xrtValueCount(InputTypes);++i) {
            xstrview Type;
            size_t N=strlen(Kinds[k]);
            if (xrtValueGetString(xrtValueArrayGet(InputTypes,i),&Type) && Type.Size>=N &&
                !memcmp(Type.Data,Kinds[k],N) && (Type.Size==N || Type.Data[N]=='/')) {
                MdoApiValueAppendString(List,Kinds[k]);break;
            }
        }
        if (xrtValueCount(List)) MdoApiValueSetTake(Fields,"input_modalities",&List);
        xrtValueRelease(List);
    }
    const xvalue* Nested=xrtValueObjectGet(Caps,XRT_STR_LITERAL("reasoning"));
    if (xrtValueGetBool(xrtValueObjectGet(Nested,XRT_STR_LITERAL("supported")),&Supported)) {
        xvalue* R=xrtValueObject();bool Toggle=false;
        xrtValueGetBool(xrtValueObjectGet(Nested,XRT_STR_LITERAL("toggle")),&Toggle);
        MdoApiValueSetString(R,"kind",!Supported?"none":Toggle?"toggle":"provider-default");
        MdoApiValueSetTake(Fields,"reasoning",&R);xrtValueRelease(R);
    }
    /* DeepSeek declares effort at the top level, unlike Anthropic's flags. */
    const xvalue* Declared=xrtValueObjectGet(Row,XRT_STR_LITERAL("effort"));
    const xvalue* Levels=xrtValueObjectGet(Declared,XRT_STR_LITERAL("supported_levels"));
    if (!Levels && MdoParameterTextEqual(xrtValueObjectGet(Row,XRT_STR_LITERAL("type")),"chat") &&
        xrtValueGetBool(xrtValueObjectGet(Nested,XRT_STR_LITERAL("supported")),&Supported) && Supported)
        Levels=xrtValueObjectGet(Nested,XRT_STR_LITERAL("effort"));
    if(xrtValueType(Levels)==XVALUE_ARRAY&&xrtValueCount(Levels)>0&&xrtValueCount(Levels)<=7){
        bool Valid=true;const char* Allowed[]={"none","minimal","low","medium","high","xhigh","max"};
        for(size_t I=0;I<xrtValueCount(Levels);I++){bool Found=false;for(size_t J=0;J<7;J++)if(MdoParameterTextEqual(xrtValueArrayGet(Levels,I),Allowed[J]))Found=true;if(!Found)Valid=false;}
        if(Valid){
            xvalue* R=xrtValueObject();MdoApiValueSetString(R,"kind","effort");xrtValueObjectSet(R,XRT_STR_LITERAL("efforts"),(xvalue*)Levels);
            const xvalue* Default=xrtValueObjectGet(Declared,XRT_STR_LITERAL("default_level"));
            if (!Default) {
                const xvalue* D=xrtValueObjectGet(Nested,XRT_STR_LITERAL("default"));
                cstr Level=MdoApiModelText(D,"value",16);
                if (Level && MdoParameterContains(Levels,Level)) MdoApiValueSetString(R,"default",Level);
            }
            if(Default&&MdoParameterContains(Levels,MdoApiModelText(Declared,"default_level",16)))xrtValueObjectSet(R,XRT_STR_LITERAL("default"),(xvalue*)Default);
            xrtValueObjectSet(Fields,XRT_STR_LITERAL("reasoning"),R);xrtValueRelease(R);
        }
    }
    /* A parameter name alone does not enumerate supported effort values. */
    return Fields;
}

static xvalue* MdoParameterResolve(const xvalue* Registry, cstr Endpoint, cstr Protocol,
    cstr Id, const xvalue* Row, cstr LookupState)
{
    xvalue* Result = xrtValueObject(); xvalue* Fields = xrtValueObject();
    xvalue* Api = MdoParameterApiFields(Row); xvalue* Now = xrtValueInt(MdoUtcUs() / 1000);
    const xvalue* Entries = xrtValueObjectGet(Registry, XRT_STR_LITERAL("entries"));
    const xvalue* Match = NULL; const xvalue* Upstream = NULL;
    bool OpenCode=!strncmp(Endpoint,"https://opencode.ai/inference/",strlen("https://opencode.ai/inference/"));
    bool KnownHost = OpenCode, Ambiguous = false, UpstreamProtocolMatch = false;
    for (size_t i = 0; i < xrtValueCount(Entries); ++i) {
        const xvalue* Entry = xrtValueArrayGet(Entries, i);
        const xvalue* Bases = xrtValueObjectGet(Entry, XRT_STR_LITERAL("bases"));
        bool BaseMatch = false;
        for (size_t j = 0; j < xrtValueCount(Bases); ++j) {
            xstrview Base = {0}; xrtValueGetString(xrtValueArrayGet(Bases, j), &Base);
            const char* Host = strstr(Endpoint, "://");
            size_t HostSize = Host ? (size_t)(Host + 3 - Endpoint) + strcspn(Host + 3, "/") : 0;
            if (HostSize && Base.Size >= HostSize && !memcmp(Base.Data, Endpoint, HostSize) &&
                (Base.Size == HostSize || Base.Data[HostSize] == '/')) KnownHost = true;
            if (strlen(Endpoint) > Base.Size && !memcmp(Endpoint, Base.Data, Base.Size) && Endpoint[Base.Size] == '/') {
                cstr Tail = Endpoint + Base.Size;
                BaseMatch |= !strcmp(Tail, "/responses") || !strcmp(Tail, "/chat/completions") || !strcmp(Tail, "/messages");
            }
        }
        if (!MdoParameterContains(xrtValueObjectGet(Entry, XRT_STR_LITERAL("ids")), Id)) continue;
        bool ProtocolMatch = MdoParameterContains(xrtValueObjectGet(Entry, XRT_STR_LITERAL("protocols")), Protocol);
        bool Recommend = false; xrtValueGetBool(xrtValueObjectGet(Entry, XRT_STR_LITERAL("upstream")), &Recommend);
        if (BaseMatch && ProtocolMatch) { Match = Entry; break; }
        if (Recommend) {
            /* A relay's API protocol does not identify its upstream model.
             * Prefer the same protocol when available, but allow a unique
             * recommendation across protocols for an unrecognized host. */
            if (UpstreamProtocolMatch && !ProtocolMatch) continue;
            if (ProtocolMatch && !UpstreamProtocolMatch) {
                Upstream = NULL;
                Ambiguous = false;
                UpstreamProtocolMatch = true;
            }
            if (Upstream && (!xrtValueEqual(xrtValueObjectGet(Upstream, XRT_STR_LITERAL("fields")),
                xrtValueObjectGet(Entry, XRT_STR_LITERAL("fields"))) ||
                !xrtValueEqual(xrtValueObjectGet(Upstream, XRT_STR_LITERAL("request_defaults")),
                    xrtValueObjectGet(Entry, XRT_STR_LITERAL("request_defaults"))))) Ambiguous = true;
            Upstream = Entry;
        }
    }
    bool Recommendation = !Match && !KnownHost && !Ambiguous; if (Recommendation) Match = Upstream;
    const xvalue* Defaults = xrtValueObjectGet(Match, XRT_STR_LITERAL("fields"));
    /* An explicitly verified shared window for this endpoint bounds discovery.
     * Smaller API limits still apply, including account-specific restrictions. */
    if (Match && !Recommendation && MdoParameterTextEqual(
            xrtValueObjectGet(Defaults, XRT_STR_LITERAL("window_mode")), "shared-context")) {
        const char* const Limits[] = { "context_tokens", "max_input_tokens", "max_output_tokens" };
        xrtValueObjectRemove(Api, XRT_STR_LITERAL("window_mode"));
        for (size_t i = 0; i < sizeof(Limits) / sizeof(Limits[0]); ++i) {
            xstrview Key = xrtStrView(Limits[i]);
            uint32 Ceiling = MdoParameterTokenCount(xrtValueObjectGet(Defaults, Key));
            if (Ceiling && MdoParameterTokenCount(xrtValueObjectGet(Api, Key)) > Ceiling)
                xrtValueObjectRemove(Api, Key);
        }
    }
    /* DeepSeek /models lists effort levels for thinking-on only. Its exact
     * service recommendation also declares the separate thinking-off mode. */
    if(Match && !Recommendation && !strncmp(Endpoint,"https://api.deepseek.com/",strlen("https://api.deepseek.com/")) &&
       xrtValueObjectHas(Defaults,XRT_STR_LITERAL("reasoning")))
        xrtValueObjectRemove(Api,XRT_STR_LITERAL("reasoning"));
    bool Ok = Result && Fields && Api && Now;
    for (size_t i = 0; Ok && i < xrtValueCount(Api); ++i) {
        xstrview K; const xvalue* V = xrtValueObjectAt(Api, i, &K); char Name[64];
        if (K.Size >= sizeof(Name)) { Ok = false; break; }
        memcpy(Name, K.Data, K.Size); Name[K.Size] = 0;
        Ok = MdoParameterSet(Fields, Name, V, "api", Endpoint, Now);
    }
    cstr Url = MdoApiModelText(Match, "source_url", 2048);
    for (size_t i = 0; Ok && i < xrtValueCount(Defaults); ++i) {
        xstrview K; const xvalue* V = xrtValueObjectAt(Defaults, i, &K); char Name[64];
        if (K.Size >= sizeof(Name)) { Ok = false; break; }
        memcpy(Name, K.Data, K.Size); Name[K.Size] = 0;
        Ok = MdoParameterSet(Fields, Name, V, Recommendation ? "upstream-recommendation" : "server", Url,
            xrtValueObjectGet(Match, XRT_STR_LITERAL("checked_at")));
    }
    /* A boolean effort support without a list is still unknown. A declared
     * non-effort mode remains visible even if this adapter cannot control it. */
    Ok = Ok && MdoApiValueSetString(Result, "id", Id) && MdoApiValueSetString(Result, "protocol", Protocol) &&
        MdoApiValueSetString(Result, "lookup_state", LookupState) &&
        MdoApiValueSetString(Result, "registry_version", MdoApiModelText(Registry, "version", 64) ? MdoApiModelText(Registry, "version", 64) : "unavailable") &&
        MdoApiValueSetTake(Result, "fields", &Fields);
    const xvalue* RequestDefaults = xrtValueObjectGet(Match, XRT_STR_LITERAL("request_defaults"));
    if (Ok && RequestDefaults)
        Ok = xrtValueObjectSet(Result, XRT_STR_LITERAL("request_defaults"), (xvalue*)RequestDefaults);
    /* The advertised output ceiling may consume the entire context. Keep
     * a conservative request budget separate from the advertised limit. */
    if (Ok && OpenCode && !RequestDefaults) {
        xvalue* Budget=xrtValueObject();
        Ok=Budget && MdoApiValueSetUInt(Budget,"output_tokens",16384u) &&
           MdoApiValueSetString(Budget,"basis","mdo-default") && MdoApiValueSetTake(Result,"request_defaults",&Budget);
        xrtValueRelease(Budget);
    }
    xrtValueRelease(Api); xrtValueRelease(Now); xrtValueRelease(Fields);
    if (!Ok) { xrtValueRelease(Result); return NULL; } return Result;
}

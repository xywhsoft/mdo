static cstr MdoWebSearchProviderUrl(MdoSearchProvider Provider)
{
    static const char* const Urls[MDO_SEARCH_PROVIDER_COUNT] = {
        NULL,
        "https://api.bochaai.com/v1/web-search",
        "https://open.bigmodel.cn/api/paas/v4/web_search",
        "https://api.z.ai/api/paas/v4/web_search",
        "https://api.deepseek.com/v1/tools/search"
    };
    return Provider == MDO_SEARCH_MDO ? MdoAccountSearchEndpoint() : Urls[Provider];
}

static bool MdoWebSearchProviderQueryValid(MdoSearchProvider Provider, xstrview Query)
{
    if (Provider != MDO_SEARCH_DEEPSEEK || Query.Size <= 128u) return true;
    size_t Characters = 0u;
    for (size_t i = 0u; i < Query.Size; ++i)
        if (((unsigned char)Query.Data[i] & 0xc0u) != 0x80u) ++Characters;
    return Characters <= 128u;
}

static const xvalue* MdoWebDirectSearchItems(const xvalue* Root, MdoSearchProvider Provider)
{
    if (xrtValueType(Root) != XVALUE_OBJECT) return NULL;
    if (Provider == MDO_SEARCH_DEEPSEEK)
        return xrtValueObjectGet(Root, XRT_STR_LITERAL("results"));
    if (Provider != MDO_SEARCH_BOCHA)
        return xrtValueObjectGet(Root, XRT_STR_LITERAL("search_result"));
    const xvalue* Code = xrtValueObjectGet(Root, XRT_STR_LITERAL("code"));
    uint64 Status;
    if (Code) {
        if (!MdoWebUnsigned(Code, &Status) || Status != 200u) return NULL;
        Root = xrtValueObjectGet(Root, XRT_STR_LITERAL("data"));
    }
    return xrtValueObjectGet(xrtValueObjectGet(Root, XRT_STR_LITERAL("webPages")), XRT_STR_LITERAL("value"));
}

static bool MdoWebDirectSearchText(xvalue* Row, const xvalue* Item, cstr Target, cstr Key,
    size_t Limit, bool* Truncated)
{
    xstrview Text;
    if (!MdoWebString(xrtValueObjectGet(Item, xrtStrView(Key)), 0u, SIZE_MAX, &Text))
        Text = xrtStrView("");
    if (Text.Size > Limit) {
        Text.Size = Limit;
        while (Text.Size && ((unsigned char)Text.Data[Text.Size] & 0xc0u) == 0x80u)
            --Text.Size;
        *Truncated = true;
    }
    return MdoWebObjectString(Row, Target, Text.Data, Text.Size);
}

static bool MdoWebDirectSearchResults(xvalue* Results, const xvalue* Items,
    MdoSearchProvider Provider, size_t Count, int64 FetchedAt, bool* Truncated)
{
    bool Bocha = Provider == MDO_SEARCH_BOCHA;
    bool DeepSeek = Provider == MDO_SEARCH_DEEPSEEK;
    cstr UrlKey = Bocha || DeepSeek ? "url" : "link";
    cstr TitleKey = Bocha ? "name" : "title";
    xstrview Source = xrtStrView(MdoConfigSearchProviderName(Provider));
    for (size_t i = 0u; i < xrtValueCount(Items); ++i) {
        const xvalue* Item = xrtValueArrayGet(Items, i);
        xstrview Url, Title;
        if (xrtValueCount(Results) == Count) {
            *Truncated = true;
            break;
        }
        if (xrtValueType(Item) != XVALUE_OBJECT ||
            !MdoWebString(xrtValueObjectGet(Item, xrtStrView(UrlKey)), 1u, 2048u, &Url) ||
            !MdoWebPageUrl(Url, true, NULL) ||
            !MdoWebString(xrtValueObjectGet(Item, xrtStrView(TitleKey)), 1u, SIZE_MAX, &Title))
            continue;
        xvalue* Row = xrtValueObject();
        bool Ok = Row && MdoWebObjectString(Row, "url", Url.Data, Url.Size) &&
            MdoWebDirectSearchText(Row, Item, "title", TitleKey, 512u, Truncated) &&
            MdoWebDirectSearchText(Row, Item, "snippet", Bocha || DeepSeek ? "snippet" : "content",
                2048u, Truncated) &&
            MdoWebDirectSearchText(Row, Item, "site", Bocha ? "siteName" : DeepSeek ? "site_name" : "media",
                256u, Truncated) &&
            MdoWebDirectSearchText(Row, Item, "published_at", Bocha ? "datePublished" : DeepSeek ? "published_at" : "publish_date",
                64u, Truncated) &&
            MdoWebSearchApiItem(Results, Row, Source, FetchedAt);
        xrtValueRelease(Row);
        if (!Ok) return false;
    }
    return true;
}

static xwork_result MdoWebDirectSearch(MdoWebState* State, const xwork_tool_context* Context,
    xwork_tool_result_writer* Writer, xwork_error* Error, xstrview Query, uint64 Count)
{
    const MdoConfigSearchSettings* Settings = &State->Settings.Search;
    MdoSearchProvider Provider = Settings->Provider;
    cstr Url = MdoWebSearchProviderUrl(Provider);
    bool Glm = Provider == MDO_SEARCH_GLM || Provider == MDO_SEARCH_ZAI;
    xwork_tool_request_token RequestToken;
    XS_FetchResponse Response = {0};
    xvalue* Request = NULL;
    xvalue* Envelope = NULL;
    xvalue* Results = NULL;
    char* Secret = NULL;
    char* Authorization = NULL;
    char* Body = NULL;
    size_t Bytes = 0u;
    cstr Message = NULL;
    bool Attempted = false, Truncated = false;
    xwork_result Result = XWORK_RESULT_ERROR;

    if (!MdoWebSearchProviderQueryValid(Provider, Query))
        return MdoWebToolFail(Writer, Error, "DeepSeek search accepts up to 128 characters. Shorten the search query.");
    cstr Reference = Settings->SecretRefs[Provider];
    bool Resolved = MdoSearchSecretReference(xrtStrView(Reference)) ?
        MdoSearchSecretUnseal(Reference, State->SearchEnvelope, State->SearchEnvelopeSize, &Secret) :
        MdoSecretResolve(xrtStrView(Reference), 4096u, &Secret);
    if (!Resolved)
        return MdoWebToolFail(Writer, Error, "The selected search provider's API key is unavailable. Check Network search settings.");
    size_t Length = strlen(Secret);
    for (size_t i = 0u; i < Length; ++i) {
        if ((unsigned char)Secret[i] < 33u || (unsigned char)Secret[i] > 126u) {
            Message = "The selected search provider's API key is invalid.";
            goto done;
        }
    }
    xworkToolRequestTokenInit(&RequestToken);
    if (!xworkToolResultWriterPrepareRequest(Writer, Context, Url, &RequestToken, Error) ||
        RequestToken.bRecovered) {
        Message = "The search could not be safely submitted or recovered. Start a new search if needed.";
        goto done;
    }
    Request = xrtValueObject();
    if (!Request || !MdoWebObjectString(Request, Glm ? "search_query" : "query", Query.Data, Query.Size) ||
        !MdoWebObjectUInt(Request, "count", Count)) goto memory_failed;
    if (Glm) {
        cstr Engine = Provider == MDO_SEARCH_GLM ? Settings->GlmEngine : "search-prime";
        if (!MdoWebObjectString(Request, "search_engine", Engine, strlen(Engine)) ||
            !MdoWebObjectString(Request, "request_id", RequestToken.sId, 32u)) goto memory_failed;
    }
    Body = xrtJsonStringify(Request, false, &Bytes);
    Authorization = (char*)xrtMalloc(Length + 8u);
    if (!Body || !Authorization) goto memory_failed;
    snprintf(Authorization, Length + 8u, "Bearer %s", Secret);
    MdoSecretRelease(&Secret);
    XS_FetchHeader Headers[] = {
        {"Accept", "application/json"}, {"Content-Type", "application/json"},
        {"Authorization", Authorization}
    };
    Attempted = true;
    if (!MdoWebFetchRequest(State, Context, Url, Headers, 3u, true, Body, Bytes, &Response, NULL))
        Message = "The selected search provider could not be reached. The request was not automatically repeated.";
    else if (Response.Status == 401u || Response.Status == 403u)
        Message = "The selected search provider rejected its API key or permissions. Check Network search settings.";
    else if (Response.Status == 429u || Response.Status == 402u)
        Message = "The selected search provider reached a rate, quota, or balance limit.";
    else if (Response.Status != 200u)
        Message = "The selected search provider rejected the request. Check its service and configuration.";
    if (Message) goto done;
    Envelope = MdoWebSearchEnvelope(State, &Response);
    const xvalue* Items = MdoWebDirectSearchItems(Envelope, Provider);
    if (xrtValueType(Items) != XVALUE_ARRAY) {
        Message = "The selected search provider returned an invalid response.";
        goto done;
    }
    Results = xrtValueArray();
    if (!Results || !MdoWebDirectSearchResults(Results, Items, Provider, (size_t)Count, Response.FetchedAt, &Truncated))
        goto memory_failed;
    if (MdoWebSearchWriteResults(Context, Writer, Error, &Results, Query,
            xrtStrView(MdoConfigSearchProviderName(Provider)), xrtStrView(RequestToken.sId),
            Response.FetchedAt, Truncated)) Result = XWORK_RESULT_OK;
    goto done;
memory_failed:
    Result = MdoWebFail(Error, XWORK_ERROR_OUT_OF_MEMORY, "Cannot build the search request or result");
done:
    if (Attempted) MdoWebRequestFinished(State, Result == XWORK_RESULT_OK);
    if (Message) Result = MdoWebSearchInterrupted(Writer, Error, Context, Message);
    State->Transport.ResponseUnit(State->Transport.Context, &Response);
    MdoSecretRelease(&Secret);
    MdoSecretRelease(&Authorization);
    xrtFree(Body);
    xrtValueRelease(Request);
    xrtValueRelease(Envelope);
    xrtValueRelease(Results);
    return Result;
}

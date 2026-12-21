/* Scope recovery to the request's effective route. Catalog and settings
 * revisions also change when unrelated profiles or UI settings are saved. */
static void MdoModelsRouteStamp(const MdoModelClientOptions* Options,
    uint8 Stamp[XRT_SHA256_SIZE])
{
    memset(Stamp, 0, XRT_SHA256_SIZE);
    if (!Options) return;
    MdoModelCatalog* Catalog = MdoModelCatalogSnapshot();
    const MdoModelEntry* Model = Catalog && Options->ModelId ?
        MdoModelsLookup(Catalog, Options->ModelId) : NULL;
    const MdoProviderEntry* Provider = Model ? MdoModelsFindProvider(Catalog, Model->ProviderId) : NULL;
    if (Provider) {
        xsha256 Hash;
        MdoModelProtocol Protocol = Options->Protocol ? Options->Protocol : Model->DefaultProtocol;
        size_t Endpoint = 0;
        (void)MdoModelsEndpointIndex(Protocol, &Endpoint);
        const char* Values[] = {Model->Id, Model->ProviderId, Model->WireModel,
            Model->DefaultReasoningEffort, Provider->Endpoints[Endpoint],
            Provider->CredentialReference};
        xrtSha256Init(&Hash);
        for (size_t i = 0; i < sizeof(Values)/sizeof(Values[0]); ++i) {
            const char* Value = Values[i] ? Values[i] : "";
            (void)xrtSha256Update(&Hash, Value, strlen(Value) + 1u);
        }
        for (size_t i = 0; i < Model->ReasoningEffortCount; ++i)
            (void)xrtSha256Update(&Hash, Model->ReasoningEfforts[i],
                strlen(Model->ReasoningEfforts[i]) + 1u);
        uint64 Limits[] = { Protocol, Model->Protocols, Provider->Protocols,
            Model->Capabilities, Model->Attachments, Model->MaxOutputTokens,
            Model->MaxInputTokens, Model->ContextWindowTokens, Provider->VerifyPeer,
            MdoModelsProviderTimeout(Provider), Model->OutputReserveTokens,
            Model->SummaryTokens, Model->WindowMode, Model->HasTemperature };
        (void)xrtSha256Update(&Hash, Limits, sizeof(Limits));
        if (Model->HasTemperature)
            (void)xrtSha256Update(&Hash, &Model->Temperature, sizeof(Model->Temperature));
        MdoConfigTransportSettings Transport = {0}; Transport.Size = sizeof(Transport);
        if (MdoModelProxySettings(MdoModelsSelectedProxy(Provider, Model), &Transport, NULL)) {
            Transport.Revision = 0;
            (void)xrtSha256Update(&Hash, &Transport, sizeof(Transport));
        }
        const xvalue* Http[]={Provider->Http,Model->Headers};
        for (size_t i=0; i<2; ++i) if (Http[i]) {
            char* Json=xrtJsonStringify(Http[i],false,NULL);
            if (Json) (void)xrtSha256Update(&Hash,Json,strlen(Json)+1u);
            xrtFree(Json);
        }
        if (Model->Policy) {
            char* Policy = xrtJsonStringify(Model->Policy, false, NULL);
            if (Policy) (void)xrtSha256Update(&Hash, Policy, strlen(Policy));
            xrtFree(Policy);
        }
        (void)xrtSha256Final(&Hash, Stamp);
    }
    MdoModelCatalogRelease(Catalog);
}

uint64 MdoModelRouteRevision(cstr Model, MdoModelProtocol Protocol)
{
    MdoModelClientOptions Route = {.Size = sizeof(Route), .ModelId = Model, .Protocol = Protocol};
    uint8 Stamp[XRT_SHA256_SIZE];
    uint64 Revision;
    MdoModelsRouteStamp(&Route, Stamp);
    memcpy(&Revision, Stamp, sizeof(Revision));
    return Revision;
}

bool MdoModelRecoveryStamp(cstr Model, MdoModelProtocol Protocol, uint8 Stamp[XRT_SHA256_SIZE])
{
    if (!Model || !*Model) return false;
    MdoModelCatalog* Catalog = MdoModelCatalogSnapshot();
    /* Online access uses a live account lease. Never recreate that lease
     * automatically on a later, potentially different account. */
    bool Eligible = Catalog && !MdoModelIsOnline(Catalog, Model);
    MdoModelCatalogRelease(Catalog);
    if (!Eligible) return false;
    MdoModelClientOptions Route = {.Size = sizeof(Route), .ModelId = Model, .Protocol = Protocol};
    MdoModelsRouteStamp(&Route, Stamp);
    uint8 Empty[XRT_SHA256_SIZE] = {0};
    return memcmp(Stamp, Empty, sizeof(Empty)) != 0;
}

static bool MdoModelsAccountConditionChanged(const char* Kind,
    const MdoModelAccountFacts* Before, const MdoModelAccountFacts* Now)
{
    if (!strcmp(Kind, "insufficient_balance")) return Now->Balance > Before->Balance;
    if (!strcmp(Kind, "membership_required")) return Now->Membership != Before->Membership;
    return Now->AvailableTokens > Before->AvailableTokens ||
        (Before->QuotaReset && Now->QuotaReset > Before->QuotaReset);
}

static bool MdoModelsRateLimited(const char* Kind)
{
    return !strcmp(Kind, "rate_limited") || !strcmp(Kind, "upstream_rate_limited") ||
        !strcmp(Kind, "concurrency_limit");
}

/* Only explicitly classified online denials coordinate. An upstream limit is
 * shared conservatively within this member/model; gateway concurrency is
 * shared across this member's models. Unknown and business denials never
 * change admission for other calls. Expired slots are reusable. */
static uint64 MdoModelsCooldown(uint64 Member, const char* Model, uint64 Now,
    uint64 Until)
{
    if (!Member || !Model || !g_MdoModels.Lock) return 0;
    uint8 Key[XRT_SHA256_SIZE];
    if (!xrtSha256(Model, strlen(Model), Key)) return 0;
    uint64 Ready = 0;
    size_t Slot = SIZE_MAX;
    xrtMutexLock(g_MdoModels.Lock);
    for (size_t i = 0; i < sizeof(g_MdoModels.Cooldowns)/sizeof(g_MdoModels.Cooldowns[0]); ++i) {
        MdoModelCooldown* Entry = &g_MdoModels.Cooldowns[i];
        if (Entry->Member == Member && !memcmp(Entry->Key, Key, sizeof(Key))) {
            Slot = i;
            Ready = Entry->Until;
            break;
        }
        if (Slot == SIZE_MAX && Entry->Until <= Now) Slot = i;
    }
    if (Until && Slot != SIZE_MAX && Until > Ready) {
        MdoModelCooldown* Entry = &g_MdoModels.Cooldowns[Slot];
        Entry->Member = Member;
        memcpy(Entry->Key, Key, sizeof(Key));
        Entry->Until = Ready = Until;
    }
    xrtMutexUnlock(g_MdoModels.Lock);
    return Ready;
}

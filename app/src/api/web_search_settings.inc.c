static bool MdoApiWebSearchSettingsRead(MdoApiContext* Context,
    const MdoConfigWebSettings* Settings)
{
    xvalue* Data = xrtValueObject();
    xvalue* Profiles = xrtValueObject();
    bool Ok = Data && Profiles && MdoApiValueSetString(Data, "provider",
        MdoConfigSearchProviderName(Settings->Search.Provider)) &&
        MdoApiValueSetString(Data, "glm_engine", Settings->Search.GlmEngine);
    for (MdoSearchProvider i = MDO_SEARCH_BOCHA; Ok && i < MDO_SEARCH_PROVIDER_COUNT; ++i)
        Ok = MdoApiValueSetBool(Profiles, MdoConfigSearchProviderName(i),
            Settings->Search.SecretRefs[i][0] != '\0');
    if (!Ok || !xrtValueObjectSetTake(Data, XRT_STR_LITERAL("configured"), &Profiles)) {
        xrtValueRelease(Profiles);
        xrtValueRelease(Data);
        return MdoApiReplyError(Context, 500u, "search_settings_unavailable",
            "Cannot read search settings", NULL);
    }
    return MdoApiReplySuccessTakeRevision(Context, 200u, Data, Settings->Revision);
}

bool MdoApiWebSearchSettingsRoute(MdoApiContext* Context)
{
    MdoConfigWebSettings Current = {0};
    Current.Size = sizeof(Current);
    if (!MdoConfigGetWebSettings(&Current))
        return MdoApiReplyError(Context, 503u, "search_settings_unavailable",
            "Cannot read search settings", NULL);
    if (Context->Request->head->MethodCode != XHTTP_METHOD_PUT)
        return MdoApiWebSearchSettingsRead(Context, &Current);

    uint64 Revision = 0u;
    MdoApiPreconditionStatus Precondition = MdoApiExpectedRevision(Context, &Revision);
    if (Precondition != MDO_API_PRECONDITION_OK)
        return MdoApiReplyError(Context, Precondition == MDO_API_PRECONDITION_MISSING ? 428u : 400u,
            "precondition_required", "Refresh search settings before saving", NULL);
    if (Current.Revision != Revision)
        return MdoApiReplyError(Context, 412u, "revision_conflict", "Search settings changed", NULL);

    MdoApiJsonBody Body = {0};
    MdoApiBodyStatus Read = MdoApiJsonBodyReadBounded(Context, &Body, 16384u);
    if (Read != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Read);
    const xvalue* Selection = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("provider"));
    const xvalue* Profile = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("profile"));
    const xvalue* Key = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("key"));
    const xvalue* Engine = xrtValueObjectGet(Body.Value, XRT_STR_LITERAL("engine"));
    xstrview Name, EngineName = {0};
    MdoSearchProvider Provider;
    cstr NewKey = NULL;
    char Reference[MDO_SECRET_VAULT_REFERENCE_CAPACITY] = {0};
    bool Valid = false, Applied = false;
    MdoSettingsResult Result = {0};
    Result.Size = sizeof(Result);
    xvalue* Document = NULL;
    xvalue* Patch = NULL;
    xvalue* Web = NULL;
    xvalue* Keys = NULL;
    str Json = NULL;
    size_t Bytes = 0u;

    if (xrtValueType(Body.Value) != XVALUE_OBJECT) goto done;
    if (Selection) {
        if (xrtValueCount(Body.Value) != 1u || !xrtValueGetString(Selection, &Name) ||
            !MdoConfigSearchProviderParse(Name, &Provider) ||
            (Provider != MDO_SEARCH_MDO && !Current.Search.SecretRefs[Provider][0])) goto done;
    } else {
        if (!Profile || (!Key && !Engine) ||
            xrtValueCount(Body.Value) != 1u + (Key != NULL) + (Engine != NULL) ||
            !xrtValueGetString(Profile, &Name) || !MdoConfigSearchProviderParse(Name, &Provider) ||
            Provider == MDO_SEARCH_MDO) goto done;
        if (Engine && (Provider != MDO_SEARCH_GLM || !xrtValueGetString(Engine, &EngineName) ||
            !MdoConfigSearchGlmEngineValid(EngineName))) goto done;
        if (Key && xrtValueType(Key) != XVALUE_NULL) {
            NewKey = MdoApiModelText(Body.Value, "key", 4096u);
            if (!NewKey) goto done;
            for (const unsigned char* p = (const unsigned char*)NewKey; *p; ++p)
                if (*p < 33u || *p > 126u) goto done;
        }
        if (Key && !NewKey && Provider == Current.Search.Provider) goto done;
    }
    Valid = true;
    Document = xrtValueObject();
    Patch = xrtValueObject();
    Web = xrtValueObject();
    if (!Document || !Patch || !Web) goto done;
    if (Selection && !MdoApiValueSetString(Web, "search_provider", MdoConfigSearchProviderName(Provider)))
        goto done;
    if (Engine && !MdoApiValueSetString(Web, "search_glm_engine", EngineName.Data)) goto done;
    if (Key) {
        Keys = xrtValueObject();
        if (!Keys || (NewKey && !MdoSearchSecretStore(NewKey, Reference)) ||
            !MdoApiValueSetString(Keys, MdoConfigSearchProviderName(Provider), Reference) ||
            !xrtValueObjectSetTake(Web, XRT_STR_LITERAL("search_keys"), &Keys)) goto done;
    }
    if (!xrtValueObjectSetTake(Patch, XRT_STR_LITERAL("web"), &Web) ||
        !xrtValueObjectSetTake(Document, XRT_STR_LITERAL("patch"), &Patch)) goto done;
    Json = MdoApiConfigMergeDocument(MDO_CONFIG_SETTINGS, Document, &Bytes);
    if (Json) Applied = MdoSettingsApply(MDO_CONFIG_SETTINGS, xrtStrViewN(Json, Bytes), Revision, &Result);

done:
    if (!Applied && Reference[0] && Result.Status != MDO_SETTINGS_STATUS_ROLLBACK_FAILED)
        (void)MdoSearchSecretDiscard(Reference);
    xrtFree(Json);
    xrtValueRelease(Document);
    xrtValueRelease(Patch);
    xrtValueRelease(Web);
    xrtValueRelease(Keys);
    MdoApiModelSecretBodyUnit(&Body);
    xrtClearError();
    if (Applied) return MdoApiSettingsResult(Context, "settings", &Result);
    if (!Valid) return MdoApiReplyError(Context, 422u, "search_settings_invalid",
        "Check the selected search provider and its API key. Switch providers before clearing the active key.", NULL);
    if (Result.Status != MDO_SETTINGS_STATUS_OK) return MdoApiSettingsFailure(Context, &Result);
    return MdoApiReplyError(Context, 500u, "credential_save_failed", "Could not save search settings", NULL);
}

/* Included by access.c. The vault reference never leaves the host. On
 * headless systems the only environment name is derived from the app ID. */
static void MdoHookEnvironment(cstr App, char Out[71])
{
    snprintf(Out,71,"env:MDO_WEBHOOK_%s",App);
}

static bool MdoHookConfig(const xvalue* App)
{
    cstr Ref=SdkField(App,"webhook_ref"), Id=SdkField(App,"webhook_id");
    if (!SdkGet(App,"webhook_id")) return !SdkGet(App,"webhook_url") && !SdkGet(App,"webhook_ref");
    char Expected[71];
    MdoHookEnvironment(SdkField(App,"id"),Expected);
    return MdoServiceHexId(Id,32) && MdoServiceWebhookUrl(SdkField(App,"webhook_url"),true) &&
        Ref && (!strcmp(Ref,Expected) || (!strncmp(Ref,"vault:",6) && MdoServiceHexId(Ref+6,64)));
}

static bool MdoHookConfigure(xvalue* Config, const xvalue* Input, uint64 Owner,
    char Secret[102], char Added[71], char Retired[71], MdoOperationFailure* F)
{
    cstr AppId=SdkField(Input,"app_id"), Url=SdkField(Input,"url");
    xvalue* App=MdoAccessFind(Config,"applications",AppId);
    if (!App || MdoServiceNumber(App,"owner")!=Owner) return MdoServiceMissing(F);
    if (!MdoServiceFields(Input,"action revision app_id url allow_loopback environment confirm") ||
        !MdoServiceBool(Input,"confirm") || !Url ||
        (*Url && !MdoServiceWebhookUrl(Url,MdoServiceBool(Input,"allow_loopback"))))
        return MdoServiceInvalid(F,"Confirm a public HTTPS URL or an explicitly allowed local receiver");
    cstr Old=SdkField(App,"webhook_ref");
    if (Old && !strncmp(Old,"vault:",6)) snprintf(Retired,71,"%s",Old);
    if (!*Url) {
        xrtValueObjectRemove(App,XRT_STR_LITERAL("webhook_id"));
        xrtValueObjectRemove(App,XRT_STR_LITERAL("webhook_url"));
        xrtValueObjectRemove(App,XRT_STR_LITERAL("webhook_ref"));
        return true;
    }
    char Id[33], Name[71];
    if (!MdoServiceRandom(Id,16u)) return false;
    if (MdoServiceBool(Input,"environment")) {
        MdoHookEnvironment(AppId,Name);
        char* Value=NULL;
        bool Valid=MdoSecretResolve(xrtStrView(Name),64u,&Value) && MdoServiceHexId(Value,64);
        MdoSecretRelease(&Value);
        if (!Valid) return MdoServiceInvalid(F,"Expected a dedicated 64 digit lowercase hex key in MDO_WEBHOOK_<app_id>");
    } else {
        if (!MdoServiceRandom(Secret,32u) || !MdoSecretStore(Secret,Added))
            return MdoOperationFail(F,503,"credential_save_failed","Use a protected vault or configure the application environment key");
        memcpy(Name,Added,sizeof(Name));
    }
    return SdkPut(App,"webhook_url",Url) && SdkPut(App,"webhook_id",Id) &&
        SdkPut(App,"webhook_ref",Name) && MdoHookConfig(App);
}

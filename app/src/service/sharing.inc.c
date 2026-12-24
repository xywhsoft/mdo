/* An existing personal conversation can grant read access to its projected
 * messages. Write-capable sharing always creates a restricted new session.
 * Only the owner's explicit excerpt crosses that boundary. */
static bool MdoConsentShare(MdoServiceTransaction* T, cstr Id, const xvalue* Input,
    uint64 Version, xvalue* Result, MdoOperationFailure* F)
{
    cstr Mode=SdkField(Input,"mode"), Context=SdkField(Input,"context");
    bool Read=Mode && !strcmp(Mode,"read");
    if (!MdoServiceBool(Input,"confirm") || !Mode ||
        (Read ? SdkGet(Input,"context")!=NULL : ((strcmp(Mode,"control") && strcmp(Mode,"continue")) ||
         !Context || !*Context || strlen(Context)>16384u || !xrtUtf8Valid(xrtStrView(Context),NULL))))
        return MdoServiceInvalid(F,"Confirm read access or provide an approved excerpt of up to 16 KiB");
    const MdoServicePrincipal* P=T->Principal;
    MdoSessionInfo Origin, Info;
    xvalue* Source=MdoServiceBinding(T,"session_id",Id);
    if (MdoServiceReservedSession(Id) &&
        (Read || !MdoServiceBool(Source,"taken") || !MdoServiceSessionVisible(P,Source,&Origin)))
        return MdoServiceMissing(F);
    if (!MdoConsentLoad(P,Id,&Origin)) return MdoServiceMissing(F);
    xvalue* Items=xrtValueObjectGet(T->Sessions,XRT_STR_LITERAL("items"));
    xvalue* Entry=Read ? MdoServiceBinding(T,"local_id",Id) : NULL;
    char Alias[33];
    if (Read && !MdoServiceRandom(Alias,16)) return false;
    if (Read) memcpy(Alias,"5e7a1ce2",8u);
    if (!Entry) {
        if (xrtValueCount(Items)>=8192u)
            return MdoOperationFail(F,409,"session_limit","Application session limit reached");
        if (!xrtValueArrayAppendNew(Items,xrtValueObject())) return false;
        Entry=xrtValueArrayGet(Items,xrtValueCount(Items)-1u);
    }
    if (!Entry) return false;
    if (Read) {
        if (MdoServiceSessionVisible(P,Entry,&Info))
            return MdoOperationFail(F,409,"already_shared","Revoke the previous read grant first");
        if (!SdkPut(Entry,"local_id",Id)) return false;
        Info=Origin;
    }
    else {
        char NewId[33];
        bool Matched=false;
        if (!MdoServiceRandom(NewId,16)) return false;
        memcpy(NewId,MDO_SERVICE_SESSION_PREFIX,sizeof(MDO_SERVICE_SESSION_PREFIX)-1u);
        if (!MdoServiceNativeSession(P,P->Agent,NewId,"Shared session",&Info,&Matched,F) || Matched) return false;
        F->MayHaveExecuted=true;
        if (!SdkPut(Entry,"agent_id",P->Agent) || !SdkPut(Entry,"source_id",Id) || !SdkPutUInt(Entry,"source_created",Origin.CreatedAt) ||
            !SdkPutUInt(Entry,"source_epoch",Origin.AccessEpoch) || !SdkPut(Entry,"context",Context)) return false;
    }
    return SdkPut(Entry,"session_id",Read ? Alias : Info.Id) && SdkPut(Entry,"mode",Mode) &&
        MdoServicePutBool(Entry,"revoked",false) && MdoServicePutBool(Entry,"taken",false) &&
        SdkPutUInt(Entry,"created",Info.CreatedAt) && SdkPutUInt(Entry,"epoch",Info.AccessEpoch) &&
        SdkPutUInt(T->Sessions,"consent_revision",Version+1u) &&
        SdkPut(Result,"session_id",Read ? Alias : Info.Id) &&
        MdoServiceWrite(T->SessionsPath,MDO_SERVICE_SESSIONS_LIMIT,T->Sessions);
}

bool MdoServiceSharedInput(MdoServiceTransaction* T, cstr Session, cstr Run,
    cstr* Prompt, MdoOperationFailure* F)
{
    xvalue* Entry=MdoServiceBinding(T,"session_id",Session);
    cstr Context=SdkField(Entry,"context"), First=SdkField(Entry,"context_run");
    if (!Context || (First && strcmp(First,Run))) return true;
    size_t Size=strlen(Context)+strlen(*Prompt)+128u;
    T->Combined=xrtMalloc(Size);
    if (!T->Combined) return MdoServiceUnavailable(F);
    int N=snprintf(T->Combined,Size,"[Shared context]\n%s\n\n[Request]\n%s",Context,*Prompt);
    if (N<0 || (size_t)N>=Size || !MdoQueueText(xrtStrView(T->Combined),false))
        return MdoServiceInvalid(F,"Combined context and request exceed the prompt limit");
    *Prompt=T->Combined;
    /* Bind the excerpt to the first operation, including its network retries.
     * Never silently prepend it again after compaction or a new user turn. */
    return First || (SdkPut(Entry,"context_run",Run) &&
        MdoServiceWrite(T->SessionsPath,MDO_SERVICE_SESSIONS_LIMIT,T->Sessions));
}

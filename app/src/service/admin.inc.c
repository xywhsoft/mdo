/* Included by access.c. All changes are made on a private clone. A failed
 * write cannot leave an uncommitted credential enabled in memory. */
static bool MdoAccessOwned(const xvalue* App, uint64 Owner)
{
    return App && MdoServiceNumber(App, "owner") == Owner;
}

static bool MdoAccessMissing(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 404u, "resource_not_found", "The resource is not available");
}

static xvalue* MdoAccessView(const xvalue* Config, uint64 Owner)
{
    xvalue* Result = xrtValueObject();
    xvalue* Apps = xrtValueArray(), *Keys = xrtValueArray();
    bool Ok = Result && Apps && Keys &&
        SdkPutUInt(Result, "revision", MdoServiceNumber(Config, "revision")) &&
        SdkPutUInt(Result, "port", MdoServiceNumber(Config, "port")) &&
        SdkPut(Result, "address", SdkField(Config, "address")) &&
        SdkPut(Result, "cidr", SdkField(Config,"cidr") ? SdkField(Config,"cidr") : "") &&
        MdoServicePutBool(Result,"https",MdoServiceBool(Config,"https")) &&
        MdoServicePutBool(Result, "enabled", !g_MdoAccess.Moved && MdoServiceBool(Config, "enabled")) &&
        MdoServicePutBool(Result, "moved", g_MdoAccess.Moved);
    const xvalue* Rows = g_MdoAccess.Moved ? NULL : SdkGet(Config, "applications");
    for (size_t i = 0; Ok && i < xrtValueCount(Rows); ++i) {
        const xvalue* Row = xrtValueArrayGet(Rows, i);
        if (!MdoAccessOwned(Row, Owner)) continue;
        xvalue* Item = xrtValueClone(Row);
        if (Item) xrtValueObjectRemove(Item,XRT_STR_LITERAL("webhook_ref"));
        Ok = Item && xrtValueObjectRemove(Item, XRT_STR_LITERAL("owner")) &&
            xrtValueObjectRemove(Item, XRT_STR_LITERAL("project_created")) &&
            MdoServicePutBool(Item,"capture_git_baseline",MdoAccessCaptureBaseline(Row)) &&
            xrtValueArrayAppend(Apps, Item);
        xrtValueRelease(Item);
    }
    Rows = g_MdoAccess.Moved ? NULL : SdkGet(Config, "keys");
    for (size_t i = 0; Ok && i < xrtValueCount(Rows); ++i) {
        const xvalue* Row = xrtValueArrayGet(Rows, i);
        if (!MdoAccessOwned(MdoAccessFind(Config, "applications", SdkField(Row, "app_id")), Owner)) continue;
        xvalue* Item = xrtValueClone(Row);
        Ok = Item && xrtValueObjectRemove(Item, XRT_STR_LITERAL("digest")) &&
            MdoServicePutBool(Item, "active", MdoAccessKeyLive(Row)) && xrtValueArrayAppend(Keys, Item);
        xrtValueRelease(Item);
    }
    Ok = Ok && xrtValueObjectSet(Result, XRT_STR_LITERAL("applications"), Apps) &&
        xrtValueObjectSet(Result, XRT_STR_LITERAL("keys"), Keys);
    xrtValueRelease(Apps);
    xrtValueRelease(Keys);
    if (Ok) return Result;
    xrtValueRelease(Result);
    return NULL;
}

static bool MdoAccessApp(xvalue* Config, const xvalue* Doc, uint64 Owner, bool Create,
    MdoOperationFailure* Failure)
{
    if (!MdoServiceFields(Doc, "revision action app_id name project_id agent_id agent_ids model_id enabled scopes max_active max_pending requests_per_minute capture_git_baseline"))
        return MdoServiceInvalid(Failure, "Unknown application field");
    xvalue* Apps = xrtValueObjectGet(Config, XRT_STR_LITERAL("applications"));
    xvalue* App = Create ? NULL : MdoAccessFind(Config, "applications", SdkField(Doc, "app_id"));
    if (!Create && !MdoAccessOwned(App, Owner)) return MdoAccessMissing(Failure);
    cstr Name = SdkField(Doc, "name"), Model = SdkField(Doc, "model_id");
    cstr Project = SdkField(Doc, "project_id"), Agent = SdkField(Doc, "agent_id");
    if (!Project && !SdkGet(Doc, "project_id")) Project = Create ? "default" : SdkField(App, "project_id");
    if (!Agent && !SdkGet(Doc, "agent_id")) Agent = Create ? "mdo.default" : SdkField(App, "agent_id");
    if (!Model && !SdkGet(Doc, "model_id") && !Create) Model = SdkField(App, "model_id");
    if (!Name && !SdkGet(Doc, "name") && !Create) Name = SdkField(App, "name");
    const xvalue* Scopes = SdkGet(Doc, "scopes");
    if (!Scopes && !Create) Scopes = SdkGet(App, "scopes");
    bool Capture=Create || MdoAccessCaptureBaseline(App);
    const xvalue* Setting=SdkGet(Doc,"capture_git_baseline");
    if (Setting && !xrtValueGetBool(Setting,&Capture))
        return MdoServiceInvalid(Failure,"Expected a boolean for capture_git_baseline");
    if (MdoAccessMask(Scopes) & MDO_SERVICE_EXECUTE) {
        if (Setting && !Capture) return MdoServiceInvalid(Failure,"Execution requires Git baseline capture");
        Capture=true;
    }
    const xvalue* Agents=SdkGet(Doc,"agent_ids");
    if (!Agents && !Create) Agents=SdkGet(App,"agent_ids");
    uint64 Rate=Create ? MDO_SERVICE_DEFAULT_RPM : MdoServiceNumber(App,"requests_per_minute");
    if (!Rate) Rate=MDO_SERVICE_DEFAULT_RPM;
    uint64 Active = Create ? 2u : MdoServiceNumber(App, "max_active");
    uint64 Pending = Create ? 100u : MdoServiceNumber(App, "max_pending");
    bool Enabled = Create || MdoServiceBool(App, "enabled");
    if (!MdoServiceText(Name, 96) || !MdoServiceText(Model, MDO_SESSION_IDENTITY_CAPACITY-1u) ||
        !MdoServiceText(Project, MDO_PROJECT_ID_CAPACITY-1u) || !MdoAccessAgentList(Agents,Agent,Create || SdkGet(Doc,"agent_id") || SdkGet(Doc,"agent_ids")) ||
        !MdoAccessMask(Scopes) || (Create && SdkGet(Doc, "app_id")) ||
        (!Create && strcmp(Project, SdkField(App, "project_id"))) ||
        (SdkGet(Doc, "enabled") && !xrtValueGetBool(SdkGet(Doc, "enabled"), &Enabled)) ||
        (SdkGet(Doc, "max_active") && !SdkUInt(SdkGet(Doc, "max_active"), &Active)) ||
        (SdkGet(Doc, "max_pending") && !SdkUInt(SdkGet(Doc, "max_pending"), &Pending)) ||
        (SdkGet(Doc,"requests_per_minute") && !SdkUInt(SdkGet(Doc,"requests_per_minute"),&Rate)) ||
        !Rate || Rate>6000u || !Active || Active > 16u || !Pending || Pending > 1000u)
        return MdoServiceInvalid(Failure, "Invalid application name, project, model, agent, scopes or limits");
    if (Create) {
        if (xrtValueCount(Apps) >= MDO_SERVICE_APP_LIMIT)
            return MdoServiceInvalid(Failure, "Application limit reached");
        MdoProjectInfo Info = {.Size = sizeof(Info)};
        xwork_error Error = {0};
        bool Found = false;
        if (!MdoProjectGet(Project, &Info, &Found, &Error) || (!Found && strcmp(Project, "default")))
            return MdoServiceInvalid(Failure, "The project does not exist");
        char Id[33];
        if (!MdoServiceRandom(Id, 16) || !xrtValueArrayAppendNew(Apps, xrtValueObject())) return false;
        App = xrtValueArrayGet(Apps, xrtValueCount(Apps)-1u);
        if (!App || !SdkPut(App, "id", Id) || !SdkPutUInt(App, "owner", Owner) ||
            !SdkPut(App, "project_id", Project) ||
            !SdkPutUInt(App, "project_created", Found ? (uint64)Info.CreatedAt : 0u)) return false;
    }
    bool PolicyChanged=Create || Enabled!=MdoServiceBool(App,"enabled") ||
        strcmp(Model,SdkField(App,"model_id")) || strcmp(Agent,SdkField(App,"agent_id")) ||
        !MdoAccessSameAgents(Agents,SdkGet(App,"agent_ids")) ||
        MdoAccessMask(Scopes)!=MdoAccessMask(SdkGet(App,"scopes"));
    return (!SdkGet(Doc, "scopes") || xrtValueObjectSet(App, XRT_STR_LITERAL("scopes"), Scopes)) &&
        ((!Create && !SdkGet(Doc, "name")) || SdkPut(App, "name", Name)) &&
        ((!Create && !SdkGet(Doc, "model_id")) || SdkPut(App, "model_id", Model)) &&
        ((!Create && !SdkGet(Doc, "agent_id")) || SdkPut(App, "agent_id", Agent)) &&
        (!SdkGet(Doc,"agent_ids") || xrtValueObjectSet(App,XRT_STR_LITERAL("agent_ids"),Agents)) &&
        SdkPutUInt(App,"requests_per_minute",Rate) &&
        SdkPutUInt(App, "max_active", Active) && SdkPutUInt(App, "max_pending", Pending) &&
        MdoServicePutBool(App,"capture_git_baseline",Capture) &&
        MdoServicePutBool(App, "enabled", Enabled) &&
        SdkPutUInt(App, "policy", MdoServiceNumber(App, "policy") + (PolicyChanged ? 1u : 0u));
}

static bool MdoAccessKey(xvalue* Config, const xvalue* Doc, uint64 Owner, cstr Action,
    char Plain[102], MdoOperationFailure* Failure)
{
    bool Rotate = !strcmp(Action, "rotate_key"), Revoke = !strcmp(Action, "revoke_key");
    if (!MdoServiceFields(Doc, Revoke ? "action revision key_id" : Rotate ?
        "action revision key_id name expires_at scopes overlap_seconds" :
        "action revision app_id name expires_at scopes"))
        return MdoServiceInvalid(Failure, "Unknown key field");
    xvalue* Old = Rotate || Revoke ? MdoAccessFind(Config, "keys", SdkField(Doc, "key_id")) : NULL;
    cstr AppId = SdkField(Rotate || Revoke ? Old : Doc, "app_id");
    const xvalue* App = MdoAccessFind(Config, "applications", AppId);
    if (!MdoAccessOwned(App, Owner)) return MdoAccessMissing(Failure);
    if (Revoke) return MdoServicePutBool(Old, "revoked", true);
    xvalue* Keys = xrtValueObjectGet(Config, XRT_STR_LITERAL("keys"));
    if (xrtValueCount(Keys) >= MDO_SERVICE_KEY_LIMIT)
        return MdoServiceInvalid(Failure, "Key limit reached");
    cstr Name = SdkField(Doc, "name");
    if (!SdkGet(Doc, "name") && Rotate) Name = SdkField(Old, "name");
    const xvalue* Scopes = SdkGet(Doc, "scopes");
    if (!Scopes) Scopes = SdkGet(Rotate ? Old : App, "scopes");
    uint32 Mask = MdoAccessMask(Scopes);
    uint64 Now = (uint64)MdoUtcUs()/1000000u, Expiry = 0u, Overlap = 0u;
    if (!Rotate && (Mask&MDO_SERVICE_EXECUTE) && !SdkGet(Doc,"scopes"))
        return MdoServiceInvalid(Failure,"Specify key scopes explicitly for an execution-enabled application");
    if (!MdoServiceText(Name, 96u) || !Mask || (Mask & ~MdoAccessMask(SdkGet(App,"scopes"))) ||
        (SdkGet(Doc, "expires_at") && !SdkUInt(SdkGet(Doc, "expires_at"), &Expiry)) ||
        (Expiry && (Expiry <= Now || Expiry > UINT64_C(253402300799))) ||
        (SdkGet(Doc, "overlap_seconds") && !SdkUInt(SdkGet(Doc, "overlap_seconds"), &Overlap)) ||
        Overlap > 604800u || (Rotate && !MdoAccessKeyLive(Old)))
        return MdoServiceInvalid(Failure, "Invalid key name, scopes, expiry or rotation window");
    if (Rotate) {
        uint64 Original = MdoServiceNumber(Old, "expires_at");
        if (!SdkGet(Doc, "expires_at")) Expiry = Original;
        if (!Overlap) {
            if (!MdoServicePutBool(Old, "revoked", true)) return false;
        } else if ((!Original || Original > Now + Overlap) && !SdkPutUInt(Old,"expires_at",Now+Overlap))
            return false;
    }
    char Id[33], Digest[65];
    if (!MdoServiceRandom(Id, 16)) return false;
    snprintf(Plain, 38u, "mdo_%s_", Id);
    if (!MdoServiceRandom(Plain+37, 32) || !MdoServiceDigest(Plain, 101u, Digest)) return false;
    xvalue* Key = xrtValueObject();
    bool Ok = Key && SdkPut(Key, "id", Id) && SdkPut(Key, "app_id", AppId) &&
        SdkPut(Key, "name", Name) && SdkPut(Key, "digest", Digest) &&
        xrtValueObjectSet(Key, XRT_STR_LITERAL("scopes"), Scopes) &&
        MdoServicePutBool(Key, "revoked", false) &&
        SdkPutUInt(Key, "created_at", Now) && SdkPutUInt(Key, "expires_at", Expiry) &&
        SdkPutUInt(Key, "last_used_at", 0u) && xrtValueArrayAppend(Keys, Key);
    xrtValueRelease(Key);
    xrtSecureZero(Digest, sizeof(Digest));
    return Ok;
}

/* Snapshot the owner and current app revision. Do not hold the settings
 * mutex when entering the application stripe or session storage. */
bool MdoServiceLocalApp(cstr Id, uint64 Revision, MdoServicePrincipal* P, MdoOperationFailure* F)
{
    uint64 Owner=MdoAccountMemberIdentity();
    if (!MdoServiceHexId(Id,32)) return MdoServiceInvalid(F,"Specify the application");
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return MdoServiceUnavailable(F);
    xvalue* Config=g_MdoAccess.Config;
    const xvalue* App=Config ? MdoAccessFind(Config,"applications",Id) : NULL;
    bool Ok=App && !g_MdoAccess.Moved && MdoServiceNumber(App,"owner")==Owner;
    if (!Ok) MdoServiceMissing(F);
    else if (!Revision || Revision!=MdoServiceNumber(Config,"revision"))
        Ok=MdoOperationFail(F,409,"service_revision_conflict","Reload the service settings");
    if (Ok) {
        memset(P,0,sizeof(*P));
        P->Owner=Owner;
        P->Policy=Revision;
        cstr Hook=SdkField(App,"webhook_id");
        if (Hook) memcpy(P->Webhook,Hook,33);
        P->ProjectCreated=MdoServiceNumber(App,"project_created");
        memcpy(P->Application,Id,33);
        snprintf(P->Project,sizeof(P->Project),"%s",SdkField(App,"project_id"));
        snprintf(P->Model,sizeof(P->Model),"%s",SdkField(App,"model_id"));
        MdoAccessAgents(App,P);
    }
    xrtMutexUnlock(g_MdoAccess.Lock);
    return Ok;
}

static bool MdoServiceControl(const xvalue* Input, cstr Action, xvalue** Result, MdoOperationFailure* F)
{
    bool All=!strcmp(Action,"stop_all"), List=!strcmp(Action,"pending");
    cstr Run=SdkField(Input,"run_id"), App=SdkField(Input,"app_id");
    uint64 Revision=MdoServiceNumber(Input,"revision"), Changed=0, Failed=0;
    if (!MdoServiceFields(Input,All ? "action revision confirm" : List ? "action revision app_id" :
        "action revision app_id run_id confirm") || (!List && !MdoServiceBool(Input,"confirm")) ||
        (!List && !All && !MdoServiceHexId(Run,32))) return MdoServiceInvalid(F,"Confirm the operation");
    *Result=xrtValueObject();
    xvalue* Rows=xrtValueArray();
    bool Ok=Rows && *Result;
    if (All && Ok) {
        xvalue* Snapshot=NULL;
        Ok=MdoServiceAdmin(NULL,&Snapshot,F);
        if (Ok && MdoServiceNumber(Snapshot,"revision")!=Revision)
            Ok=MdoOperationFail(F,409,"service_revision_conflict","Reload service settings");
        const xvalue* Apps=SdkGet(Snapshot,"applications");
        for (size_t i=0; Ok && i<xrtValueCount(Apps); ++i) {
            cstr Id=SdkField(xrtValueArrayGet(Apps,i),"id");
            MdoOperationFailure Error={0};
            uint64 Before=Changed;
            if (!MdoServiceLocalJobs(Id,Revision,NULL,Action,Rows,&Changed,&Error)) ++Failed;
            if (Changed!=Before) MdoAuditLocal(Id,Action,NULL,NULL);
        }
        xrtValueRelease(Snapshot);
    } else if (Ok) {
        Ok=MdoServiceLocalJobs(App,Revision,Run,Action,Rows,&Changed,F);
        if (Ok && !List) MdoAuditLocal(App,Action,NULL,NULL);
    }
    Ok=Ok && SdkPutUInt(*Result,"changed",Changed) && SdkPutUInt(*Result,"failed_apps",Failed) &&
        xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),Rows);
    xrtValueRelease(Rows);
    if (!Ok) {
        xrtValueRelease(*Result);
        *Result=NULL;
        if (!F->Status) MdoServiceUnavailable(F);
    }
    return Ok;
}

bool MdoServiceAdmin(const xvalue* Input, xvalue** Result, MdoOperationFailure* Failure)
{
    uint64 Owner = MdoAccountMemberIdentity();
    *Result = NULL;
    cstr Action = Input ? SdkField(Input, "action") : NULL;
    if (Action && (!strcmp(Action,"pending") || !strcmp(Action,"resume_job") ||
        !strcmp(Action,"stop_job") || !strcmp(Action,"stop_all")))
        return MdoServiceControl(Input,Action,Result,Failure);
    if (Action && (!strcmp(Action,"deliveries") || !strcmp(Action,"redeliver"))) {
        bool Ok=MdoServiceDeliveries(Input,Result,Failure);
        if (Ok && !strcmp(Action,"redeliver")) MdoAuditLocal(SdkField(Input,"app_id"),Action,NULL,NULL);
        return Ok;
    }
    if (Action && !strcmp(Action,"audit")) return MdoAuditRecent(Input,Result,Failure);
    if (Action && (!strcmp(Action,"bindings") || !strcmp(Action,"takeover") ||
        !strcmp(Action,"handback") || !strcmp(Action,"share") || !strcmp(Action,"unshare")))
    {
        bool Changed=MdoServiceConsent(Input,Result,Failure);
        if (Changed && strcmp(Action,"bindings"))
            MdoAuditLocal(SdkField(Input,"app_id"),Action,NULL,SdkField(Input,"session_id"));
        return Changed;
    }
    if (Input && !Action) return MdoServiceInvalid(Failure, "Missing management action");
    if (!g_MdoAccess.Lock || !xrtMutexLock(g_MdoAccess.Lock)) return MdoServiceUnavailable(Failure);
    char AuditApp[33]={0}, AuditKey[33]={0};
    MdoServiceServer* Candidate = NULL;
    bool Switch = false;
    xvalue* Current = g_MdoAccess.Config;
    xvalue* Next = NULL;
    char Plain[102] = {0}, Added[71]={0}, Retired[71]={0};
    bool Saved=false, Recheck=false;
    bool Ok = false;
    if (!Current) goto done;
    if (!Input) {
        *Result = MdoAccessView(Current, Owner);
        Ok = *Result != NULL;
        goto done;
    }
    bool Reset=g_MdoAccess.Moved && !strcmp(Action,"reset_after_move") &&
        MdoServiceFields(Input,"revision action confirm") && MdoServiceBool(Input,"confirm");
    if (g_MdoAccess.Moved && !Reset) {
        MdoOperationFail(Failure, 409u, "service_moved", "Service access must be reset after moving Home");
        goto done;
    }
    uint64 Revision = MdoServiceNumber(Current, "revision");
    if (MdoServiceNumber(Input, "revision") != Revision) {
        MdoOperationFail(Failure, 409u, "service_revision_conflict", "Reload the latest service settings");
        goto done;
    }
    Next = Reset ? MdoAccessDefault() : xrtValueDeepClone(Current);
    if (!Next) goto done;
    if (Reset) Ok=true;
    else if (!strcmp(Action,"webhook"))
        Ok=MdoHookConfigure(Next,Input,Owner,Plain,Added,Retired,Failure) && MdoHookStart();
    else if (!strcmp(Action,"create_app") || !strcmp(Action,"update_app"))
        Ok = MdoAccessApp(Next, Input, Owner, !strcmp(Action,"create_app"), Failure);
    else if (!strcmp(Action,"issue_key") || !strcmp(Action,"rotate_key") || !strcmp(Action,"revoke_key"))
        Ok = MdoAccessKey(Next, Input, Owner, Action, Plain, Failure);
    else if (!strcmp(Action, "configure")) {
        uint64 Port = 0u;
        bool Enabled = false;
        if (!MdoServiceFields(Input, "revision action enabled port address https cidr") ||
            !xrtValueGetBool(SdkGet(Input, "enabled"), &Enabled) ||
            !SdkUInt(SdkGet(Input, "port"), &Port) || !Port || Port > 65535u) {
            MdoServiceInvalid(Failure, "Expected enabled and a port in 1..65535");
            goto done;
        }
        cstr Previous=SdkField(Current,"cidr");
        if (!Previous) Previous="";
        cstr Address=SdkGet(Input,"address") ? SdkField(Input,"address") : SdkField(Current,"address");
        cstr Cidr=SdkGet(Input,"cidr") ? SdkField(Input,"cidr") : Previous;
        bool Https=MdoServiceBool(Current,"https");
        if (!MdoServiceText(Address,64u) || !Cidr || strlen(Cidr)>68u ||
            (SdkGet(Input,"https") && !xrtValueGetBool(SdkGet(Input,"https"),&Https)) ||
            !SdkPut(Next,"address",Address) || !SdkPut(Next,"cidr",Cidr) ||
            !MdoServicePutBool(Next,"https",Https) || !SdkPutUInt(Next,"port",Port) ||
            !MdoServicePutBool(Next,"enabled",Enabled) || !MdoServiceNetworkValid(Next)) {
            MdoServiceInvalid(Failure,"Select loopback or a private interface with HTTPS and an allowed CIDR");
            goto done;
        }
        if (!Enabled && MdoServiceBool(Current,"enabled") && !SdkPutUInt(Next,"dispatch",Revision+1u)) goto done;
        Switch = Enabled != MdoServiceBool(Current, "enabled") || g_MdoAccess.StartupError ||
            Port != MdoServiceNumber(Current, "port") || Https!=MdoServiceBool(Current,"https") ||
            strcmp(Cidr,Previous) || strcmp(Address,SdkField(Current,"address"));
        if (Switch && Enabled && !(Candidate = MdoServicePrepare(g_MdoAccess.Engine, Next))) {
            MdoOperationFail(Failure, 409u, "listen_failed", "Could not bind the requested service port");
            goto done;
        }
        Ok = true;
    } else MdoServiceInvalid(Failure, "Unknown service action");
    if (!Ok) goto done;
    Ok = MdoAccessBind(Next,Reset || Revision==1u) &&
        SdkPutUInt(Next, "revision", Revision+1u) && MdoAccessValid(Next) &&
        (*Result = MdoAccessView(Next, Owner)) && (!Reset || MdoServicePutBool(*Result,"moved",false)) &&
        (!Plain[0] || SdkPut(*Result, "secret", Plain)) &&
        MdoServiceWrite(MDO_SERVICE_ACCESS_PATH, MDO_SERVICE_ACCESS_LIMIT, Next);
    if (Ok) {
        if (Reset) {
            g_MdoAccess.Moved=false;
            memset(g_MdoAccess.Buckets,0,sizeof(g_MdoAccess.Buckets));
        }
        if (!Reset && strcmp(Action,"configure")) {
            cstr AppId=SdkField(Input,"app_id"), KeyId=SdkField(Input,"key_id");
            if (!AppId && KeyId) AppId=SdkField(MdoAccessFind(Next,"keys",KeyId),"app_id");
            if (!strcmp(Action,"create_app")) {
                const xvalue* Apps=SdkGet(Next,"applications");
                AppId=SdkField(xrtValueArrayGet(Apps,xrtValueCount(Apps)-1u),"id");
            }
            if (AppId) memcpy(AuditApp,AppId,33);
            /* Display and quota edits do not invalidate a running grant.
             * Avoid cancelling a healthy job on an unrelated read error. */
            Recheck=!strcmp(Action,"revoke_key") || !strcmp(Action,"rotate_key") ||
                (!strcmp(Action,"update_app") &&
                 MdoServiceNumber(MdoAccessFind(Current,"applications",AppId),"policy")!=
                 MdoServiceNumber(MdoAccessFind(Next,"applications",AppId),"policy"));
            if (KeyId) memcpy(AuditKey,KeyId,33);
            else if (Plain[0] && !strcmp(Action,"issue_key")) memcpy(AuditKey,Plain+4,32);
        }
        Saved=true;
        g_MdoAccess.Config = Next;
        Next = NULL;
        xrtValueRelease(Current);
        if (Switch) {
            MdoServicePublish(Candidate);
            Candidate = NULL;
            g_MdoAccess.StartupError = false;
        }
    }
done:
    if (Candidate) MdoServiceDiscard(Candidate);
    if (Ok) Ok = MdoServiceServerView(*Result, g_MdoAccess.StartupError);
    xrtSecureZero(Plain, sizeof(Plain));
    xrtValueRelease(Next);
    xrtMutexUnlock(g_MdoAccess.Lock);
    if (Saved && Retired[0]) (void)MdoSecretDiscard(Retired);
    if (!Saved && Added[0]) (void)MdoSecretDiscard(Added);
    if (AuditApp[0]) {
        MdoAuditLocal(AuditApp,Action,AuditKey,NULL);
        if (Recheck) MdoServiceRecheckRuns(AuditApp);
    }
    if (!Ok) {
        xrtValueRelease(*Result);
        *Result = NULL;
        if (!Failure->Status) MdoServiceUnavailable(Failure);
    }
    return Ok;
}

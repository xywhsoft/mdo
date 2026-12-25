/* Local connector only. A reset needs a new interactive sign-in by the
 * original owner after begin_reset; token refresh and restore never count. */
cstr MdoRemotePasswordChange(const xvalue* Body)
{
    cstr action=MdoAccountText(Body,"action",16);
    cstr password=MdoAccountText(Body,"password",512);
    cstr current=MdoAccountText(Body,"current_password",512);
    bool set=action && !strcmp(action,"set"), remove=action && !strcmp(action,"remove");
    bool begin=action && !strcmp(action,"begin_reset"), reset=action && !strcmp(action,"reset");
    if ((!set && !remove && !begin && !reset) || (set && !MdoRemotePasswordValid(password))) return "password_invalid";
    MdoAccountLease lease={0};
    if (!g_MdoRemote.Lock || !MdoAccountAcquireService(NULL,&lease)) return "remote_login_required";
    xrtMutexLock(g_MdoAccount.Lock);
    uint64 login=g_MdoAccount.InteractiveLogin;
    xrtMutexUnlock(g_MdoAccount.Lock);
    xrtMutexLock(g_MdoRemote.Lock);
    MdoRemoteConfig next=g_MdoRemote.Config;
    MdoRemoteVerifier old=g_MdoRemote.Verifier, keys={0};
    uint64 epoch=g_MdoRemote.Epoch;
    bool exists=next.PasswordRef[0]!=0;
    cstr error=NULL;
    if (g_MdoRemote.Stopping || g_MdoRemote.Busy || g_MdoRemote.Pending.Action || g_MdoRemote.PasswordBusy)
        error="password_busy";
    else if (g_MdoRemote.ConfigInvalid || (g_MdoRemote.PasswordInvalid && !reset && !begin))
        error="password_storage_failed";
    else if ((!exists && !set) || xrtValueCount(Body)!=1u+(set?1u:0u)+(exists && (set||remove)?1u:0u))
        error="password_invalid";
    else if (begin || reset) {
        if (next.PasswordOwner!=lease.MemberId) error="password_owner_required";
        else if (begin) {
            g_MdoRemote.ResetAfter=login;
            g_MdoRemote.ResetUntil=MdoDeadlineAfterUs(180000000u);
        } else if (!g_MdoRemote.ResetUntil || MdoDeadlineExpired(g_MdoRemote.ResetUntil) ||
                   login<=g_MdoRemote.ResetAfter) error="password_login_required";
    }
    if (error || begin) goto done;
    g_MdoRemote.PasswordBusy=true;
    xrtMutexUnlock(g_MdoRemote.Lock);
    /* PBKDF2 and sealing must never block the socket owner's mutex. */
    if (exists && !reset) {
        strcpy(keys.Salt,old.Salt);
        if (!MdoRemoteDerive(current,&keys,false) || !xrtConstTimeEqual(keys.Stored,old.Stored,32))
            error="password_incorrect";
    }
    next.PasswordOwner=set?lease.MemberId:0;
    next.PasswordRef[0]=0;
    if (!error && set && (!xsCredentialProtectionAvailable() || !MdoRemoteDerive(password,&keys,true) ||
        !MdoAccountRandom(next.PasswordRef) || !MdoRemoteVerifierWrite(&next,&keys))) error="password_storage_failed";
    xrtMutexLock(g_MdoRemote.Lock);
    g_MdoRemote.PasswordBusy=false;
    if (!error && (g_MdoRemote.Stopping || epoch!=g_MdoRemote.Epoch || xrtCancelRequested(lease.Cancel)))
        error="password_busy";
    /* Reset leaves the device offline until an explicit enable. */
    if (reset) next.AllowRemote=false;
    if (!error && !MdoRemoteConfigSave(&next)) error="password_storage_failed";
    if (error) MdoRemoteVerifierRemove(next.PasswordRef);
    else {
        char previous[65]; strcpy(previous,g_MdoRemote.Config.PasswordRef);
        g_MdoRemote.Config=next; g_MdoRemote.PasswordInvalid=false;
        xrtSecureZero(&g_MdoRemote.Verifier,sizeof(g_MdoRemote.Verifier));
        if (set) g_MdoRemote.Verifier=keys;
        g_MdoRemote.ResetUntil=0;
        ++g_MdoRemote.Epoch;
        xrtSecureZero(g_MdoRemote.InstallProof,sizeof(g_MdoRemote.InstallProof));
        xrtCancelRequest(g_MdoRemote.ConnectionCancel);
        g_MdoRemote.Stage=next.AllowRemote?"connecting":"disabled";
        g_MdoRemote.Error="";
        MdoRemoteChangedLocked();
        MdoRemoteVerifierRemove(previous);
    }
done:
    xrtMutexUnlock(g_MdoRemote.Lock);
    xrtSecureZero(&old,sizeof(old)); xrtSecureZero(&keys,sizeof(keys));
    MdoAccountRelease(&lease);
    return error;
}

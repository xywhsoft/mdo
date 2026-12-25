/* The single outgoing worker publishes a challenge only on the task detail
 * read. Proofs go straight to the live RPC, never into a task or queue. */
static void MdoDtAuthClear(void)
{
    xrtValueRelease(g_MdoDt.Challenge); g_MdoDt.Challenge=NULL;
    xrtValueRelease(g_MdoDt.Proof); g_MdoDt.Proof=NULL;
    xrtSecureZero(g_MdoDt.Expected,sizeof(g_MdoDt.Expected)); g_MdoDt.AuthCancelled=false;
    g_MdoDt.AuthUnseenUntil=0;
}
static bool MdoDtChallenge(MdoDtRpc* Rpc,const xvalue* Value)
{
    cstr device=MdoAccountText(Value,"device_id",32),peer=MdoAccountText(Value,"peer_id",32);
    cstr runtime=MdoAccountText(Value,"runtime_id",32),owner=MdoAccountText(Value,"owner_id",20);
    cstr mode=MdoAccountText(Value,"mode",16);
    char expected[24]; snprintf(expected,sizeof(expected),"%llu",(unsigned long long)Rpc->Lease.MemberId);
    if (Rpc->Verified || !device || strcmp(device,Rpc->Device) || !peer || strcmp(peer,Rpc->Peer) ||
        !MdoDtId(runtime) || !owner || strcmp(owner,expected) || !mode || strcmp(mode,"control") ||
        !MdoAccountHex(MdoAccountText(Value,"nonce",64),64) ||
        (Rpc->AuthUntil && (!Rpc->Expected[0] || strcmp(Rpc->AuthRuntime,runtime)))) return false;
    if (!Rpc->AuthUntil) Rpc->AuthUntil=MdoDeadlineAfterUs(175000000u);
    strcpy(Rpc->AuthRuntime,runtime); Rpc->Expected[0]=0;
    /* A cancelled/expired interactive wait pauses only this job. */
    Rpc->Status=403u; strcpy(Rpc->ErrorCode,"transfer_password_required");
    xrtMutexLock(g_MdoDt.Lock);
    MdoDtAuthClear();
    g_MdoDt.Challenge=xrtValueClone(Value);
    /* A background transfer with no panel to answer must not occupy the
     * only outgoing worker for the entire interactive timeout. */
    g_MdoDt.AuthUnseenUntil=MdoDeadlineAfterUs(10000000u);
    bool ok=g_MdoDt.Challenge!=NULL;
    xrtMutexUnlock(g_MdoDt.Lock);
    return ok;
}
static bool MdoDtAuthReply(cstr Id,const xvalue* Body,bool Skip)
{
    cstr nonce=MdoAccountText(g_MdoDt.Challenge,"nonce",64);
    cstr provided=MdoAccountText(Body,"nonce",64);
    if (strcmp(Id,g_MdoDt.Active) || !nonce || !provided || strcmp(nonce,provided) ||
        g_MdoDt.Proof || g_MdoDt.AuthCancelled) return false;
    if (Skip) { g_MdoDt.AuthCancelled=true; return true; }
    cstr client=MdoAccountText(Body,"client_nonce",64),proof=MdoAccountText(Body,"proof",64);
    cstr resume=MdoAccountText(Body,"resume",64),signature=MdoAccountText(Body,"expected",64);
    if (!MdoAccountHex(client,64) || !MdoAccountHex(proof,64) || !MdoAccountHex(signature,64) ||
        !resume || (*resume && !MdoAccountHex(resume,64))) return false;
    xvalue* v=xrtValueObject();
    if (!v || !MdoAccountSetString(v,"type","password_proof") || !MdoAccountSetString(v,"nonce",nonce) ||
        !MdoAccountSetString(v,"client_nonce",client) || !MdoAccountSetString(v,"proof",proof) ||
        !MdoAccountSetString(v,"transfer",Id) || !MdoAccountSetString(v,"resume",resume)) {
        xrtValueRelease(v); return false;
    }
    strcpy(g_MdoDt.Expected,signature); g_MdoDt.Proof=v;
    return true;
}
static bool MdoDtSendProof(MdoDtRpc* Rpc)
{
    if (Rpc->Expected[0]) return true;
    xrtMutexLock(g_MdoDt.Lock);
    xvalue* proof=g_MdoDt.Proof;
    bool ok=!g_MdoDt.AuthCancelled &&
        (proof || !g_MdoDt.AuthUnseenUntil || !MdoDeadlineExpired(g_MdoDt.AuthUnseenUntil));
    if (proof) {
        strcpy(Rpc->Expected,g_MdoDt.Expected);
        g_MdoDt.Proof=NULL; MdoDtAuthClear();
    }
    xrtMutexUnlock(g_MdoDt.Lock);
    if (!ok) { xrtValueRelease(proof); return false; }
    return !proof || MdoDtRpcText(Rpc,proof);
}

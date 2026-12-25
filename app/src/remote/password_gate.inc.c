/* Only the device socket worker touches this state. No peer, LAN grant or
 * rendezvous offer exists in the bridge before successful authentication.
 * All slots are bounded and tied to the device's permission generation. */
#define MDO_AUTH_PEERS 4
#define MDO_AUTH_GRANTS 16
typedef struct MdoAuthPeer {
    char Id[33], Nonce[65];
    uint64 Until;
    bool View, Open;
} MdoAuthPeer;
typedef struct MdoAuthGrant {
    char Id[65], Peer[33], Transfer[33];
    uint8 Key[32];
    uint64 Until;
    bool View;
} MdoAuthGrant;
typedef struct MdoAuthGate {
    MdoRemoteVerifier Keys;
    MdoAuthPeer Peers[MDO_AUTH_PEERS];
    MdoAuthGrant Grants[MDO_AUTH_GRANTS];
    uint64 Epoch, Member, Blocked;
    unsigned Failures;
} MdoAuthGate;

static MdoAuthPeer* MdoAuthFind(MdoAuthGate* Gate,cstr Peer)
{
    for (size_t i=0;i<MDO_AUTH_PEERS;i++) if (!strcmp(Gate->Peers[i].Id,Peer)) return &Gate->Peers[i];
    return NULL;
}
static void MdoAuthClose(MdoAuthGate* Gate,cstr Peer)
{
    for (size_t i=0;i<MDO_AUTH_PEERS;i++) {
        MdoAuthPeer* p=&Gate->Peers[i];
        if (p->Id[0] && (!Peer || !strcmp(p->Id,Peer))) xrtSecureZero(p,sizeof(*p));
    }
    for (size_t i=0;i<MDO_AUTH_GRANTS;i++) {
        MdoAuthGrant* g=&Gate->Grants[i];
        if (g->Peer[0] && (!Peer || !strcmp(g->Peer,Peer))) {
            g->Peer[0]=0;
            g->Until=MdoDeadlineAfterUs(60000000u);
        }
    }
}
static bool MdoAuthEmit(MdoRemoteSocket* Socket,cstr Peer,xvalue* Value)
{
    uint8 packet[1045]; size_t n=0,size=0;
    char* text=xrtJsonStringify(Value,false,&size);
    memcpy(packet,"MDR1",4); packet[20]=1;
    bool ok=text && size<=1024 && xrtHexDecode(xrtStrView(Peer),packet+4,16,&n,0) && n==16;
    if (ok) {
        memcpy(packet+21,text,size);
        ok=MdoRemoteSocketSend(Socket,true,(xbytesview){packet,size+21});
    }
    if (text) xrtSecureZero(text,size);
    xrtFree(text); xrtSecureZero(packet,sizeof(packet)); return ok;
}
static bool MdoAuthChallenge(MdoAuthGate* Gate,MdoAuthPeer* Peer,MdoRemoteSocket* Socket,
    cstr Device,cstr Runtime,cstr Error)
{
    char owner[24]; snprintf(owner,sizeof(owner),"%llu",(unsigned long long)Gate->Member);
    uint64 now=MdoMonotonicUs();
    uint64 wait=Gate->Blocked>now?(Gate->Blocked-now+999999u)/1000000u:0;
    xvalue* v=xrtValueObject();
    bool ok=v && MdoAccountRandom(Peer->Nonce) &&
        MdoAccountSetString(v,"type","password_required") &&
        MdoAccountSetString(v,"mechanism","SCRAM-SHA-256") &&
        MdoAccountSetString(v,"device_id",Device) && MdoAccountSetString(v,"owner_id",owner) &&
        MdoAccountSetString(v,"runtime_id",Runtime) && MdoAccountSetString(v,"peer_id",Peer->Id) &&
        MdoAccountSetString(v,"mode",Peer->View?"view":"control") &&
        MdoAccountSetString(v,"nonce",Peer->Nonce) && MdoAccountSetString(v,"salt",Gate->Keys.Salt) &&
        MdoAccountSetUInt(v,"iterations",MDO_SCRAM_ITERATIONS) && MdoAccountSetUInt(v,"retry_after",wait) &&
        MdoAccountSetString(v,"error",Error) && MdoAuthEmit(Socket,Peer->Id,v);
    xrtValueRelease(v); return ok;
}
static bool MdoAuthOpen(MdoAuthGate* Gate,cstr Id,bool View,MdoRemoteSocket* Socket,cstr Device,cstr Runtime)
{
    if (MdoAuthFind(Gate,Id)) return true;
    for (size_t i=0;i<MDO_AUTH_PEERS;i++) {
        MdoAuthPeer* p=&Gate->Peers[i];
        if (p->Id[0]) continue;
        strcpy(p->Id,Id); p->View=View; p->Until=MdoDeadlineAfterUs(180000000u);
        return MdoAuthChallenge(Gate,p,Socket,Device,Runtime,"");
    }
    return true;
}
static MdoAuthGrant* MdoAuthLookup(MdoAuthGate* Gate,cstr Id)
{
    MdoAuthGrant* freeSlot=NULL;
    for (size_t i=0;i<MDO_AUTH_GRANTS;i++) {
        MdoAuthGrant* g=&Gate->Grants[i];
        if (g->Id[0] && !g->Peer[0] && MdoDeadlineExpired(g->Until)) xrtSecureZero(g,sizeof(*g));
        if (Id && g->Id[0] && !strcmp(g->Id,Id)) return g;
        if (!g->Peer[0] && (!freeSlot || g->Until<freeSlot->Until)) freeSlot=g;
    }
    return Id?NULL:freeSlot;
}
/* SCRAM AuthMessage (RFC 5802 / 7677). The JSON challenge supplies the
 * server suffix in advance. All variable identity fields are hex or decimal.
 * A resume key is a single-use, domain-separated session secret. */
static bool MdoAuthVerify(MdoAuthGate* Gate,MdoAuthPeer* Peer,cstr Device,cstr Runtime,
    cstr Client,cstr Proof,cstr Transfer,MdoAuthGrant* Resume,char Signature[65])
{
    char message[640];
    int n=snprintf(message,sizeof(message),
        "n=%llu.%s.%s.%s.%s.%s.%s,r=%s,r=%s%s,s=%s,i=%u,c=biws,r=%s%s",
        (unsigned long long)Gate->Member,Device,Runtime,Peer->Id,Peer->View?"view":"control",
        Transfer,Resume?Resume->Id:"",Client,Client,Peer->Nonce,Gate->Keys.Salt,MDO_SCRAM_ITERATIONS,Client,Peer->Nonce);
    uint8 signature[32],client[32],check[32],next[32];
    MdoRemoteVerifier keys=Gate->Keys;
    bool ok=n>0 && n<(int)sizeof(message) && MdoRemoteDigestRead(Proof,client);
    if (ok && Resume) ok=xrtHmacSha256(Resume->Key,32,"Client Key",10,check) &&
        xrtSha256(check,32,keys.Stored) && xrtHmacSha256(Resume->Key,32,"Server Key",10,keys.Server);
    ok=ok && xrtHmacSha256(keys.Stored,32,message,(size_t)n,signature);
    if (ok) {
        for (size_t i=0;i<32;i++) client[i]^=signature[i];
        ok=xrtSha256(client,32,check) && xrtConstTimeEqual(keys.Stored,check,32) &&
            xrtHmacSha256(keys.Server,32,message,(size_t)n,signature) && MdoRemoteDigestText(signature,Signature);
    }
    if (ok) {
        /* The server signature is public. Derive a distinct secret from
         * ServerKey and the signed transcript for the next connection. */
        char label[96]; int len=snprintf(label,sizeof(label),"mdo.resume.v1.%s",Signature);
        MdoAuthGrant* grant=Resume?Resume:MdoAuthLookup(Gate,NULL);
        ok=grant && len>0 && len<(int)sizeof(label) && xrtHmacSha256(keys.Server,32,label,(size_t)len,next);
        if (ok) {
            xrtSecureZero(grant,sizeof(*grant));
            strcpy(grant->Id,Client); strcpy(grant->Peer,Peer->Id); strcpy(grant->Transfer,Transfer);
            grant->View=Peer->View; memcpy(grant->Key,next,32);
        }
    }
    xrtSecureZero(&keys,sizeof(keys)); xrtSecureZero(client,32); xrtSecureZero(check,32);
    xrtSecureZero(signature,32); xrtSecureZero(next,32); return ok;
}
static bool MdoAuthInput(MdoAuthGate* Gate,MdoAuthPeer* Peer,MdoRemoteSocket* Socket,
    MdoRemoteBridge* Bridge,cstr Device,xcancel* Cancel,xbytesview Message)
{
    if (Message.Size>1024 || MdoDeadlineExpired(Peer->Until) || xrtCancelRequested(Cancel)) return true;
    xjsonreadconfig limits; xrtJsonReadConfigInit(&limits);
    limits.MaxInputBytes=1024; limits.MaxDepth=2; limits.MaxValues=10; limits.MaxStringBytes=64;
    xvalue* v=xrtJsonRead(xrtStrViewN((cstr)Message.Data,Message.Size),&limits);
    cstr type=MdoAccountText(v,"type",32),nonce=MdoAccountText(v,"nonce",64);
    cstr client=MdoAccountText(v,"client_nonce",64),proof=MdoAccountText(v,"proof",64);
    cstr transfer=MdoAccountText(v,"transfer",32),resume=MdoAccountText(v,"resume",64);
    cstr runtime=MdoRemoteBridgeRuntime(Bridge);
    bool ok=true;
    if (!type || strcmp(type,"password_proof") || !nonce || strcmp(nonce,Peer->Nonce) ||
        !MdoAccountHex(client,64) || !proof || !transfer || (*transfer && (Peer->View || !MdoAccountHex(transfer,32))) ||
        !resume || (*resume && !MdoAccountHex(resume,64))) goto done;
    MdoAuthGrant* grant=*resume?MdoAuthLookup(Gate,resume):NULL;
    char signature[65]="";
    if (*resume && (!grant || grant->Peer[0] || grant->View!=Peer->View || strcmp(grant->Transfer,transfer))) {
        ok=MdoAuthChallenge(Gate,Peer,Socket,Device,runtime,"expired");
    } else if (!grant && Gate->Blocked>MdoMonotonicUs()) {
        ok=MdoAuthChallenge(Gate,Peer,Socket,Device,runtime,"wait");
    } else if (!MdoAuthLookup(Gate,client) && MdoAuthVerify(Gate,Peer,Device,runtime,client,proof,transfer,grant,signature)) {
        if (!grant) { Gate->Failures=0; Gate->Blocked=0; }
        xvalue* reply=xrtValueObject();
        ok=!xrtCancelRequested(Cancel) && reply && MdoAccountSetString(reply,"type","password_ok") &&
            MdoAccountSetString(reply,"signature",signature) && MdoAuthEmit(Socket,Peer->Id,reply) &&
            MdoRemoteBridgePeerOpenScoped(Bridge,Peer->Id,Peer->View,Cancel,transfer);
        xrtValueRelease(reply); Peer->Open=ok;
    } else {
        static const unsigned delays[]={0,0,0,5,15,30,60};
        if (Gate->Failures<7) Gate->Failures++;
        Gate->Blocked=MdoDeadlineAfterUs((uint64)delays[Gate->Failures-1]*1000000u);
        ok=MdoAuthChallenge(Gate,Peer,Socket,Device,runtime,"incorrect");
    }
done:
    xrtValueRelease(v); return ok;
}

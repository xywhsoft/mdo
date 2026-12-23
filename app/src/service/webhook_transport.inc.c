/* Only administrator supplied, narrowly parsed destinations. Resolve once
 * per delivery, validate every answer, dial the checked numeric address and
 * verify the original DNS identity. Never follow redirects or use a proxy. */
#include "../remote/net.h"

typedef struct MdoHookTarget {
    char Authority[270], Host[254];
    cstr Path;
    uint16 Port;
    bool Local, Literal;
    xnetaddr Address;
} MdoHookTarget;

static bool MdoHookPublic(const xnetaddr* Addr)
{
    if (xrtNetAddrIsUnspecified(Addr) || xrtNetAddrIsLoopback(Addr) || xrtNetAddrIsPrivate(Addr) ||
        xrtNetAddrIsMulticast(Addr) || xrtNetAddrIsMapped(Addr) || xrtNetAddrIsLinkLocal(Addr)) return false;
    const uint8* A=Addr->Address;
    if (Addr->Family==XNET_FAMILY_IPV4)
        return A[0] && A[0]<224 && A[0]!=127 && !(A[0]==100 && A[1]>=64 && A[1]<128) &&
            !(A[0]==192 && (A[1]==0 || A[1]==88)) &&
            !(A[0]==198 && (A[1]==18 || A[1]==19 || A[1]==51)) &&
            !(A[0]==203 && A[1]==0 && A[2]==113);
    return Addr->Family==XNET_FAMILY_IPV6 && (A[0]&0xe0)==0x20 &&
        !(A[0]==0x20 && (A[1]==2 || (A[1]==1 && (A[2]<2 || (A[2]==13 && A[3]==184)))));
}

static bool MdoHookParse(cstr Url, MdoHookTarget* Target)
{
    if (!Url || strlen(Url)>768u) return false;
    memset(Target,0,sizeof(*Target));
    Target->Local=!strncmp(Url,"http://127.0.0.1:",17);
    if (!Target->Local && strncmp(Url,"https://",8u)) return false;
    cstr Begin=Url+(Target->Local ? 7u : 8u);
    cstr End=strchr(Begin,'/');
    if (!End || End==Begin || (size_t)(End-Begin)>=sizeof(Target->Authority)) return false;
    for (cstr C=Begin;*C;++C)
        if ((unsigned char)*C<=32 || (unsigned char)*C>=127 || strchr("?#@\\%",*C)) return false;
    memcpy(Target->Authority,Begin,(size_t)(End-Begin));
    Target->Path=End;
    cstr HostEnd=Begin[0]=='[' ? strchr(Begin,']') : strchr(Begin,':');
    if (*Begin=='[') {
        if (!HostEnd || HostEnd>=End) return false;
        ++Begin;
    } else if (!HostEnd || HostEnd>End) HostEnd=End;
    if (HostEnd==Begin || (size_t)(HostEnd-Begin)>=sizeof(Target->Host)) return false;
    memcpy(Target->Host,Begin,(size_t)(HostEnd-Begin));
    if (*HostEnd==']') ++HostEnd;
    unsigned Port=443;
    if (HostEnd<End) {
        if (*HostEnd!=':' || ++HostEnd==End) return false;
        Port=0;
        for (;HostEnd<End;++HostEnd) {
            if (*HostEnd<'0' || *HostEnd>'9') return false;
            Port=Port*10u+(unsigned)(*HostEnd-'0');
            if (Port>65535u) return false;
        }
    }
    if (!Port || (Target->Local && Port<1024u)) return false;
    Target->Port=(uint16)Port;
    Target->Literal=xrtNetAddrParse(&Target->Address,Target->Host,Target->Port);
    if (Target->Literal)
        return Target->Local ? !strcmp(Target->Host,"127.0.0.1") : MdoHookPublic(&Target->Address);
    if (Target->Local || *Target->Authority=='[' || !strchr(Target->Host,'.')) return false;
    xrtClearError();
    unsigned Label=0;
    bool Alpha=false;
    for (cstr C=Target->Host;*C;++C) {
        if (*C=='.') {
            if (!Label || C[-1]=='-') return false;
            Label=0;
            continue;
        }
        if ((*C>='a' && *C<='z') || (*C>='A' && *C<='Z')) Alpha=true;
        else if ((*C<'0' || *C>'9') && (*C!='-' || !Label)) return false;
        if (++Label>63) return false;
    }
    return Alpha && Label && Target->Host[strlen(Target->Host)-1]!='-';
}

bool MdoServiceWebhookUrl(cstr Url, bool Loopback)
{
    MdoHookTarget Target;
    return MdoHookParse(Url,&Target) && (!Target.Local || Loopback);
}

static bool MdoHookConnect(MdoRemoteNet* Net, MdoHookTarget* T, MdoServiceConnection* C, uint64 Until)
{
    if (!T->Literal) {
        xfuture* Lookup=xrtNetResolveAsync(Net->Resolver,T->Host,XNET_FAMILY_UNSPEC);
        bool Ok=MdoServiceAwait(Lookup,Until,C->Stop);
        const xnetaddrlist* List=Ok ? xrtFutureValue(Lookup) : NULL;
        size_t Count=List ? xrtNetAddrListCount(List) : 0;
        for (size_t i=0;i<Count;++i) {
            const xnetaddr* A=xrtNetAddrListGet(List,i);
            if (!A || !MdoHookPublic(A)) { Ok=false; break; }
            if (!i || A->Family==XNET_FAMILY_IPV4) T->Address=*A;
        }
        if (Lookup) xrtFutureDestroy(Lookup);
        if (!Ok || !Count) return false;
        T->Address.Port=T->Port;
    }
    char Numeric[64];
    if (!xrtNetAddrText(&T->Address,Numeric,sizeof(Numeric))) return false;
    xfuture* Dial=NULL;
    if (T->Local) {
        xnetdialconfig Config;
        xrtNetDialConfigInit(&Config);
        Config.Timeout=MdoDurationMs(3000);
        Dial=xrtNetDialAsync(Net->Engine,Net->Resolver,Numeric,T->Port,&Config,NULL,NULL);
        if (MdoServiceAwait(Dial,Until,C->Stop)) C->Tcp=xrtNetStreamRef(xrtFutureValue(Dial));
    } else {
        xtlsdialconfig Config;
        xtlsclientconfig Tls;
        xrtTlsClientConfigInit(&Tls);
        Tls.Context=Net->Tls;
        Tls.Verifier=Net->Verifier;
        Tls.VerifyName=xrtStrView(T->Host);
        if (!T->Literal) Tls.ServerName=Tls.VerifyName;
        xrtTlsDialConfigInit(&Config);
        Config.ServerNameFromHost=false;
        Config.Timeout=MdoDurationMs(4000);
        Dial=xrtTlsDialAsync(Net->Engine,Net->Resolver,Numeric,T->Port,&Tls,&Config,NULL,NULL);
        if (MdoServiceAwait(Dial,Until,C->Stop)) C->Tls=xrtTlsStreamRef(xrtFutureValue(Dial));
        if (C->Tls) C->Tcp=xrtTlsStreamTransport(C->Tls);
    }
    if (Dial) xrtFutureDestroy(Dial);
    xnetaddr Peer;
    return C->Tcp && xrtNetStreamRemote(C->Tcp,&Peer) && xrtNetAddrEqual(&T->Address,&Peer);
}

uint16 MdoServiceDeliver(xnetengine* Engine, xcancel* Stop, cstr Url, cstr Key, cstr Id, cstr Body)
{
    MdoHookTarget Target;
    MdoRemoteNet Net={0};
    MdoServiceConnection C={.Stop=Stop};
    uint64 Until=MdoDeadlineAfterUs(5000000u);
    uint16 Status=0;
    if (!MdoHookParse(Url,&Target) || !MdoRemoteNetInit(&Net,Engine,NULL)) return 0;
    if (!MdoHookConnect(&Net,&Target,&C,Until)) goto done;
    unsigned long long Stamp=(unsigned long long)(MdoUtcUs()/1000000);
    char Sign[512], Hex[65], Wire[2048];
    uint8 Digest[32];
    int Size=snprintf(Sign,sizeof(Sign),"%llu.%s.%s",Stamp,Id,Body);
    if (Size<0 || (size_t)Size>=sizeof(Sign) || !xrtHmacSha256(Key,strlen(Key),Sign,(size_t)Size,Digest)) goto done;
    for (size_t i=0;i<32u;++i) snprintf(Hex+2u*i,3u,"%02x",Digest[i]);
    Size=snprintf(Wire,sizeof(Wire),"POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\n"
        "Connection: close\r\nContent-Length: %u\r\nMdo-Event-Id: %s\r\nMdo-Timestamp: %llu\r\n"
        "Mdo-Signature: v1=%s\r\n\r\n%s",Target.Path,Target.Authority,(unsigned)strlen(Body),Id,Stamp,Hex,Body);
    if (Size<0 || (size_t)Size>=sizeof(Wire) || !MdoServiceSend(&C,Wire,(size_t)Size,Until)) goto done;
    char Buffer[8192];
    size_t Have=0;
    xhttp1limits Limits;
    xrtHttp1LimitsInit(&Limits);
    Limits.MaxHead=sizeof(Buffer);
    while (Have<sizeof(Buffer) && !MdoDeadlineExpired(Until)) {
        size_t N=MdoServiceReceive(&C,Buffer+Have,sizeof(Buffer)-Have,Until);
        if (!N) break;
        Have+=N;
        xhttpfield Fields[48];
        xhttp1head Head;
        xrtHttp1HeadInit(&Head,Fields,48u);
        xhttp1status Read=xrtHttp1ResponseParse((xbytesview){(uint8*)Buffer,Have},&Head,&Limits,NULL);
        if (Read==XHTTP1_READY) { Status=Head.Status; break; }
        if (Read!=XHTTP1_MORE) break;
    }
done:
    if (C.Tls) { (void)xrtTlsStreamAbort(C.Tls); xrtTlsStreamDestroy(C.Tls); }
    else if (C.Tcp) { (void)xrtNetStreamAbort(C.Tcp); xrtNetStreamDestroy(C.Tcp); }
    MdoRemoteNetUnit(&Net);
    return Status;
}

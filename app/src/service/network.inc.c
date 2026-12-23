/* Only a concrete loopback or private interface can be selected. CIDR always
 * uses the transport peer, regardless of forwarding headers. */
static bool MdoServiceNetwork(const xvalue* Config, xnetaddr* Bind, xnetaddr* Network, unsigned* Prefix)
{
    cstr Address=SdkField(Config,"address"), Cidr=SdkField(Config,"cidr");
    uint64 Port=MdoServiceNumber(Config,"port");
    bool Tls=false;
    if (!Port || Port>65535u || !Address || !xrtNetAddrParse(Bind,Address,(uint16)Port) ||
        (SdkGet(Config,"https") && !xrtValueGetBool(SdkGet(Config,"https"),&Tls)) ||
        (SdkGet(Config,"cidr") && !Cidr)) return false;
    bool Local=xrtNetAddrIsLoopback(Bind);
    if (!Local && (!Tls || !xrtNetAddrIsPrivate(Bind))) return false;
    if (!Cidr || !Cidr[0]) {
        *Prefix=0;
        return Local;
    }
    char IP[64];
    cstr Slash=strchr(Cidr,'/');
    if (!Slash || Slash==Cidr || (size_t)(Slash-Cidr)>=sizeof(IP) || !Slash[1]) return false;
    memcpy(IP,Cidr,(size_t)(Slash-Cidr));
    IP[Slash-Cidr]=0;
    if (!xrtNetAddrParse(Network,IP,1u) || Network->Family!=Bind->Family ||
        !(Local ? xrtNetAddrIsLoopback(Network) : xrtNetAddrIsPrivate(Network))) return false;
    unsigned Max=Bind->Family==XNET_FAMILY_IPV4 ? 32u : 128u, Bits=0;
    for (cstr C=Slash+1; *C; ++C) {
        if (*C<'0' || *C>'9') return false;
        Bits=Bits*10u+(unsigned)(*C-'0');
        if (Bits>Max) return false;
    }
    if (!Bits) return false;
    for (unsigned i=Bits; i<Max; ++i)
        if (Network->Address[i/8u] & (128u>>(i%8u))) return false;
    *Prefix=Bits;
    return true;
}

bool MdoServiceNetworkValid(const xvalue* Config)
{
    xnetaddr Bind, Network;
    unsigned Prefix;
    return MdoServiceNetwork(Config,&Bind,&Network,&Prefix);
}

static bool MdoServiceNetworkPeer(const MdoServiceServer* Server, const xnetaddr* Peer)
{
    if (!Server->Prefix) return xrtNetAddrIsLoopback(Peer);
    if (Peer->Family!=Server->Network.Family ||
        !(xrtNetAddrIsLoopback(&Server->Network) ? xrtNetAddrIsLoopback(Peer) : xrtNetAddrIsPrivate(Peer)))
        return false;
    for (unsigned i=0; i<Server->Prefix; ++i)
        if ((Peer->Address[i/8u]^Server->Network.Address[i/8u]) & (128u>>(i%8u))) return false;
    return true;
}

/* The private key is provisioned locally, not sent to or from either API. */
static size_t MdoServicePem(cstr Path, bool Key, xbytesview* Out, size_t Limit)
{
    bool Exists=false;
    xfileinfo Stat;
    if (!MdoHomeExternalStat(Path,&Exists,&Stat) || !Exists || Stat.Type!=XFILE_TYPE_FILE ||
        !Stat.Size || Stat.Size>256u*1024u) return 0;
    size_t Size=(size_t)Stat.Size;
    char* Bytes=xrtMalloc(Size);
    xfile File=Bytes ? MdoHomeOpenRead(Path) : NULL;
    bool Ok=File && xrtReadFull(File,Bytes,Size,NULL);
    if (File && !xrtClose(File)) Ok=false;
    xpemcursor Cursor;
    xpemblock Block;
    size_t Count=0;
    Ok=Ok && xrtPemInit(&Cursor,Bytes,Size);
    while (Ok) {
        xpemresult Next=xrtPemRead(&Cursor,&Block);
        if (Next==XPEM_DONE) break;
        Ok=Next==XPEM_BLOCK && Count<Limit &&
            (Key ? (xrtStrEqual(Block.Label,XRT_STR_LITERAL("PRIVATE KEY")) ||
                xrtStrEqual(Block.Label,XRT_STR_LITERAL("RSA PRIVATE KEY")) ||
                xrtStrEqual(Block.Label,XRT_STR_LITERAL("EC PRIVATE KEY"))) :
                xrtStrEqual(Block.Label,XRT_STR_LITERAL("CERTIFICATE")));
        if (!Ok) break;
        size_t Length=0;
        bytes Data=xrtPemDecodeNew(&Block,&Length);
        if (!Data) { Ok=false; break; }
        Out[Count++]=(xbytesview){Data,Length};
    }
    if (Bytes) xrtSecureZero(Bytes,Size);
    xrtFree(Bytes);
    if (Ok) return Count;
    for (size_t i=0;i<Count;++i) {
        xrtSecureZero((void*)Out[i].Data,Out[i].Size);
        xrtFree((void*)Out[i].Data);
    }
    return 0;
}

static xtlslistener* MdoServiceTlsListen(xnetengine* Engine, const xnetlistenconfig* Listen)
{
    xbytesview Chain[8], Key={0};
    size_t Count=MdoServicePem("service/private/fullchain.pem",false,Chain,8u);
    xtlsidentity* Identity=NULL;
    if (Count && MdoServicePem("service/private/server-key.pem",true,&Key,1u)) {
        Identity=xrtTlsIdentityP256(Chain,Count,Key);
        if (!Identity) {
            xrtClearError();
            Identity=xrtTlsIdentityRsa(Chain,Count,Key);
        }
        xrtSecureZero((void*)Key.Data,Key.Size);
        xrtFree((void*)Key.Data);
    }
    for (size_t i=0;i<Count;++i) xrtFree((void*)Chain[i].Data);
    if (!Identity) return NULL;
    xtlscontextconfig Options;
    xrtTlsContextConfigInit(&Options);
    xtlscontext* Context=xrtTlsContextCreate(&Options);
    xtlslistenerconfig Config;
    xrtTlsListenerConfigInit(&Config);
    Config.Listen=*Listen;
    Config.HandshakeLimit=12u;
    Config.AcceptQueueLimit=16u;
    Config.Stream.HandshakeTimeout=5000;
    Config.Tls.Context=Context;
    Config.Tls.Identity=Identity;
    xstrview Protocol=XRT_STR_LITERAL("http/1.1");
    Config.Tls.Protocols=&Protocol;
    Config.Tls.ProtocolCount=1u;
    xtlslistener* Listener=Context ? xrtTlsListenerStart(Engine,&Config,NULL,NULL,NULL) : NULL;
    xrtTlsIdentityRelease(Identity);
    if (Context) xrtTlsContextRelease(Context);
    return Listener;
}

static bool MdoServiceAwait(xfuture* Future, uint64 Until, xcancel* Stop)
{
    bool Ok=Future && !MdoDeadlineExpired(Until) &&
        xrtFutureWaitForCancel(Future,MdoDeadlineWaitMs(Until),Stop)==XWAIT_OK &&
        xrtFutureState(Future)==XFUTURE_RESOLVED;
    if (!Ok && Future) (void)xrtFutureCancel(Future);
    return Ok;
}

static bool MdoServiceTlsWrite(MdoServiceConnection* C, const void* Bytes, size_t Count, uint64 Until)
{
    xfuture* Sent=xrtTlsStreamSendAsync(C->Tls,Bytes,Count);
    bool Ok=MdoServiceAwait(Sent,Until,C->Stop);
    if (Sent) xrtFutureDestroy(Sent);
    if (!Ok) return false;
    xfuture* Drain=xrtTlsStreamWaitAsync(C->Tls,XTLS_STREAM_WAIT_DRAIN);
    Ok=MdoServiceAwait(Drain,Until,C->Stop);
    if (Drain) xrtFutureDestroy(Drain);
    return Ok;
}

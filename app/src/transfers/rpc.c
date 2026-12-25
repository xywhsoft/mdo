#include "../../include/mdo/time.h"
#include "../remote/bridge.h"
#include "internal.h"

static bool MdoDtPacketId(cstr Text,uint8 Bytes[16]) {
    if (!MdoDtId(Text)) return false;
    for (size_t i=0;i<16u;i++) {
        unsigned A=(unsigned char)Text[2u*i],B=(unsigned char)Text[2u*i+1u];
        Bytes[i]=(uint8)(((A<='9'?A-'0':A-'a'+10u)<<4u)|(B<='9'?B-'0':B-'a'+10u));
    }
    return true;
}
static uint64 MdoDtPacketRead64(const uint8* Bytes) {
    uint64 Value=0; for (unsigned i=0;i<8u;i++) Value=(Value<<8u)|Bytes[i]; return Value;
}
static void MdoDtPacketWrite64(uint8* Bytes,uint64 Value) {
    for (unsigned i=0;i<8u;i++) { Bytes[7u-i]=(uint8)Value; Value>>=8u; }
}

static bool MdoDtRpcSendValue(MdoRemoteSocket* Socket,const xvalue* Value) {
    size_t Bytes=0; str Text=xrtJsonStringify(Value,false,&Bytes);
    bool Ok=Text && MdoRemoteSocketSend(Socket,false,(xbytesview){(uint8*)Text,Bytes});
    xrtFree(Text); return Ok;
}
static bool MdoDtRpcText(MdoDtRpc* Rpc,xvalue* Value) {
    bool Ok=MdoDtRpcSendValue(Rpc->DirectReady?Rpc->Direct:Rpc->Socket,Value);
    xrtValueRelease(Value); return Ok;
}
static bool MdoDtRpcAck(MdoDtRpc* Rpc) {
    xvalue* Value=xrtValueObject();
    if (!Value || !MdoAccountSetString(Value,"type","download_ack") || !MdoAccountSetString(Value,"id",Rpc->Request) ||
        !MdoAccountSetUInt(Value,"offset",Rpc->Received)) { xrtValueRelease(Value); return false; }
    return MdoDtRpcText(Rpc,Value);
}
static bool MdoDtRpcUpload(MdoDtRpc* Rpc) {
    uint64 Credit=Rpc->UploadWindow-(Rpc->Sent-Rpc->UploadAcked);
    size_t Capacity=Rpc->UploadBytes-(size_t)Rpc->Sent;
    if (Capacity>MDO_BRIDGE_CHUNK) Capacity=MDO_BRIDGE_CHUNK;
    uint8* Packet=xrtMalloc(Capacity+29u);
    if (!Packet) return false;
    memcpy(Packet,"MDP1",4u); Packet[4]=1u;
    bool Ok=MdoDtPacketId(Rpc->Request,Packet+5);
    MdoRemoteSocket* Socket=Rpc->DirectReady?Rpc->Direct:Rpc->Socket;
    while (Ok && Credit && Rpc->Sent<Rpc->UploadBytes) {
        size_t Part=Rpc->UploadBytes-(size_t)Rpc->Sent;
        if (Part>MDO_BRIDGE_CHUNK) Part=MDO_BRIDGE_CHUNK;
        if (Part>Credit) break;
        if (xrtCancelRequested(Rpc->Cancel) || xrtCancelRequested(Rpc->Lease.Cancel)) { Ok=false; break; }
        MdoDtPacketWrite64(Packet+21,Rpc->Sent);
        memcpy(Packet+29,Rpc->Upload+Rpc->Sent,Part);
        Ok=MdoRemoteSocketSend(Socket,true,(xbytesview){Packet,Part+29u});
        if (Ok) { Rpc->Sent+=Part; Credit-=Part; }
    }
    xrtFree(Packet);
    return Ok;
}

static bool MdoDtRpcUploadProgress(MdoDtRpc* Rpc,bool Ready,const xvalue* Value) {
    uint64 Offset=0;
    if (!Rpc->UploadBytes || !Rpc->Upload || Rpc->Status ||
        !MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("offset")),&Offset)) return false;
    if (Ready) {
        if (Rpc->UploadReady || Offset) return false;
        Rpc->UploadReady=true;
    } else {
        if (!Rpc->UploadReady || Offset<=Rpc->UploadAcked || Offset>Rpc->Sent ||
            (Offset!=Rpc->UploadBytes && Offset%MDO_BRIDGE_CHUNK)) return false;
        Rpc->UploadAcked=Offset;
    }
    return Rpc->Sent==Rpc->UploadBytes || MdoDtRpcUpload(Rpc);
}

#include "password.inc.c"
static bool MdoDtRpcMessage(MdoDtRpc* Rpc,bool Direct,bool Binary,xbytesview Message) {
    if (!Direct && Rpc->DirectReady && Binary) return true;
    if (Binary) {
        const uint8* Bytes=Message.Data; uint8 Id[16];
        if (!Rpc->Hello || Direct!=Rpc->DirectReady || Message.Size<=29u || Message.Size>MDO_BRIDGE_CHUNK+29u ||
            memcmp(Bytes,"MDP1",4u) || Bytes[4]!=2u) return false;
        if (!MdoDtPacketId(Rpc->Request,Id) || memcmp(Bytes+5,Id,16u) || MdoDtPacketRead64(Bytes+21)!=Rpc->Received ||
            Message.Size-29u>262144u-Rpc->ResponseBytes) return false;
        memcpy(Rpc->Response+Rpc->ResponseBytes,Bytes+29,Message.Size-29u);
        Rpc->ResponseBytes+=Message.Size-29u; Rpc->Response[Rpc->ResponseBytes]=0;
        Rpc->Received+=Message.Size-29u; return MdoDtRpcAck(Rpc);
    }
    xjsonreadconfig Config; xrtJsonReadConfigInit(&Config); Config.MaxInputBytes=16384u;
    Config.MaxValues=256u; Config.MaxDepth=5u; Config.MaxStringBytes=2048u;
    xvalue* Value=xrtJsonRead(xrtStrViewN((cstr)Message.Data,Message.Size),&Config);
    cstr Type=MdoAccountText(Value,"type",32u),Id=MdoAccountText(Value,"id",32u); bool Ok=false;
    if (!Type) goto done;
    if (!Direct && !Rpc->Ready && !strcmp(Type,"ready")) {
        cstr Device=MdoAccountText(Value,"device_id",32u),Mode=MdoAccountText(Value,"mode",16u);
        cstr Peer=MdoAccountText(Value,"peer_id",32);
        Rpc->Ready=Device && Mode && MdoDtId(Peer) && !strcmp(Device,Rpc->Device) && !strcmp(Mode,"control");
        if (Rpc->Ready) strcpy(Rpc->Peer,Peer);
        Ok=Rpc->Ready; goto done;
    }
    if (!Direct && Rpc->Ready && !Rpc->Hello && !strcmp(Type,"password_required")) {
        Ok=MdoDtChallenge(Rpc,Value); goto done;
    }
    if (!Direct && Rpc->Ready && !Rpc->Hello && !strcmp(Type,"password_ok")) {
        cstr Signature=MdoAccountText(Value,"signature",64);
        Ok=!Rpc->Verified && Rpc->Expected[0] && MdoAccountHex(Signature,64) &&
            xrtConstTimeEqual(Signature,Rpc->Expected,64);
        Rpc->Verified=Ok; goto done;
    }
    if (!Direct && Rpc->Ready && !Rpc->Hello && !strcmp(Type,"hello")) {
        cstr Runtime=MdoAccountText(Value,"runtime_id",32u),Mode=MdoAccountText(Value,"mode",16u); uint64 Version=0;
        if (!MdoDtId(Runtime) || !Mode || strcmp(Mode,"control") ||
            (Rpc->AuthUntil && (!Rpc->Verified || strcmp(Runtime,Rpc->AuthRuntime))) ||
            !MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("device_transfer")),&Version) || Version!=1u) {
            Rpc->Status=426u; goto done;
        }
        uint64 Window=0;
        Rpc->UploadWindow=MDO_BRIDGE_CHUNK;
        if (MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("upload_window_max")),&Window) &&
            Window>=MDO_BRIDGE_CHUNK && Window<=MDO_BRIDGE_UPLOAD_WINDOW && !(Window%MDO_BRIDGE_CHUNK)) {
            Rpc->UploadWindow=(size_t)Window;
        }
        strcpy(Rpc->Runtime,Runtime); Rpc->Hello=true;
        Rpc->Offer=xrtValueClone(xrtValueObjectGet(Value,XRT_STR_LITERAL("direct")));
#if defined(XS_USE_XRUDP)
        Rpc->RudpOffer=xrtValueClone(xrtValueObjectGet(Value,XRT_STR_LITERAL("rudp")));
#endif
        Ok=true; goto done;
    }
#if defined(XS_USE_XRUDP)
    if (!Direct && (!strcmp(Type,"rudp_answer") || !strcmp(Type,"rudp_selected") || !strcmp(Type,"rudp_failed"))) {
        cstr Nonce=MdoAccountText(Value,"nonce",32u),Expected=MdoAccountText(Rpc->RudpOffer,"nonce",32u);
        if (Rpc->Rudp && !Rpc->RudpFailed && !Rpc->DirectReady && Nonce && Expected && !strcmp(Nonce,Expected)) {
            Rpc->RudpFailed=!MdoPeerInput(Rpc->Rudp,Value);
        }
        Ok=true; goto done;
    }
#endif
    if (Direct && !Rpc->DirectReady && !strcmp(Type,"direct_ready")) {
        const xvalue* Offer=Rpc->Offer;
#if defined(XS_USE_XRUDP)
        if (Rpc->DirectUdp) Offer=Rpc->RudpOffer;
#endif
        cstr Runtime=MdoAccountText(Value,"runtime_id",32u),Peer=MdoAccountText(Value,"peer_id",32u);
        cstr Expected=MdoAccountText(Offer,"peer_id",32u),Mode=MdoAccountText(Value,"mode",16u);
        cstr Transport=MdoAccountText(Value,"transport",16u); uint64 Version=0;
        Rpc->DirectReady=Runtime && Peer && Expected && Mode && !strcmp(Runtime,Rpc->Runtime) &&
            !strcmp(Peer,Expected) && !strcmp(Mode,"control") &&
            MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("version")),&Version) && Version==1u &&
            (!Rpc->DirectUdp || (Transport && !strcmp(Transport,"xrudp")));
        Ok=Rpc->DirectReady; goto done;
    }
    if (!Direct && Rpc->DirectReady) { Ok=true; goto done; }
    if (Direct!=Rpc->DirectReady) goto done;
    if (!Id || strcmp(Id,Rpc->Request)) goto done;
    if (!strcmp(Type,"request_ready") || !strcmp(Type,"upload_ack")) {
        Ok=MdoDtRpcUploadProgress(Rpc,!strcmp(Type,"request_ready"),Value);
    } else if (!strcmp(Type,"response")) {
        uint64 Status=0;
        if (!MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("status")),&Status) || Status<200u || Status>599u) goto done;
        Rpc->Status=(uint16)Status;
        const xvalue* Headers=xrtValueObjectGet(Value,XRT_STR_LITERAL("headers"));
        for (size_t i=0;i<xrtValueCount(Headers);i++) {
            const xvalue* Header=xrtValueArrayGet(Headers,i); xstrview Key,Text;
            if (xrtValueGetString(xrtValueArrayGet(Header,0),&Key) &&
                xrtValueGetString(xrtValueArrayGet(Header,1),&Text) &&
                Key.Size==17u && !memcmp(Key.Data,"X-Mdo-Write-Token",17u) && Text.Size<sizeof(Rpc->Token)) {
                memcpy(Rpc->Token,Text.Data,Text.Size); Rpc->Token[Text.Size]=0;
            }
        }
        Ok=true;
    } else if (!strcmp(Type,"end")) {
        uint64 Bytes=0; Ok=Rpc->Status && MdoAccountGetUInt(xrtValueObjectGet(Value,XRT_STR_LITERAL("bytes")),&Bytes) && Bytes==Rpc->Received;
        Rpc->Done=Ok;
    }
done:
    xrtValueRelease(Value); return Ok;
}
static bool MdoDtRpcRelayMessage(bool Binary,xbytesview Message,void* Data) {
    return MdoDtRpcMessage(Data,false,Binary,Message);
}
static bool MdoDtRpcDirectMessage(bool Binary,xbytesview Message,void* Data) {
    return MdoDtRpcMessage(Data,true,Binary,Message);
}
static bool MdoDtRpcPoll(MdoDtRpc* Rpc) {
    if (xrtCancelRequested(Rpc->Cancel) || xrtCancelRequested(Rpc->Lease.Cancel) ||
        !MdoRemoteSocketPoll(Rpc->Socket,MdoDtRpcRelayMessage,Rpc)) return false;
    return !Rpc->Direct || MdoRemoteSocketPoll(Rpc->Direct,MdoDtRpcDirectMessage,Rpc);
}
void MdoDtRpcClose(MdoDtRpc* Rpc) {
    if (Rpc->AuthUntil) { xrtMutexLock(g_MdoDt.Lock); MdoDtAuthClear(); xrtMutexUnlock(g_MdoDt.Lock); }
    MdoRemoteSocketDestroy(Rpc->Direct); MdoRemoteSocketDestroy(Rpc->Socket);
#if defined(XS_USE_XRUDP)
    MdoPeerSessionDestroy(Rpc->Rudp); MdoAccountSecretValueRelease(Rpc->RudpOffer);
#endif
    MdoRemoteNetUnit(&Rpc->DirectNet); MdoRemoteNetUnit(&Rpc->Net);
    MdoAccountSecretValueRelease(Rpc->Offer); MdoAccountRelease(&Rpc->Lease);
    xrtFree(Rpc->Response); xrtSecureZero(Rpc,sizeof(*Rpc));
}

#if defined(XS_USE_XRUDP)
static bool MdoDtRpcSendSignal(const xvalue* Value,void* Data) {
    return MdoDtRpcSendValue(((MdoDtRpc*)Data)->Socket,Value);
}
static bool MdoDtRpcTryRudp(MdoDtRpc* Rpc) {
    cstr Runtime=MdoAccountText(Rpc->RudpOffer,"runtime_id",32u),Mode=MdoAccountText(Rpc->RudpOffer,"mode",16u);
    if (!Runtime || strcmp(Runtime,Rpc->Runtime) || !Mode || strcmp(Mode,"control")) return true;
    MdoPeerPolicy Policy;
    MdoPeerPolicyInit(&Policy,&Rpc->Net,MDO_ACCOUNT_SERVICE_ORIGIN);
    Rpc->Rudp=MdoPeerInitiate(Rpc->RudpOffer,Rpc->Lease.MemberId,&Policy,Rpc->Lease.Cancel,MdoDtRpcSendSignal,Rpc);
    if (!Rpc->Rudp) return true;
    MdoPeerInfo Info; bool RelayAlive=true;
    uint64 Until=MdoDeadlineAfterUs(10000000u);
    while (!xrtCancelRequested(Rpc->Cancel) && !xrtCancelRequested(Rpc->Lease.Cancel) && !MdoDeadlineExpired(Until)) {
        RelayAlive=MdoRemoteSocketPoll(Rpc->Socket,MdoDtRpcRelayMessage,Rpc);
        if (!RelayAlive || Rpc->RudpFailed || !MdoPeerPoll(Rpc->Rudp)) break;
        if (!Rpc->Direct && MdoPeerGetInfo(Rpc->Rudp,&Info) && Info.Ready) {
            Rpc->Direct=MdoPeerTakeSocket(Rpc->Rudp);
            if (!Rpc->Direct) break;
            Rpc->DirectUdp=true;
        }
        if (Rpc->Direct && !MdoRemoteSocketPoll(Rpc->Direct,MdoDtRpcDirectMessage,Rpc)) break;
        if (Rpc->DirectReady) return true;
        xrtSleep(1u);
    }
    MdoRemoteSocketDestroy(Rpc->Direct); Rpc->Direct=NULL;
    Rpc->DirectReady=Rpc->DirectUdp=false;
    MdoPeerSessionDestroy(Rpc->Rudp); Rpc->Rudp=NULL;
    return RelayAlive && !xrtCancelRequested(Rpc->Cancel) && !xrtCancelRequested(Rpc->Lease.Cancel);
}
#endif

bool MdoDtRpcConnect(MdoDtRpc* Rpc,XS_ServerInfo* Server,cstr Device,uint64 Member,xcancel* Cancel) {
    memset(Rpc,0,sizeof(*Rpc)); Rpc->Cancel=Cancel; strcpy(Rpc->Device,Device); MdoDtRandom(Rpc->Client);
    if (!MdoAccountAcquireService(Cancel,&Rpc->Lease) || Rpc->Lease.MemberId!=Member ||
        !MdoRemoteNetInit(&Rpc->Net,Server->Engine,NULL)) return false;
    xvalue* Body=xrtValueObject(); uint16 Status=0;
    bool Ok=Body && MdoAccountSetString(Body,"device_id",Device) && MdoAccountSetString(Body,"role","controller") && MdoAccountSetString(Body,"mode","control");
    xvalue* Ticket=Ok?MdoRemoteServiceCall("/api/v1/devices/ticket","POST",Body,&Rpc->Lease,&Status):NULL;
    xrtValueRelease(Body); Rpc->Status=Status;
    if (Ticket) Rpc->Socket=MdoRemoteServiceConnect(&Rpc->Net,Ticket,&Rpc->Lease,&Status);
    MdoAccountSecretValueRelease(Ticket);
    if (!Rpc->Socket) return false;
    uint64 Until=MdoDeadlineAfterUs(10000000u);
    while (!Rpc->Hello && !MdoDeadlineExpired(Rpc->AuthUntil?Rpc->AuthUntil:Until)) {
        if (!MdoDtRpcPoll(Rpc)) return false;
        if (Rpc->AuthUntil && !Rpc->Verified && !MdoDtSendProof(Rpc)) return false;
        xrtSleep(Rpc->AuthUntil && !Rpc->Expected[0]?25u:1u);
    }
    if (!Rpc->Hello) return false;
    if (Rpc->AuthUntil) { Rpc->Status=0; Rpc->ErrorCode[0]=0; }
    if (Rpc->Offer) {
        Rpc->Direct=MdoLanConnectOffer(&Rpc->DirectNet,Server,Rpc->Offer,Rpc->Lease.Cancel);
        Until=MdoDeadlineAfterUs(2000000u);
        while (Rpc->Direct && !Rpc->DirectReady && !MdoDeadlineExpired(Until)) {
            if (!MdoDtRpcPoll(Rpc)) break;
            xrtSleep(1u);
        }
        if (!Rpc->DirectReady) { MdoRemoteSocketDestroy(Rpc->Direct); Rpc->Direct=NULL; MdoRemoteNetUnit(&Rpc->DirectNet); }
    }
#if defined(XS_USE_XRUDP)
    if (!Rpc->DirectReady && !MdoDtRpcTryRudp(Rpc)) return false;
#endif
    return true;
}
xvalue* MdoDtRpcCall(MdoDtRpc* Rpc,cstr Method,cstr Path,const void* Data,size_t Bytes,bool Json) {
    bool Write=strcmp(Method,"GET")!=0; char Hash[65]; xvalue* Value=xrtValueObject();
    xvalue* Headers=xrtValueArray(); xvalue* Header=NULL; xvalue* Result=NULL;
    Rpc->Done=false; Rpc->UploadReady=false; Rpc->Status=0;
    Rpc->Sent=Rpc->UploadAcked=Rpc->Received=Rpc->ResponseBytes=0;
    Rpc->ErrorCode[0]=Rpc->ErrorMessage[0]=0;
    Rpc->Upload=Data; Rpc->UploadBytes=Bytes;
    if (!Rpc->Response) Rpc->Response=xrtMalloc(262145u);
    if (!Rpc->Response || !MdoDtRandom(Rpc->Request) || !MdoDtHex(Data,Bytes,Hash)) goto done;
    if (Write) {
        Header=xrtValueArray();
        if (!Header || !MdoApiValueAppendString(Header,"X-Mdo-Write-Token") || !MdoApiValueAppendString(Header,Rpc->Token) ||
            !xrtValueArrayAppendTake(Headers,&Header)) goto done;
        Header=xrtValueArray();
        if (!Header || !MdoApiValueAppendString(Header,"Content-Type") || !MdoApiValueAppendString(Header,Json?"application/json":"application/octet-stream") ||
            !xrtValueArrayAppendTake(Headers,&Header)) goto done;
    }
    if (!Value || !MdoAccountSetString(Value,"type","request") || !MdoAccountSetString(Value,"id",Rpc->Request) ||
        !MdoAccountSetString(Value,"runtime_id",Rpc->Runtime) || !MdoAccountSetString(Value,"client_id",Rpc->Client) ||
        !MdoAccountSetUInt(Value,"sequence",Write?++Rpc->Sequence:0u) || !MdoAccountSetString(Value,"method",Method) ||
        !MdoAccountSetString(Value,"path",Path) || !MdoAccountSetUInt(Value,"bytes",Bytes) || !MdoAccountSetString(Value,"sha256",Hash) ||
        !xrtValueObjectSetTake(Value,XRT_STR_LITERAL("headers"),&Headers)) goto done;
    if (!MdoDtRpcText(Rpc,Value)) { Value=NULL; goto done; }
    Value=NULL;
    uint64 Until=MdoDeadlineAfterUs(60000000u);
    while (!Rpc->Done && !MdoDeadlineExpired(Until)) { if (!MdoDtRpcPoll(Rpc)) goto done; xrtSleep(1u); }
    if (Rpc->Done) {
        xjsonreadconfig Config; xrtJsonReadConfigInit(&Config); Config.MaxInputBytes=262144u;
        Config.MaxValues=8192u; Config.MaxDepth=12u; Config.MaxStringBytes=8192u;
        Result=xrtJsonRead(xrtStrViewN(Rpc->Response,Rpc->ResponseBytes),&Config);
    }
done:
    Rpc->Upload=NULL; Rpc->UploadBytes=0;
    xrtValueRelease(Value); xrtValueRelease(Headers); xrtValueRelease(Header); return Result;
}

#include <stdio.h>
#include <string.h>
#include "server.h"

struct MdoServiceServer {
    xnetlistener* Listener;
    xtlslistener* Secure;
    xnetaddr Network;
    unsigned Prefix;
    xcancel* Stop;
    xthread* Workers[MDO_SERVICE_WORKERS];
    xatomic32 Ready, Connections;
    xatomic64 Requests, LastAt;
    MdoServiceServer* Next;
};

static MdoServiceServer* g_MdoServiceActive;
static MdoServiceServer* g_MdoServiceRetired;

#include "network.inc.c"
#include "http.inc.c"
#include "webhook_transport.inc.c"

static int32 MdoServiceWorker(void* Data)
{
    MdoServiceServer* Server = Data;
    while (!xrtCancelRequested(Server->Stop)) {
        if (!xrtAtomic32Load(&Server->Ready, XMEMORY_ACQUIRE)) {
            xrtSleep(5);
            continue;
        }
        xtlsstream* Tls=NULL;
        if (Server->Secure) {
            xfuture* Pending=xrtTlsListenerAcceptAsync(Server->Secure);
            if (MdoServiceAwait(Pending,MDO_DEADLINE_NEVER,Server->Stop))
                Tls=xrtTlsStreamRef((xtlsstream*)xrtFutureValue(Pending));
            if (Pending) xrtFutureDestroy(Pending);
        }
        xnetstream* Tcp = Server->Secure ? (Tls ? xrtTlsStreamTransport(Tls) : NULL) :
            xrtNetListenerAcceptWait(Server->Listener, 1000, Server->Stop);
        if (!Tcp) {
            if (Tls) xrtTlsStreamDestroy(Tls);
            xrtClearError();
            if (!xrtCancelRequested(Server->Stop)) xrtSleep(5);
            continue;
        }
        xnetaddr Peer;
        MdoServiceConnection Connection = {Tls, Tcp, Server->Stop, Server};
        xrtAtomic32FetchAdd(&Server->Connections, 1u, XMEMORY_RELAXED);
        bool Ok = xrtNetStreamRemote(Tcp, &Peer) && MdoServiceNetworkPeer(Server,&Peer) &&
            !xrtCancelRequested(Server->Stop) && MdoServiceExchange(&Connection);
        if (Tls) {
            if (Ok) (void)xrtTlsStreamClose(Tls);
            else (void)xrtTlsStreamAbort(Tls);
            xrtTlsStreamDestroy(Tls);
        } else {
            if (Ok) (void)xrtNetStreamClose(Tcp);
            else (void)xrtNetStreamAbort(Tcp);
            xrtNetStreamDestroy(Tcp);
        }
        xrtAtomic32FetchSub(&Server->Connections, 1u, XMEMORY_RELAXED);
        xrtClearError();
    }
    return 0;
}

static void MdoServiceReap(bool Join)
{
    MdoServiceServer** Link = &g_MdoServiceRetired;
    while (*Link) {
        MdoServiceServer* Server = *Link;
        bool Ready = true;
        for (size_t i = 0; i < MDO_SERVICE_WORKERS; ++i) {
            xthread* Worker = Server->Workers[i];
            if (!Worker) continue;
            if (Join) xrtThreadWait(Worker);
            else if (xrtThreadWaitFor(Worker, 0) != XWAIT_OK) {
                Ready = false;
                continue;
            }
            xrtThreadDestroy(Worker);
            Server->Workers[i] = NULL;
        }
        if (!Ready) {
            Link = &Server->Next;
            continue;
        }
        *Link = Server->Next;
        if (Server->Secure) xrtTlsListenerDestroy(Server->Secure);
        if (Server->Listener) xrtNetListenerDestroy(Server->Listener);
        if (Server->Stop) xrtCancelDestroy(Server->Stop);
        xrtFree(Server);
    }
}

void MdoServiceDiscard(MdoServiceServer* Server)
{
    if (!Server) return;
    if (Server->Stop) xrtCancelRequest(Server->Stop);
    if (Server->Secure) (void)xrtTlsListenerClose(Server->Secure);
    if (Server->Listener) (void)xrtNetListenerClose(Server->Listener);
    Server->Next = g_MdoServiceRetired;
    g_MdoServiceRetired = Server;
    MdoServiceReap(false);
}

MdoServiceServer* MdoServicePrepare(xnetengine* Engine, const xvalue* Config)
{
    MdoServiceReap(false);
    size_t Pending = 0;
    for (MdoServiceServer* It = g_MdoServiceRetired; It; It = It->Next) ++Pending;
    if (!Engine || Pending >= 4u) return NULL;
    MdoServiceServer* Server = xrtCalloc(1u, sizeof(*Server));
    if (!Server) return NULL;
    xrtAtomic32Init(&Server->Ready, 0u);
    xrtAtomic32Init(&Server->Connections, 0u);
    xrtAtomic64Init(&Server->Requests, 0u);
    xrtAtomic64Init(&Server->LastAt, 0u);
    xnetlistenconfig Options;
    xrtNetListenConfigInit(&Options);
    Options.AcceptConcurrency = 2u;
    Options.AcceptQueueLimit = 32u;
    Options.ReuseAddress = false;
    Options.ReusePort = false;
#ifdef _WIN32
    Options.ExclusiveAddress = true;
#endif
    if (!MdoServiceNetwork(Config,&Options.Address,&Server->Network,&Server->Prefix)) goto fail;
    Server->Stop = xrtCancelCreate();
    if (!Server->Stop) goto fail;
    if (MdoServiceBool(Config,"https")) Server->Secure=MdoServiceTlsListen(Engine,&Options);
    else Server->Listener=xrtNetListen(Engine,&Options,NULL,NULL,NULL);
    if (!Server->Listener && !Server->Secure) goto fail;
    for (size_t i = 0; i < MDO_SERVICE_WORKERS; ++i) {
        Server->Workers[i] = xrtThreadCreate(MdoServiceWorker, Server, 0u);
        if (!Server->Workers[i]) goto fail;
    }
    return Server;
fail:
    MdoServiceDiscard(Server);
    xrtClearError();
    return NULL;
}

void MdoServicePublish(MdoServiceServer* Candidate)
{
    MdoServiceServer* Previous = g_MdoServiceActive;
    g_MdoServiceActive = Candidate;
    if (Candidate) xrtAtomic32Store(&Candidate->Ready, 1u, XMEMORY_RELEASE);
    MdoServiceDiscard(Previous);
}

bool MdoServiceServerView(xvalue* View, bool StartupError)
{
    MdoServiceReap(false);
    MdoServiceServer* S = g_MdoServiceActive;
    return MdoServicePutBool(View, "listening", S != NULL) &&
        SdkPut(View, "error", StartupError ? "listen_failed" : "") &&
        SdkPutUInt(View, "connections", S ? xrtAtomic32Load(&S->Connections, XMEMORY_RELAXED) : 0u) &&
        SdkPutUInt(View, "requests", S ? xrtAtomic64Load(&S->Requests, XMEMORY_RELAXED) : 0u) &&
        SdkPutUInt(View, "last_request_at", S ? xrtAtomic64Load(&S->LastAt, XMEMORY_RELAXED) : 0u);
}

void MdoServiceServerStop(void)
{
    MdoServiceHookStop();
    MdoServicePublish(NULL);
    MdoServiceReap(true);
}

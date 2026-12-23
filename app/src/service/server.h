#ifndef MDO_SERVICE_SERVER_H
#define MDO_SERVICE_SERVER_H

#include "access.h"

#define MDO_SERVICE_WORKERS 6u
#define MDO_SERVICE_HEAD_MAX 16384u
#define MDO_SERVICE_BODY_MAX (1024u * 1024u)
typedef struct MdoServiceServer MdoServiceServer;

typedef struct MdoServiceConnection {
    xtlsstream* Tls;
    xnetstream* Tcp;
    xcancel* Stop;
    MdoServiceServer* Server;
} MdoServiceConnection;

typedef struct MdoServiceRequest {
    MdoServiceConnection* Connection;
    const xhttp1head* Head;
    xhttptarget Target;
    MdoServicePrincipal Caller;
    char RequestId[33];
    char Idempotency[129];
    xvalue* Input;
    char* Image;
    size_t ImageSize;
    xstrview ImageType;
    bool Streaming, Delivered;
} MdoServiceRequest;

/* Configuration is serialized by the control plane. Do not join workers
 * holding the settings lock or on a transport callback thread. */
bool MdoServiceWebhookUrl(cstr Url, bool Loopback);
uint16 MdoServiceDeliver(xnetengine* Engine, xcancel* Stop, cstr Url, cstr Key, cstr Id, cstr Body);
bool MdoServiceNetworkValid(const xvalue* Config);
MdoServiceServer* MdoServicePrepare(xnetengine* Engine, const xvalue* Config);
void MdoServicePublish(MdoServiceServer* Candidate);
void MdoServiceDiscard(MdoServiceServer* Candidate);
void MdoServiceServerStop(void);
bool MdoServiceServerView(xvalue* View, bool StartupError);
bool MdoServiceDispatch(MdoServiceRequest* Request, uint16* Status, xvalue** Result,
    MdoOperationFailure* Failure);
bool MdoServiceSend(MdoServiceConnection* Connection, const void* Data, size_t Size, uint64 Until);

void MdoServiceAuditRequest(const MdoServiceRequest* R, uint64 Started, uint16 Status,
    const xvalue* Result, const MdoOperationFailure* Failure);
void MdoServiceAuditTerminal(cstr App, cstr Id, const xvalue* Result);
#endif

/* A local-only route. The connector prefix is explicitly excluded by
 * remote/loopback.c. Do not add this to the generated SDK route table. */
#include "../service/access.h"

static bool MdoApiServiceAdminRoute(MdoApiContext* Context)
{
    MdoApiJsonBody Body = {0};
    if (Context->Request->head->MethodCode == XHTTP_METHOD_POST) {
        MdoApiBodyStatus Status = MdoApiJsonBodyReadBounded(Context, &Body, 32768u);
        if (Status != MDO_API_BODY_OK) return MdoApiReplyBodyError(Context, Status);
    }
    MdoOperationFailure Failure = {0};
    xvalue* Result = NULL;
    bool Ok = MdoServiceAdmin(Body.Value, &Result, &Failure);
    MdoApiJsonBodyUnit(&Body);
    if (!Ok) return MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    return MdoApiReplySuccessTakeBounded(Context, 200u, Result, NULL, 1024u*1024u);
}

static void MdoApiServiceAdminRequest(MdoApiContext* Context)
{
    static const MdoApiRoute Route = {"/api/v1/connector/service", XHTTP_METHOD_GET | XHTTP_METHOD_POST,
        "GET, POST, OPTIONS", MdoApiServiceAdminRoute, false};
    const XS_HttpReq* Request = Context->Request;
    xnetstream* Tcp = Request->tls ? xrtTlsStreamTransport(Request->tls) : Request->tcp;
    xnetaddr Peer;
    if (!Tcp || !xrtNetStreamRemote(Tcp, &Peer) || !xrtNetAddrIsLoopback(&Peer) ||
        Context->ApplicationContext || Context->Target.Query.Size) {
        Context->UntrustedOrigin = true;
        (void)MdoApiReplyError(Context, 403u, "local_origin_required", "Use the local control interface", NULL);
    } else if (Request->head->MethodCode == XHTTP_METHOD_OPTIONS)
        (void)MdoApiReplyOptions(Context, Route.Allow);
    else if (Route.Methods & Request->head->MethodCode)
        (void)MdoApiRouteInvoke(Context, &Route);
    else (void)MdoApiReplyError(Context, 405u, "method_not_allowed", "Unsupported management method", Route.Allow);
}

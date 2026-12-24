#include <string.h>
#include "runs.h"
#include "../application/admission.h"
#include "../../include/mdo/projects.h"

/* Compare the project instance under its lifecycle lease. An application
 * never follows a name to a different workspace after purge and re-create. */
bool MdoServiceProject(const MdoServicePrincipal* P, MdoOperationFailure* Failure)
{
    MdoProjectInfo Info = {.Size = sizeof(Info)};
    xwork_error Error = {0};
    bool Found = false;
    if (!MdoProjectGet(P->Project, &Info, &Found, &Error)) return MdoServiceUnavailable(Failure);
    if (Found ? (uint64)Info.CreatedAt == P->ProjectCreated :
        !P->ProjectCreated && !strcmp(P->Project, "default")) return true;
    return MdoOperationFail(Failure, 404u, "resource_not_found", "The resource is not available");
}

#include "messages.inc.c"

static bool MdoServiceCatalog(const MdoServicePrincipal* P, cstr Id, xvalue** Result)
{
    xvalue* Data = xrtValueObject(), *Items = xrtValueArray();
    bool Ok = Data && Items;
    for (uint32 i=0; Ok && i<(Id ? 1u : P->AgentCount); ++i) {
        cstr Name=Id ? Id : P->Agents[i];
        if (!Id && !MdoServiceAgentAvailable(Name)) continue;
        xvalue* Item=xrtValueObject();
        Ok=Item && SdkPut(Item,"id",Name) && xrtValueArrayAppend(Items,Item);
        xrtValueRelease(Item);
    }
    Ok=Ok && xrtValueObjectSet(Data, XRT_STR_LITERAL("items"), Items);
    xrtValueRelease(Items);
    if (Ok) *Result = Data;
    else xrtValueRelease(Data);
    return Ok;
}

bool MdoServiceDispatch(MdoServiceRequest* Request, uint16* Status, xvalue** Result,
    MdoOperationFailure* Failure)
{
    const MdoServicePrincipal* P = &Request->Caller;
    xstrview Path = Request->Target.Path;
    bool Get = Request->Head->MethodCode == XHTTP_METHOD_GET;
    char IdText[33];
    xstrview Rest;
    if (!Get && xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/attachments")))
        return MdoServiceUpload(Request,Status,Result,Failure);
    if (Get && MdoServiceRouteId(Path,"/service/v1/artifacts/",IdText,&Rest) && !Rest.Size)
        return MdoServiceArtifact(Request,IdText,Result,Failure);
    if (xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/runs")))
        return Get ? MdoServiceListRuns(Request,Result,Failure) :
            MdoServiceSubmit(Request,Status,Result,Failure);
    if (MdoServiceRouteId(Path,"/service/v1/runs/",IdText,&Rest))
        return MdoServiceRunResource(Request,IdText,Rest,Status,Result,Failure);
    if (xrtStrEqual(Path, XRT_STR_LITERAL("/service/v1/sessions")))
        return MdoServiceSessionResource(Request, NULL, Status, Result, Failure);
    if (MdoServiceRouteId(Path, "/service/v1/sessions/", IdText, &Rest)) {
        if (!Rest.Size) return MdoServiceSessionResource(Request, IdText, Status, Result, Failure);
        if (Get && xrtStrEqual(Rest,XRT_STR_LITERAL("/messages")))
            return MdoServiceMessages(Request,IdText,Result,Failure);
    }
    bool Identity = Get && xrtStrEqual(Path, XRT_STR_LITERAL("/service/v1/me"));
    cstr Id = !Get ? NULL : xrtStrEqual(Path, XRT_STR_LITERAL("/service/v1/projects")) ? P->Project :
        xrtStrEqual(Path, XRT_STR_LITERAL("/service/v1/models")) ? P->Model : NULL;
    bool Agents=Get && xrtStrEqual(Path,XRT_STR_LITERAL("/service/v1/agents"));
    if (Identity || Id || Agents) {
        if (Request->Target.Query.Size) return MdoServiceInvalid(Failure, "Unexpected query");
        MdoProjectLease* Lease = MdoOperationProjectLease(P->Project, Failure);
        if (!Lease) return false;
        bool Ok = MdoServiceProject(P, Failure) && (Identity ?
            MdoServiceIdentity(P, Result, Failure) : MdoServiceCatalog(P, Id, Result));
        MdoProjectLeaseRelease(Lease);
        return Ok;
    }
    return MdoOperationFail(Failure, 404u, "route_not_found", "Unknown service endpoint");
}

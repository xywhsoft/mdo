#include "internal.h"
#include "../../include/mdo/update.h"
#include "../../include/mdo/remote.h"
#include "../../include/mdo/version.h"

static bool MdoApiUpdateStatus(MdoApiContext* Context)
{
    MdoUpdateStatus Status;
    if (!MdoUpdateGetStatus(&Status)) return MdoApiReplyError(Context,503,"update_unavailable","Update manager unavailable",NULL);
    char Code[9],LocalCode[9]; MdoVersionCodeFormat(Status.VersionCode,Code); MdoVersionCodeFormat(MDO_VERSION_CODE,LocalCode);
    xvalue* Data = xrtValueObject();
    bool Ok = Data && MdoApiValueSetBool(Data,"enabled",Status.Enabled) &&
        MdoApiValueSetBool(Data,"remote_install",true) &&
        MdoApiValueSetBool(Data,"busy",Status.Busy) && MdoApiValueSetBool(Data,"ready",Status.Ready) &&
        MdoApiValueSetBool(Data,"available",Status.Available) &&
        MdoApiValueSetBool(Data,"required",Status.Required) &&
        MdoApiValueSetBool(Data,"blocked",Status.Enabled && Status.Required && Status.Available) &&
        MdoApiValueSetString(Data,"status",Status.State) &&
        MdoApiValueSetString(Data,"platform",Status.Platform) &&
        MdoApiValueSetString(Data,"edition",Status.Edition) && MdoApiValueSetUInt(Data,"build_id",Status.BuildId) &&
        MdoApiValueSetString(Data,"local_version_code",LocalCode) &&
        MdoApiValueSetString(Data,"version_code",Status.HasVersionCode?Code:"") &&
        MdoApiValueSetString(Data,"local_sha256",Status.LocalHash) &&
        MdoApiValueSetString(Data,"sha256",Status.Hash) &&
        MdoApiValueSetUInt(Data,"size",Status.Bytes) && MdoApiValueSetString(Data,"notes",Status.Notes) &&
        MdoApiValueSetString(Data,"message",Status.Message) &&
        MdoApiValueSetString(Data,"last_install_message",Status.LastInstallMessage);
    if (!Ok) { xrtValueRelease(Data); return MdoApiReplyError(Context,503,"out_of_memory","Cannot read update status",NULL); }
    return MdoApiReplySuccessTake(Context,200,Data,NULL);
}
bool MdoApiUpdateRoute(MdoApiContext* Context)
{
    if(Context->Request->head->MethodCode==XHTTP_METHOD_POST) {
        MdoApiJsonBody Body={0};MdoApiBodyStatus Read=MdoApiJsonBodyRead(Context,&Body);char Edition[16]={0};xstrview View;
        bool Ok=Read==MDO_API_BODY_OK||Read==MDO_API_BODY_MISSING;
        if(Read==MDO_API_BODY_OK&&xrtValueObjectGet(Body.Value,XRT_STR_LITERAL("edition"))) {
            Ok=xrtValueGetString(xrtValueObjectGet(Body.Value,XRT_STR_LITERAL("edition")),&View)&&View.Size<16&&!memchr(View.Data,0,View.Size);
            if(Ok)memcpy(Edition,View.Data,View.Size);
        }
        MdoApiJsonBodyUnit(&Body);Ok=Ok&&(Edition[0]?MdoUpdateCheckEdition(Edition):MdoUpdateCheck());
        if(!Ok)return MdoApiReplyError(Context,409,"update_busy","Update is disabled or busy",NULL);
    }
    return MdoApiUpdateStatus(Context);
}
bool MdoApiUpdateDownloadRoute(MdoApiContext* Context)
{
    if (Context->Request->head->MethodCode == XHTTP_METHOD_DELETE) MdoUpdateCancel();
    else if (!MdoUpdateDownload()) return MdoApiReplyError(Context,409,"update_busy","Check for an update before downloading",NULL);
    return MdoApiUpdateStatus(Context);
}
bool MdoApiUpdateInstallRoute(MdoApiContext* Context)
{
    const xhttpfield* Field = NULL;
    xhttpnext Next = xrtHttpFieldGetUnique(Context->Request->head->Fields,
        Context->Request->head->FieldCount,XRT_STR_LITERAL("X-Mdo-Control-Install"),&Field);
    bool Accepted;
    if (Next == XHTTP_NEXT_ERROR || (Next == XHTTP_NEXT_ITEM &&
        (!Field || !MdoRemoteInstallConsume(Field->Value))))
        return MdoApiReplyError(Context,403,"remote_install_denied","Remote control authorization is no longer valid",NULL);
    if (Next == XHTTP_NEXT_ITEM) {
        MdoApiJsonBody Body={0}; xstrview Hash={0}; char Expected[65]={0};
        bool Ok = MdoApiJsonBodyRead(Context,&Body)==MDO_API_BODY_OK &&
            xrtValueGetString(xrtValueObjectGet(Body.Value,XRT_STR_LITERAL("sha256")),&Hash) && Hash.Size==64;
        if (Ok) memcpy(Expected,Hash.Data,64);
        MdoApiJsonBodyUnit(&Body);
        if (!Ok) return MdoApiReplyError(Context,400,"remote_install_confirmation_required","Confirm the verified package on the controller",NULL);
        if (!MdoRemoteCanRestart())
            return MdoApiReplyError(Context,409,"remote_restart_unavailable","Cannot restore this login and remote identity after restart",NULL);
        Accepted = MdoUpdateInstallRemote(Expected);
    } else Accepted = MdoUpdateInstall();
    if (!Accepted) return MdoApiReplyError(Context,409,"update_not_ready","Download and verify the update first",NULL);
    MdoUpdateStatus Status; MdoUpdateGetStatus(&Status);
    xvalue* Data = xrtValueObject(); MdoApiValueSetString(Data,"status",Status.State);
    return MdoApiReplySuccessTake(Context,202,Data,NULL);
}
bool MdoApiUpdateExitRoute(MdoApiContext* Context)
{
    if (!MdoUpdateExit()) return MdoApiReplyError(Context,409,"update_busy","Exit is unavailable or an update operation is busy",NULL);
    return MdoApiUpdateStatus(Context);
}

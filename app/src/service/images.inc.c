#include "../application/image.h"
#include "../../include/mdo/attachments.h"

static void MdoServiceImagePath(const MdoServicePrincipal* P, cstr Id, char Path[128])
{
    snprintf(Path,128,"service/apps/%s/images/%s.json",P->Application,Id);
}

/* Only a receipt issued to this app in this exact session grants the right to
 * attach an image. A local draft's ID alone never constitutes a grant. */
bool MdoServiceImages(const MdoServicePrincipal* P, cstr Session, const char Ids[4][33],
    size_t Count, bool VerifyBytes)
{
    if (Count>4 || (Count && !(P->Scopes&MDO_SERVICE_FILES))) return false;
    for (size_t i=0; i<Count; ++i) {
        if (!MdoServiceHexId(Ids[i],32)) return false;
        char Path[128], Hash[65];
        MdoServiceImagePath(P,Ids[i],Path);
        xvalue* Receipt=NULL;
        bool Ok=MdoServiceRead(Path,2048u,&Receipt) && Receipt &&
            SdkField(Receipt,"session_id") && !strcmp(Session,SdkField(Receipt,"session_id")) &&
            SdkField(Receipt,"attachment_id") && !strcmp(Ids[i],SdkField(Receipt,"attachment_id"));
        if (Ok && VerifyBytes) {
            char* Data=NULL;
            size_t Size=0;
            cstr Mime=NULL;
            Ok=MdoAttachmentReadForRun(P->Project,Session,Ids[i],&Data,&Size,&Mime) &&
                MdoServiceDigest(Data,Size,Hash) && SdkField(Receipt,"digest") &&
                !strcmp(Hash,SdkField(Receipt,"digest"));
            xrtFree(Data);
        }
        xrtValueRelease(Receipt);
        if (!Ok) return false;
    }
    return true;
}

bool MdoServiceUpload(MdoServiceRequest* R, uint16* Status, xvalue** Result, MdoOperationFailure* F)
{
    if (!R->Image || !R->ImageSize) return MdoServiceInvalid(F,"An image body is required");
    R->Input=MdoServiceQuery(R->Target.Query,"session_id",F);
    cstr Session=SdkField(R->Input,"session_id");
    if (!MdoServiceHexId(Session,32)) return MdoServiceInvalid(F,"Specify the active session_id");
    char Hash[65], Path[128];
    if (!MdoServiceDigest(R->Image,R->ImageSize,Hash) || !SdkPut(R->Input,"digest",Hash) ||
        !xrtValueObjectSetNew(R->Input,XRT_STR_LITERAL("type"),xrtValueString(R->ImageType))) return false;
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,MDO_SERVICE_FILES,true,false,F)) return false;
    MdoSessionInfo Info;
    MdoStoredImage Image={0};
    bool Ok=MdoServiceFindSession(&T,Session,&Info,F) &&
        (Info.Status==MDO_SESSION_ACTIVE || MdoServiceMissing(F)) &&
        MdoServiceIntent(&T,R,"upload",F);
    if (Ok && T.Repeated) {
        cstr Saved=SdkField(T.Intent,"attachment_id");
        Ok=MdoServiceHexId(Saved,32);
        if (Ok) memcpy(Image.Id,Saved,33);
    } else if (Ok) {
        Ok=MdoServiceRandom(Image.Id,16) && SdkPut(T.Intent,"attachment_id",Image.Id) &&
            SdkPut(T.Intent,"session_id",Session) && SdkPut(T.Intent,"digest",Hash) &&
            MdoServiceSaveIntent(&T,F);
    }
    if (Ok) Ok=MdoStoreImage(R->Caller.Project,Session,"",R->ImageType,R->Image,R->ImageSize,&Image,F);
    if (Ok) {
        F->MayHaveExecuted=true;
        MdoServiceImagePath(&R->Caller,Image.Id,Path);
        *Result=xrtValueObject();
        Ok=MdoServiceWrite(Path,2048u,T.Intent) && *Result && SdkPut(*Result,"attachment_id",Image.Id) &&
            SdkPut(*Result,"session_id",Session) && SdkPut(*Result,"mime_type",Image.Mime) &&
            SdkPutUInt(*Result,"bytes",R->ImageSize);
        *Status=Image.Replay ? 200u : 201u;
    }
    MdoServiceEnd(&T);
    return Ok;
}

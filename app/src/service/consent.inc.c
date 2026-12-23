#include "../application/submission.h"

#include "sharing.inc.c"

/* Only invoked from the local connector, never via a service token. The
 * application stripe serializes consent with lookup, submission and replay. */
static bool MdoConsentList(MdoServiceTransaction* T, const xvalue* Input, xvalue* Result)
{
    const xvalue* Items=SdkGet(T->Sessions,"items");
    uint64 Cursor=MdoServiceNumber(Input,"cursor");
    size_t End=xrtValueCount(Items);
    if (Cursor && Cursor<End) End=(size_t)Cursor;
    xvalue* Rows=xrtValueArray();
    bool Ok=Rows!=NULL;
    size_t Scanned=0;
    while (Ok && End && Scanned++<50u) {
        const xvalue* Entry=xrtValueArrayGet(Items,--End);
        MdoSessionInfo Info;
        if (!MdoServiceSessionVisible(T->Principal,Entry,&Info)) continue;
        xvalue* Row=MdoServiceSessionView(&Info,Entry);
        MdoRunInfo Run={.Size=sizeof(Run)};
        bool Running=MdoRunGetActive(Info.ProjectId,Info.Id,&Run) && MdoServiceReservedRun(Run.Turn.Id);
        /* Read-only grants use an alias externally. The local operator must
         * open the actual session, never navigate to that public alias. */
        Ok=Row && SdkPut(Row,"local_session_id",Info.Id) && MdoServicePutBool(Row,"explicit",SdkField(Entry,"mode")!=NULL) &&
            MdoServicePutBool(Row,"taken",MdoServiceBool(Entry,"taken")) &&
            MdoServicePutBool(Row,"running",Running) && xrtValueArrayAppend(Rows,Row);
        xrtValueRelease(Row);
    }
    Ok=Ok && xrtValueObjectSet(Result,XRT_STR_LITERAL("items"),Rows) &&
        (!End || SdkPutUInt(Result,"next_cursor",End));
    xrtValueRelease(Rows);
    return Ok;
}

static bool MdoConsentChange(MdoServiceTransaction* T, cstr Action, const xvalue* Input,
    xvalue* Result, MdoOperationFailure* F)
{
    cstr Id=SdkField(Input,"session_id");
    if (!Id || !*Id || strlen(Id)>=MDO_SESSION_ID_CAPACITY || (strcmp(Action,"share") && !MdoServiceHexId(Id,32))) return MdoServiceInvalid(F,"Specify the session");
    uint64 Version=MdoServiceNumber(T->Sessions,"consent_revision"), Expected=0;
    if (!SdkUInt(SdkGet(Input,"consent_revision"),&Expected) || Expected!=Version)
        return MdoOperationFail(F,409,"consent_changed","Refresh this application's shared sessions");
    if (!strcmp(Action,"share")) return MdoConsentShare(T,Id,Input,Version,Result,F);
    bool Revoke=!strcmp(Action,"unshare");
    bool Hold=!strcmp(Action,"takeover") || Revoke, Release=!strcmp(Action,"handback");
    bool Stop=MdoServiceBool(Input,"stop");
    if ((!Hold && !Release) || (Release && !MdoServiceBool(Input,"confirm")) || (!Hold && Stop))
        return MdoServiceInvalid(F,"Confirm sharing the full session before returning control");
    xvalue* Entry=MdoServiceBinding(T,"session_id",Id);
    MdoSessionInfo Info;
    if (!MdoServiceSessionVisible(T->Principal,Entry,&Info)) return MdoServiceMissing(F);
    if (Revoke && !SdkField(Entry,"mode"))
        return MdoServiceInvalid(F,"Only explicit shares may be revoked");
    if (!Revoke && MdoServiceBool(Entry,"taken")==Hold)
        return MdoOperationFail(F,409,"consent_changed","The session state changed");
    if ((Revoke && !MdoServicePutBool(Entry,"revoked",true)) ||
        !MdoServicePutBool(Entry,"taken",Hold) ||
        !SdkPutUInt(T->Sessions,"consent_revision",Version+1u) ||
        !MdoServiceWrite(T->SessionsPath,MDO_SERVICE_SESSIONS_LIMIT,T->Sessions)) return false;
    F->MayHaveExecuted=true;
    if (MdoServiceReservedSession(Id) && !MdoSubmissionServiceHold(Info.ProjectId,Id,Hold)) return MdoServiceUnavailable(F);
    if (MdoServiceReservedSession(Id) && (Stop || Revoke)) {
        MdoRunInfo Active={.Size=sizeof(Active)};
        xwork_error Error={0};
        if (MdoRunGetActive(Info.ProjectId,Id,&Active) && MdoServiceReservedRun(Active.Turn.Id) &&
            !MdoRunCancel(Active.Id,NULL,&Error) && MdoRunGetInfo(Active.Id,&Active) && !Active.Terminal)
            return MdoOperationFail(F,409,"stop_pending","Review the active run locally");
    }
    return SdkPut(Result,"session_id",Id) && MdoServicePutBool(Result,"taken",Hold);
}

bool MdoServiceConsent(const xvalue* Input, xvalue** Result, MdoOperationFailure* F)
{
    MdoServicePrincipal P;
    if (!MdoServiceFields(Input,"action revision app_id consent_revision session_id cursor confirm stop mode context"))
        return MdoServiceInvalid(F,"Unexpected consent field");
    if (!MdoServiceLocalApp(SdkField(Input,"app_id"),MdoServiceNumber(Input,"revision"),&P,F)) return false;
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&P,0,false,false,F)) return false;
    cstr Action=SdkField(Input,"action");
    *Result=xrtValueObject();
    bool Ok=*Result && MdoServiceSessionsOpen(&T,F) &&
        (!strcmp(Action,"bindings") ? MdoConsentList(&T,Input,*Result) :
            MdoConsentChange(&T,Action,Input,*Result,F)) &&
        SdkPutUInt(*Result,"consent_revision",MdoServiceNumber(T.Sessions,"consent_revision"));
    MdoServiceEnd(&T);
    if (!Ok) {
        xrtValueRelease(*Result);
        *Result=NULL;
        if (!F->Status) MdoServiceUnavailable(F);
    }
    return Ok;
}

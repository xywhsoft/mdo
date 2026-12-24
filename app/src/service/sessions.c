#include <stdio.h>
#include "runs.h"
#include "job.h"
#include "../application/session_create.h"

#define MDO_SERVICE_SESSIONS_LIMIT (4u*1024u*1024u)

bool MdoServiceRouteId(xstrview Path, cstr Prefix, char Id[33], xstrview* Rest)
{
    size_t Size = strlen(Prefix);
    if (Path.Size < Size+32u || memcmp(Path.Data, Prefix, Size)) return false;
    memcpy(Id, Path.Data+Size, 32u);
    Id[32]=0;
    *Rest = xrtStrViewN(Path.Data+Size+32u, Path.Size-Size-32u);
    return MdoServiceHexId(Id, 32u);
}

static bool MdoServiceSessionsOpen(MdoServiceTransaction* T, MdoOperationFailure* Failure)
{
    if (T->Sessions) return true;
    snprintf(T->SessionsPath, sizeof(T->SessionsPath), "service/apps/%s/sessions.json", T->Principal->Application);
    bool Ok=MdoServiceReadSized(T->SessionsPath,MDO_SERVICE_SESSIONS_LIMIT,&T->Sessions,
        &T->SessionsBytes,T->ReadCache);
    if (!T->Sessions && T->ReadCache) MdoBindingCacheClear(T->ReadCache);
    if (!Ok) return MdoServiceUnavailable(Failure);
    if (!T->Sessions) {
        T->Sessions = xrtValueObject();
        if (!T->Sessions || !SdkPut(T->Sessions, "app_id", T->Principal->Application) ||
            !xrtValueObjectSetNew(T->Sessions, XRT_STR_LITERAL("items"), xrtValueArray())) return MdoServiceUnavailable(Failure);
    }
    cstr App = SdkField(T->Sessions, "app_id");
    if (App && !strcmp(App,T->Principal->Application) && xrtValueType(SdkGet(T->Sessions,"items"))==XVALUE_ARRAY)
        return true;
    if (T->ReadCache) MdoBindingCacheClear(T->ReadCache);
    return MdoServiceUnavailable(Failure);
}

/* Check both quotas before saving an intent or creating a native session.
 * Allow 4 KiB for the completed row (IDs, escaped external/Agent names,
 * counters and consent metadata). Only measure escaped excerpts near the
 * byte limit. The file size is from the same handle as the binding list. */
static bool MdoServiceCanAddBinding(const MdoServiceTransaction* T,
    const xvalue* Context, MdoOperationFailure* F)
{
    if (xrtValueCount(SdkGet(T->Sessions,"items"))>=8192u)
        return MdoOperationFail(F,409,"session_limit","Application session limit reached");
    size_t Need=4096u;
    if (Context) {
        xstrview Text;
        if (!xrtValueGetString(Context,&Text) || Text.Size>16384u) return MdoServiceUnavailable(F);
        if (T->SessionsBytes+Need+6u*Text.Size+2u<=MDO_SERVICE_SESSIONS_LIMIT) return true;
        size_t Size=0;
        char* Json=xrtJsonStringify(Context,false,&Size);
        if (!Json) return MdoServiceUnavailable(F);
        xrtSecureZero(Json,Size);
        xrtFree(Json);
        Need+=Size;
    }
    return T->SessionsBytes+Need<=MDO_SERVICE_SESSIONS_LIMIT ||
        MdoOperationFail(F,409,"session_limit","Application session storage limit reached");
}

static xvalue* MdoServiceBinding(MdoServiceTransaction* T, cstr Field, cstr Value)
{
    const xvalue* Items = SdkGet(T->Sessions, "items");
    for (size_t i=xrtValueCount(Items); i; --i) {
        xvalue* Entry = xrtValueArrayGet(Items, i-1u);
        cstr Text = SdkField(Entry, Field);
        if (Text && !strcmp(Text, Value)) return Entry;
    }
    return NULL;
}

static bool MdoServiceNativeSession(const MdoServicePrincipal* P, cstr Agent, cstr Id, cstr Title,
    bool SkipBaseline, MdoSessionInfo* Info, bool* Matched, MdoOperationFailure* Failure)
{
    MdoSessionCreateOptions Options;
    MdoSessionCreateOptionsInit(&Options);
    Options.ProjectId = P->Project;
    Options.RequestedId = Id;
    Options.Title = Title ? Title : "Service";
    Options.Agent.AgentId = Agent;
    Options.Agent.ModelId = P->Model;
    Options.Agent.PermissionProfile = "read-only";
    Options.SkipGitBaseline = SkipBaseline;
    return MdoResolveSession(&Options,Info,Matched,Failure);
}

static bool MdoConsentLoad(const MdoServicePrincipal* P, cstr Id, MdoSessionInfo* Info, bool* Storage)
{
    xwork_error Error={0};
    if (Storage) xrtClearError();
    MdoSession* Session=MdoSessionLoad(P->Project,Id,&Error);
    if (!Session) {
        if (Storage && Error.eCode==XWORK_ERROR_IO) {
            xerrkind Kind=xrtErrorKind(xrtGetError());
            *Storage=Kind==XERR_IO || Kind==XERR_AGAIN || Kind==XERR_TIMEOUT;
        }
        return false;
    }
    Info->Size=sizeof(*Info);
    bool Ok=MdoSessionGetInfo(Session,Info) && Info->Status!=MDO_SESSION_TRASH &&
        !strcmp(Info->ProjectId,P->Project) && !strcmp(Info->Id,Id);
    MdoSessionRelease(Session);
    return Ok;
}

static bool MdoServiceInspectSession(const MdoServicePrincipal* P, const xvalue* Entry,
    MdoSessionInfo* Info, bool* Storage)
{
    cstr Id = SdkField(Entry, "session_id");
    cstr Mode=SdkField(Entry,"mode"), Source=SdkField(Entry,"source_id");
    if (MdoServiceBool(Entry,"revoked") || !MdoServiceHexId(Id,32u) ||
        (!MdoServiceReservedSession(Id) && (!Mode || strcmp(Mode,"read"))) ||
        !MdoServiceNumber(Entry,"created") || !SdkGet(Entry,"epoch")) return false;
    if (Mode && !strcmp(Mode,"read")) {
        Id=SdkField(Entry,"local_id");
        if (!Id || MdoServiceReservedSession(Id)) return false;
    }
    if (Source) {
        MdoSessionInfo Origin;
        if (!MdoConsentLoad(P,Source,&Origin,Storage) ||
            Origin.AccessEpoch!=MdoServiceNumber(Entry,"source_epoch") ||
            (uint64)Origin.CreatedAt!=MdoServiceNumber(Entry,"source_created")) return false;
    }
    return MdoConsentLoad(P,Id,Info,Storage) && Info->AccessEpoch==MdoServiceNumber(Entry,"epoch") &&
        (uint64)Info->CreatedAt==MdoServiceNumber(Entry,"created");
}

static bool MdoServiceSessionVisible(const MdoServicePrincipal* P, const xvalue* Entry, MdoSessionInfo* Info)
{
    return MdoServiceInspectSession(P,Entry,Info,NULL);
}

static bool MdoServiceSessionAccess(MdoServiceTransaction* T, const xvalue* Entry, MdoOperationFailure* F)
{
    /* A question answer or follow-up can drive another tool call. Never let
     * a conversation-only key supply input to an execution session. */
    T->Execute=MdoServiceBool(Entry,"execute");
    if (T->Execute && (T->Required & (MDO_SERVICE_SUBMIT|MDO_SERVICE_ANSWER|MDO_SERVICE_FILES)) &&
        !(T->Principal->Scopes & MDO_SERVICE_EXECUTE))
        return MdoOperationFail(F,403,"scope_required","This session requires the execute scope");
    if (MdoServiceBool(Entry,"taken"))
        return MdoOperationFail(F,409,"session_taken_over","The local owner has taken over this session");
    cstr Mode=SdkField(Entry,"mode");
    if (Mode && strcmp(Mode,"control")) {
        uint32 Allowed=MDO_SERVICE_READ;
        if (!strcmp(Mode,"continue")) Allowed|=MDO_SERVICE_SUBMIT|MDO_SERVICE_FILES;
        if (T->Required & ~Allowed)
            return MdoOperationFail(F,403,"session_scope_required","The session grant does not allow this action");
    }
    return true;
}

/* In-flight work may finish with the listener switched off. Revalidate the
 * original identity on each provider attempt, including automatic retries.
 * Read the atomic consent snapshot without the submission lock. A takeover
 * may elect to keep the current turn, whereas unsharing invalidates it. */
static bool MdoServiceCheckWork(cstr Id,cstr Project,cstr Session,cstr Agent,bool* Storage)
{
    MdoServicePrincipal P={0};
    MdoServiceTransaction T={.Principal=&P};
    MdoOperationFailure F={0};
    xvalue* Job=NULL;
    MdoSessionInfo Info;
    bool MetaIO=false, Read=MdoServiceJobRead(Id,false,&Job);
    bool Ok=Read && Job &&
        MdoServiceGrant(SdkField(Job,"app_id"),SdkField(Job,"key_id"),
            MdoServiceNumber(Job,"policy"),false,&P) &&
        MdoServiceHexId(SdkField(Job,"session_id"),32) && MdoServiceProject(&P,&F) &&
        (Read=MdoServiceSessionsOpen(&T,&F)) &&
        MdoServiceInspectSession(&P,MdoServiceBinding(&T,"session_id",SdkField(Job,"session_id")),&Info,&MetaIO) &&
        Info.Status==MDO_SESSION_ACTIVE && MdoServiceAgentAllowed(&P,Info.AgentId) &&
        (!Project || (MdoServiceBool(Job,"execute") && !strcmp(Project,P.Project) &&
            !strcmp(Session,Info.Id) && !strcmp(Agent,Info.AgentId))) &&
        (!MdoServiceBool(Job,"execute") || ((P.Scopes & MDO_SERVICE_EXECUTE) &&
            MdoServiceBool(MdoServiceBinding(&T,"session_id",Info.Id),"execute") &&
            SdkField(Job,"agent_id") && !strcmp(Info.AgentId,SdkField(Job,"agent_id"))));
    if (Storage) *Storage=!Read || MetaIO || F.Status==503u;
    xrtValueRelease(T.Sessions);
    xrtValueRelease(Job);
    return Ok;
}

bool MdoServiceWorkActive(cstr Id,bool* Storage)
{
    return MdoServiceCheckWork(Id,NULL,NULL,NULL,Storage);
}

bool MdoServiceExecutionActive(cstr Id,cstr Project,cstr Session,cstr Agent)
{
    return Project && Session && Agent && MdoServiceReservedRun(Id) &&
        MdoServiceCheckWork(Id,Project,Session,Agent,NULL);
}

bool MdoServiceFindSession(MdoServiceTransaction* T, cstr Id,
    MdoSessionInfo* Info, MdoOperationFailure* Failure)
{
    if (!MdoServiceSessionsOpen(T, Failure)) return false;
    const xvalue* Entry=MdoServiceHexId(Id,32) ? MdoServiceBinding(T,"session_id",Id) : NULL;
    bool Storage=false;
    if (!MdoServiceInspectSession(T->Principal,Entry,Info,&Storage))
        return Storage ? MdoServiceUnavailable(Failure) : MdoServiceMissing(Failure);
    cstr Bound=SdkField(Entry,"agent_id");
    if ((T->Required & MDO_SERVICE_SUBMIT) && Bound && strcmp(Bound,Info->AgentId))
        return MdoOperationFail(Failure,409,"agent_conflict","Local session Agent has changed");
    return MdoServiceSessionAccess(T,Entry,Failure);
}

/* A busy application must not acquire an empty session or consume the
 * first shared excerpt. Explicit POST /sessions has no run to admit. */
static bool MdoServiceBindIntent(MdoServiceTransaction* T, cstr Id, MdoOperationFailure* Failure)
{
    cstr Run=SdkField(T->Intent,"run_id");
    return (!Run || MdoServicePreparePending(T,Run,Failure)) &&
        SdkPut(T->Intent,"session_id",Id) && MdoServiceSaveIntent(T,Failure);
}

/* Persist the selected ID before creating the native session. A deleted
 * published binding is never silently recreated, even with another key. */
bool MdoServiceSelectSession(MdoServiceTransaction* T, const xvalue* Input,
    MdoSessionInfo* Info, bool* Created, MdoOperationFailure* Failure)
{
    const MdoServicePrincipal* P = T->Principal;
    cstr Project = SdkField(Input, "project_id"), Id = SdkField(Input, "session_id");
    cstr External = SdkField(Input, "external_id"), Title = SdkField(Input, "title");
    cstr Agent=SdkField(Input,"agent_id");
    *Created = false;
    if (SdkGet(Input,"agent_id") && !MdoServiceText(Agent,MDO_SESSION_IDENTITY_CAPACITY-1u))
        return MdoServiceInvalid(Failure,"Invalid agent_id");
    if (Agent && !MdoServiceAgentAllowed(P,Agent))
        return MdoOperationFail(Failure,403,"agent_not_allowed","Agent is outside the application grant");
    if ((SdkGet(Input, "external_id") && !MdoServiceText(External, 256u)) ||
        (SdkGet(Input, "title") && !MdoServiceText(Title, MDO_SESSION_TITLE_CAPACITY-1u)) ||
        (SdkGet(Input, "session_id") && (!MdoServiceHexId(Id,32u) || External || SdkGet(Input,"project_id"))) ||
        (SdkGet(Input, "project_id") && !Project))
        return MdoServiceInvalid(Failure, "Use a session ID or a project and external ID");
    if (Project && strcmp(P->Project, Project)) return MdoServiceMissing(Failure);
    if (!MdoServiceSessionsOpen(T, Failure)) return false;
    bool Reserved = false;
    if (T->Repeated) {
        Id = SdkField(T->Intent, "session_id");
        if (!MdoServiceHexId(Id,32u)) return MdoServiceUnavailable(Failure);
        Reserved = MdoServiceBool(T->Intent, "new_session");
    }
    xvalue* Entry = Id ? MdoServiceBinding(T, "session_id", Id) :
        External ? MdoServiceBinding(T, "external_id", External) : NULL;
    if (Entry && MdoServiceNumber(Entry, "created")) {
        if (!MdoServiceSessionVisible(P, Entry, Info)) return MdoServiceMissing(Failure);
        if (!MdoServiceSessionAccess(T,Entry,Failure)) return false;
        cstr Bound=SdkField(Entry,"agent_id");
        if ((Bound && strcmp(Bound,Info->AgentId)) || (Agent && strcmp(Agent,Info->AgentId)))
            return MdoOperationFail(Failure,409,"agent_conflict","Start a new session to change the Agent");
        if (!MdoServiceAgentAllowed(P,Info->AgentId))
            return MdoOperationFail(Failure,403,"agent_not_allowed","The session Agent is no longer authorized");
        return T->Repeated || MdoServiceBindIntent(T,Info->Id,Failure);
    }
    if (Entry && !Reserved)
        return MdoOperationFail(Failure,409,"session_pending","Retry the original request to finish session creation");
    if (Id && !Reserved) return MdoServiceMissing(Failure);
    if (Reserved && (!MdoServiceReservedSession(Id) || (External && MdoServiceBinding(T, "external_id", External) != Entry)))
        return MdoServiceMissing(Failure);
    /* Bind the selected role and execution mode before creating native state.
     * A later default change or a replay under another key must not promote it. */
    bool Skip=!(P->Scopes & MDO_SERVICE_EXECUTE) && MdoServiceSkipGitBaseline(P);
    if (Reserved) {
        Agent=SdkField(T->Intent,"agent_id");
        if (!Agent) Agent="mdo.default";
        T->Execute=MdoServiceBool(T->Intent,"execute");
        /* Both the saved intent and the current grant must allow skipping.
         * Older intents have no flag and always capture. */
        Skip=Skip && !T->Execute && MdoServiceBool(T->Intent,"skip_git_baseline");
    } else {
        if (!Agent) Agent=P->Agent;
        T->Execute=(P->Scopes & MDO_SERVICE_EXECUTE)!=0;
        if (!SdkPut(T->Intent,"agent_id",Agent) || !MdoServicePutBool(T->Intent,"execute",T->Execute) ||
            (Skip && !MdoServicePutBool(T->Intent,"skip_git_baseline",true)))
            return MdoServiceUnavailable(Failure);
    }
    if (!MdoServiceAgentAllowed(P,Agent) || (T->Execute && !(P->Scopes&MDO_SERVICE_EXECUTE)))
        return MdoOperationFail(Failure,403,"scope_required","The original execution grant is required");
    if (!MdoServiceAgentAvailable(Agent))
        return MdoOperationFail(Failure,409,"agent_unavailable","The authorized main Agent is not available");
    if (!Entry && !MdoServiceCanAddBinding(T,NULL,Failure)) return false;
    char NewId[33];
    if (!Id) {
        if (!MdoServiceRandom(NewId,16u)) return false;
        memcpy(NewId, MDO_SERVICE_SESSION_PREFIX, sizeof(MDO_SERVICE_SESSION_PREFIX)-1u);
        Id = NewId;
        if (!MdoServicePutBool(T->Intent, "new_session", true) ||
            !MdoServiceBindIntent(T,Id,Failure)) return false;
    }
    if (!Entry) {
        xvalue* Items = xrtValueObjectGet(T->Sessions, XRT_STR_LITERAL("items"));
        if (!xrtValueArrayAppendNew(Items, xrtValueObject())) return false;
        Entry = xrtValueArrayGet(Items, xrtValueCount(Items)-1u);
        if (!Entry || !SdkPut(Entry, "session_id", Id) || (External && !SdkPut(Entry, "external_id", External)) ||
            !MdoServiceWrite(T->SessionsPath, MDO_SERVICE_SESSIONS_LIMIT, T->Sessions)) return false;
    }
    bool Matched=false;
    if (!MdoServiceNativeSession(P,Agent,Id,Title,Skip,Info,&Matched,Failure)) return false;
    if (strcmp(Agent,Info->AgentId) || (Matched && (!Reserved || Info->AccessEpoch || Info->Status != MDO_SESSION_ACTIVE)))
        return MdoServiceMissing(Failure);
    if (!SdkPut(Entry,"agent_id",Agent) || !MdoServicePutBool(Entry,"execute",T->Execute) ||
        !SdkPutUInt(Entry, "created", (uint64)Info->CreatedAt) || !SdkPutUInt(Entry, "epoch", Info->AccessEpoch) ||
        !MdoServiceWrite(T->SessionsPath, MDO_SERVICE_SESSIONS_LIMIT, T->Sessions))
        return MdoServiceUnavailable(Failure);
    *Created = !Matched;
    return true;
}

static xvalue* MdoServiceSessionView(const MdoSessionInfo* Info, const xvalue* Entry)
{
    xvalue* View = xrtValueObject();
    cstr External = SdkField(Entry, "external_id");
    if (View && SdkPut(View,"session_id",SdkField(Entry,"session_id")) && SdkPut(View,"project_id",Info->ProjectId) &&
        (!MdoServiceReservedSession(Info->Id) || SdkPut(View,"agent_id",Info->AgentId)) &&
        MdoServicePutBool(View,"execute",MdoServiceBool(Entry,"execute")) &&
        (!SdkField(Entry,"mode") || SdkPut(View,"mode",SdkField(Entry,"mode"))) &&
        SdkPutUInt(View,"revision",Info->Revision) && SdkPut(View,"title",Info->Title) &&
        SdkPut(View,"status",Info->Status==MDO_SESSION_ACTIVE ? "active" : "archived") &&
        (!External || SdkPut(View,"external_id",External))) return View;
    xrtValueRelease(View);
    return NULL;
}

static bool MdoServiceSessionsList(MdoServiceTransaction* T, xstrview Query,
    xvalue** Result, MdoOperationFailure* Failure)
{
    xvalue* Params = MdoServiceQuery(Query, "project_id external_id cursor limit", Failure);
    if (!Params) return false;
    cstr Project = SdkField(Params,"project_id"), External = SdkField(Params,"external_id");
    cstr Cursor = SdkField(Params,"cursor");
    size_t Limit;
    bool Ok = MdoServicePageLimit(Params,&Limit,Failure) && MdoServiceSessionsOpen(T,Failure);
    if (Ok && Project && strcmp(Project,T->Principal->Project)) Ok = MdoServiceMissing(Failure);
    const xvalue* Items = SdkGet(T->Sessions,"items");
    xvalue* List = xrtValueArray();
    *Result = xrtValueObject();
    Ok = Ok && List && *Result;
    bool Ready = !Cursor;
    for (size_t i=xrtValueCount(Items); Ok && i; --i) {
        const xvalue* Entry = xrtValueArrayGet(Items,i-1u);
        cstr Id = SdkField(Entry,"session_id");
        if (!Ready) { Ready = Id && !strcmp(Id,Cursor); continue; }
        if (External && (!SdkField(Entry,"external_id") || strcmp(External,SdkField(Entry,"external_id")))) continue;
        MdoSessionInfo Info;
        if (MdoServiceBool(Entry,"taken") || !MdoServiceSessionVisible(T->Principal,Entry,&Info)) continue;
        xvalue* Item = MdoServiceSessionView(&Info,Entry);
        Ok = Item && xrtValueArrayAppendNew(List,Item);
        if (Ok && xrtValueCount(List)==Limit) {
            if (i>1u) Ok = SdkPut(*Result,"next_cursor",Info.Id);
            break;
        }
    }
    if (Ok && !Ready) Ok = MdoServiceInvalid(Failure,"Unknown session cursor");
    Ok = Ok && xrtValueObjectSet(*Result,XRT_STR_LITERAL("items"),List);
    xrtValueRelease(List);
    xrtValueRelease(Params);
    return Ok;
}

/* Metadata revision does not advance on each conversation append. Include
 * the journal generation and event tail for optimistic reply preconditions. */
bool MdoServiceHistoryCheck(const MdoSessionInfo* Info, cstr Expected, xvalue* View, MdoOperationFailure* F)
{
    xwork_error Error={0};
    MdoSessionEventSnapshot* Page=MdoSessionEventReplay(Info->ProjectId,Info->Id,UINT64_MAX,1u,&Error);
    if (!Page) return MdoServiceUnavailable(F);
    char Base[256], Hash[65];
    int Size=snprintf(Base,sizeof(Base),"%s:%llu:%s:%llu",Info->Id,
        (unsigned long long)Info->Revision,MdoSessionEventSnapshotEpoch(Page),
        (unsigned long long)MdoSessionEventSnapshotLatestId(Page));
    MdoSessionEventSnapshotRelease(Page);
    if (Size<=0 || (size_t)Size>=sizeof(Base) || !MdoServiceDigest(Base,(size_t)Size,Hash))
        return MdoServiceUnavailable(F);
    if (Expected && strcmp(Expected,Hash))
        return MdoOperationFail(F,409,"history_changed","Read the current session before submitting this turn");
    return !View || SdkPut(View,"history_revision",Hash);
}

/* Only expose the public job ID for an active turn owned by this app.
 * A local participant may also be running in the same conversation. */
static bool MdoSessionActiveServiceJob(const MdoServicePrincipal* P,const MdoSessionInfo* Info,
    xvalue* View,MdoOperationFailure* Failure)
{
    MdoRunInfo Run={.Size=sizeof(Run)};
    if (!MdoRunGetActive(Info->ProjectId,Info->Id,&Run) || Run.Terminal ||
        !MdoServiceReservedRun(Run.Turn.Id)) return true;
    xvalue* Job=NULL;
    bool Ok=MdoServiceJobRead(Run.Turn.Id,false,&Job);
    if (Ok && SdkField(Job,"app_id") && !strcmp(P->Application,SdkField(Job,"app_id")) &&
        SdkField(Job,"session_id") && !strcmp(Info->Id,SdkField(Job,"session_id")))
        Ok=SdkPut(View,"active_run_id",Run.Turn.Id);
    xrtValueRelease(Job);
    return Ok || MdoServiceUnavailable(Failure);
}

bool MdoServiceSessionResource(MdoServiceRequest* R, cstr Id, uint16* Status,
    xvalue** Result, MdoOperationFailure* Failure)
{
    bool Create = R->Head->MethodCode == XHTTP_METHOD_POST;
    if (Create && (Id || !MdoServiceFields(R->Input,"project_id agent_id external_id title")))
        return MdoServiceInvalid(Failure,"Unsupported session creation field or path");
    if ((Create || Id) && R->Target.Query.Size) return MdoServiceInvalid(Failure,"Unexpected query");
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&R->Caller,Create ? MDO_SERVICE_SUBMIT : MDO_SERVICE_READ,Create,false,Failure)) return false;
    MdoSessionInfo Info;
    bool Ok, Created = false;
    if (Create || Id) {
        Ok = Create ? MdoServiceIntent(&T,R,"session",Failure) &&
            MdoServiceSelectSession(&T,R->Input,&Info,&Created,Failure) :
            MdoServiceFindSession(&T,Id,&Info,Failure);
        if (Ok) {
            *Result = MdoServiceSessionView(&Info,MdoServiceBinding(&T,"session_id",Id ? Id : Info.Id));
            Ok = *Result && MdoServiceHistoryCheck(&Info,NULL,*Result,Failure);
            if (Ok && !Create && !strcmp(Id,Info.Id))
                Ok=MdoSessionActiveServiceJob(&R->Caller,&Info,*Result,Failure);
            if (Created) *Status = 201u;
        }
    } else Ok = MdoServiceSessionsList(&T,R->Target.Query,Result,Failure);
    MdoServiceEnd(&T);
    return Ok;
}

#include "consent.inc.c"

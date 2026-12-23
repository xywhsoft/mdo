/* Private operator controls iterate the bounded pending set, never history.
 * Use the durable submission identity, including when the session has since
 * been taken over by the user. Only the owner can authorize a release. */
static bool MdoServiceResumeJob(MdoServiceTransaction* T, cstr Id, xvalue* Job,
    const MdoSubmissionTarget* Target, MdoOperationFailure* F)
{
    MdoServicePrincipal Original={0};
    MdoSessionInfo Info;
    if (!MdoServiceFindSession(T,Target->Session,&Info,F)) return false;
    if (!MdoServiceReauthorize(T->Principal->Application,SdkField(Job,"key_id"),
        MdoServiceNumber(Job,"policy"),&Original))
        return MdoOperationFail(F,409,"service_dispatch_denied","The original grant is no longer valid");
    MdoQueue Q;
    if (!MdoReadSubmissions(Target,&Q,F)) return false;
    size_t At=MdoQueueFind(&Q,Id);
    bool Pending=At!=SIZE_MAX && Q.Items[At].State==MDO_QUEUE_PENDING &&
        (!Q.Paused || At || !strcmp(Q.Error,"service_dispatch_denied") || !strcmp(Q.Error,"service_suspended"));
    MdoQueueRelease(&Q);
    if (!Pending) return MdoOperationFail(F,409,"queue_state_conflict","Inspect the queue or previous run locally");
    if (!SdkPutUInt(Job,"dispatch",Original.Dispatch) || !MdoServiceDispatchOpen(Job) ||
        !MdoServiceJobWrite(Id,false,Job)) return MdoServiceUnavailable(F);
    F->MayHaveExecuted=true;
    return MdoSubmissionServiceResume(Target,Id) ||
        MdoOperationFail(F,409,"queue_state_conflict","Reload the queue to confirm the current run");
}

static bool MdoServiceLocalJob(MdoServiceTransaction* T, cstr Id, bool Resume, bool Stop,
    xvalue* Rows, uint64* Changed, MdoOperationFailure* F)
{
    const MdoServicePrincipal* P=T->Principal;
    xvalue *Job=NULL,*View=NULL;
    bool Ok=MdoServiceJobRead(Id,true,&View);
    if (!Ok || MdoServiceBool(View,"terminal")) goto done;
    Ok=MdoServiceJobRead(Id,false,&Job);
    if (!Ok || !Job) goto done;
    cstr Session=SdkField(Job,"session_id");
    if (!MdoServiceJobOwned(P,Job) || !MdoServiceReservedSession(Session) ||
        !MdoServiceHexId(Session,32)) { Ok=false; goto done; }
    uint64 Native=0;
    if (View && (Stop || Resume)) goto done; /* Completed, awaiting storage. */
    if (!View) {
        View=xrtValueObject();
        Ok=View && MdoServiceRunState(P,Session,Id,View,&Native,F);
    }
    if (!Ok || MdoServiceBool(View,"terminal")) goto done;
    cstr State=SdkField(View,"status");
    if (!Stop && !Resume) {
        bool Waiting=!strcmp(State,"paused") || !strcmp(State,"queued");
        bool Suspended=Waiting && !MdoServiceDispatchOpen(Job);
        Ok=SdkPut(View,"run_id",Id) && SdkPut(View,"session_id",Session) &&
            (!Suspended || (SdkPut(View,"status","paused") && SdkPut(View,"reason","service_suspended"))) &&
            MdoServicePutBool(View,"suspended",Suspended) && xrtValueArrayAppend(Rows,View);
    } else {
        MdoSubmissionTarget Target;
        Ok=MdoSubmissionResolve(xrtStrView(P->Project),xrtStrView(Session),&Target) &&
            (Stop ? MdoCancelSubmission(&Target,Id,false,F) : MdoServiceResumeJob(T,Id,Job,&Target,F));
        if (Ok) ++*Changed;
    }
done:
    xrtValueRelease(Job);
    xrtValueRelease(View);
    return Ok;
}

bool MdoServiceLocalJobs(cstr App, uint64 Revision, cstr Only, cstr Action, xvalue* Rows,
    uint64* Changed, MdoOperationFailure* F)
{
    bool Resume=!strcmp(Action,"resume_job"), Stop=!strcmp(Action,"stop_job") || !strcmp(Action,"stop_all");
    MdoServicePrincipal P;
    if (!MdoServiceLocalApp(App,Revision,&P,F)) return false;
    MdoServiceTransaction T;
    if (!MdoServiceBegin(&T,&P,0,Resume || Stop,Stop,F)) return false;
    char Path[128];
    snprintf(Path,sizeof(Path),"service/apps/%s/pending.json",P.Application);
    xvalue* Index=NULL;
    bool Ok=MdoServiceRead(Path,MDO_SERVICE_PENDING_LIMIT,&Index);
    const xvalue* Items=SdkGet(Index,"items");
    bool Found=false;
    if (Index && (xrtValueType(Items)!=XVALUE_ARRAY || xrtValueCount(Items)>1000u)) Ok=false;
    bool Complete=Ok;
    for (size_t i=0; Ok && i<xrtValueCount(Items); ++i) {
        cstr Id=SdkText(xrtValueArrayGet(Items,i));
        if (!MdoServiceReservedRun(Id)) { Complete=false; continue; }
        if (Only && strcmp(Only,Id)) continue;
        Found=true;
        if (!MdoServiceLocalJob(&T,Id,Resume,Stop,Rows,Changed,F)) Complete=false;
    }
    xrtValueRelease(Index);
    MdoServiceEnd(&T);
    if (Only && (!Found || !*Changed) && Complete) return MdoServiceMissing(F);
    if (!Complete && !F->Status) return MdoServiceUnavailable(F);
    return Complete;
}

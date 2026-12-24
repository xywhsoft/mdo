#include "../../include/mdo/agents.h"

/* A stopped run still owns the bytes it changed. Detach before reading
 * final state so a retained background child cannot mutate a frozen review. */
static void TurnDetach(MdoTurnCapture* T)
{
    if (!T->Agent) return;
    MdoAgentTrackChanges(T->Agent,NULL);
    MdoAgentSessionRelease(T->Agent);
    T->Agent=NULL;
}

void MdoTurnCaptureFree(MdoTurnCapture* T)
{
    if (!T) return;
    TurnDetach(T);
    for (size_t i=0; i<T->Count; ++i) {
        TurnFileEntry* Item=T->Entries[i];
        xrtFree(Item->Before.Text);
        xrtFree(Item->After.Text);
        xrtFree(Item->Path);
        xrtFree(Item->External);
        xrtFree(Item);
    }
    if (T->Root) xrtRootClose(T->Root);
    xrtFree(T->Entries);
    xrtFree(T->Workspace);
    xrtFree(T->Home);
    xrtValueRelease(T->Index);
    xrtValueRelease(T->Receipt);
    xrtFree(T);
}

MdoTurnCapture* MdoApplicationTurnChangesBegin(const mdo_sdk_context_v1* C,
    uint64 NativeRun, MdoAgentSession* Session, bool CustomModel)
{
    if (!C->SessionId[0] || !SdkGitBaselineLock) return NULL;
    xerror* Saved=xrtTakeError();
    MdoTurnCapture* T=xrtCalloc(1,sizeof(*T));
    if (!T) goto done;
    /* Keep ordinary DOS paths for relative joins. xrtPathReal can yield
     * a Windows device path which xrtPathRelative cannot process. */
    T->Workspace=xrtPathAbs(C->Workspace);
    T->Root=T->Workspace ? xrtRootOpen(T->Workspace) : NULL;
    T->Index=xrtValueObject();
    T->Receipt=xrtValueObject();
    if (!T->Root || !T->Receipt || !T->Index) goto fail;
    MdoHomeSnapshot Home={0}; Home.Size=sizeof(Home);
    if (MdoHomeGetSnapshot(&Home) && Home.Path) {
        T->Home=xrtPathRelative(xrtStrView(T->Workspace),xrtStrView(Home.Path),XPATH_NATIVE);
        TurnSlash(T->Home);
        if (T->Home && !strcmp(T->Home,".")) goto fail;
    }
    xvalue* V=T->Receipt;
    MdoTurnRecovery Turn={0};
    if (MdoTurnRead(C->ProjectId,C->SessionId,&Turn) && Turn.Id[0]) {
        SdkPut(V,"logical_turn",Turn.Id);
        if (Turn.Resumes) SdkPutUInt(V,"resumed",Turn.Resumes);
    } else xrtClearError();
    SdkPutUInt(V,"schema_version",2); SdkPut(V,"scope","turn");
    SdkPut(V,"representation","native-turn-v2");
    SdkPut(V,"project",C->ProjectId); SdkPut(V,"session",C->SessionId);
    SdkPut(V,"workspace",C->Workspace); SdkPut(V,"repository",C->Workspace);
    SdkPutUInt(V,"native_run",NativeRun); SdkPutUInt(V,"started_after_us",(uint64)MdoUtcUs());
    xwork_error Error;
    MdoSessionEventSnapshot* Events=MdoSessionEventReplay(C->ProjectId,C->SessionId,0,1,&Error);
    if (!Events) goto fail;
    SdkPutUInt(V,"after_event",MdoSessionEventSnapshotLatestId(Events));
    MdoSessionEventSnapshotRelease(Events);
    T->Agent=MdoAgentSessionRef(Session);
    if (!T->Agent) goto fail;
    /* Embedders may implement their own model callback with arbitrary
     * local effects. Ordinary model requests need no directory inventory. */
    if (CustomModel) {
        T->Deadline=MdoDeadlineAfterUs(3000000);
        TurnInventory(T,true);
    }
    MdoAgentTrackChanges(T->Agent,T);
    goto done;
fail:
    MdoTurnCaptureFree(T); T=NULL;
done:
    xrtClearError();
    if (Saved) xrtSetErrorTake(Saved);
    return T;
}

static bool TurnSameVersion(const TurnFileVersion* A, const TurnFileVersion* B)
{
    if (A->Info.Type!=B->Info.Type || A->Info.Size!=B->Info.Size) return false;
    if (A->Info.Type==XFILE_TYPE_NONE) return true;
    if (A->Hash[0] && B->Hash[0]) return !strcmp(A->Hash,B->Hash);
    return SdkGitStable(&A->Info,&B->Info);
}

/* File IDs and timestamps may exceed the exact integer range of a JS number. */
static bool TurnFingerprint(const xfileinfo* Info, char Out[96])
{
    unsigned Need=XFILE_INFO_IDENTITY|XFILE_INFO_MODIFY_TIME|XFILE_INFO_LINK_COUNT;
    if ((Info->Available & Need)!=Need || !Info->Identity || Info->LinkCount!=1) return false;
    return snprintf(Out,96,"%llu/%llu/%lld",(unsigned long long)Info->Device,
        (unsigned long long)Info->Identity,(long long)Info->Modified)>0;
}

/* Keep summaries even for binary, sensitive or oversized inputs. */
static void TurnDescribe(const mdo_sdk_context_v1* C,MdoTurnCapture* T,
    TurnFileEntry* Item, TurnFileVersion* B, xvalue* Files)
{
    TurnFileVersion* A=&Item->Before;
    if (A->Unknown || B->Unknown || TurnSameVersion(A,B)) return;
    bool Had=A->Info.Type==XFILE_TYPE_FILE, Has=B->Info.Type==XFILE_TYPE_FILE;
    bool Binary=A->Binary || B->Binary, Private=A->Private || B->Private;
    xvalue* File=xrtValueObject();
    SdkPut(File,"path",Item->Path);
    SdkPut(File,"status",!Had ? "A" : !Has ? "D" : "M");
    bool Direct=Item->Confirmed && !Item->Mixed && !Item->InFlight;
    SdkPut(File,"source",Direct ? "tool" : "workspace");
    if (Item->Edits) SdkPutUInt(File,"edits",Item->Edits);
    if (Item->Mixed) xrtValueObjectSetNew(File,XRT_STR_LITERAL("mixed"),xrtValueBool(true));
    SdkPutUInt(File,"before_size",A->Info.Size);
    SdkPutUInt(File,"after_size",B->Info.Size);
    if (Item->External) {
        xrtValueObjectSetNew(File,XRT_STR_LITERAL("external"),xrtValueBool(true));
        TurnSaveLocation(C,&T->Store,Item->Path,Item->External);
    }
    if (!Private) {
        SdkPut(File,"before",A->Hash);
        SdkPut(File,"after",B->Hash);
    }
    TurnDelta Delta={0};
    TurnPatch Patch={0,0,TurnDeltaEmit,&Delta};
    bool Measured=!Private && !Binary && (!Had || A->Text) && (!Has || B->Text) &&
        TurnCompare(&Patch,A->Text,(size_t)A->Info.Size,B->Text,(size_t)B->Info.Size);
    bool Available=Measured &&
        TurnObjectPut(C,&T->Store,A->Text,(size_t)A->Info.Size,A->Hash) &&
        TurnObjectPut(C,&T->Store,B->Text,(size_t)B->Info.Size,B->Hash);
    char Hash[65];
    if (Available && !Delta.Overflow && MdoExtensionHashBytes(
            Delta.Buffer.Data ? Delta.Buffer.Data : "",Delta.Buffer.Size,Hash) &&
        TurnObjectPut(C,&T->Store,Delta.Buffer.Data,Delta.Buffer.Size,Hash)) {
        SdkPut(File,"patch",Hash);
        SdkPutUInt(File,"patch_bytes",Delta.Buffer.Size);
        SdkPutUInt(File,"before_mode",A->Info.Mode);
        SdkPutUInt(File,"after_mode",B->Info.Mode);
        char Stamp[96];
        if (Had && Direct && !Item->External && TurnFingerprint(&A->Info,Stamp))
            SdkPut(File,"before_file",Stamp);
        if (Direct && !Item->External && TurnFingerprint(&B->Info,Stamp))
            SdkPut(File,"after_file",Stamp);
    }
    xrtFree(Delta.Buffer.Data);
    if (!Available) {
        SdkPut(File,"notice",Private ? "private" : Binary ? "binary" : Measured ? "storage" : "limit");
        if (!Private && !Binary) T->Partial=true;
    }
    SdkPutUInt(File,"additions",Available ? Patch.Added : 0);
    SdkPutUInt(File,"deletions",Available ? Patch.Removed : 0);
    xrtValueObjectSetNew(File,XRT_STR_LITERAL("binary"),xrtValueBool(Binary));
    xrtValueObjectSetNew(File,XRT_STR_LITERAL("stats_available"),xrtValueBool(Available));
    if (!xrtValueArrayAppendNew(Files,File)) T->Partial=true;
    T->SummaryBytes+=832+strlen(Item->Path)*2;
}

/* Pair only unambiguous, identical content. Multiple identical copies have
 * no reliable source identity and remain independent additions/deletions. */
static void TurnPairRenames(xvalue* Files)
{
    xvalue *Added=xrtValueObject(), *Deleted=xrtValueObject();
    for (size_t I=0; I<xrtValueCount(Files); ++I) {
        const xvalue* File=xrtValueArrayGet(Files,I);
        cstr Status=SdkField(File,"status");
        bool Add=Status && *Status=='A';
        if (!Status || (!Add && *Status!='D') || SdkGet(File,"external")) continue;
        cstr Hash=SdkField(File,Add ? "after" : "before");
        if (!Hash || !*Hash) continue;
        xvalue* Map=Add ? Added : Deleted;
        SdkPutUInt(Map,Hash,SdkGet(Map,Hash) ? 0 : I+1);
    }
    for (size_t I=0; I<xrtValueCount(Files); ++I) {
        const xvalue* File=xrtValueArrayGet(Files,I);
        cstr Hash=SdkField(File,"after");
        uint64 A=0,D=0;
        if (!Hash || !*Hash || !SdkUInt(SdkGet(Added,Hash),&A) || A!=I+1 ||
            !SdkUInt(SdkGet(Deleted,Hash),&D) || !D) continue;
        xvalue* Old=xrtValueArrayEdit(Files,(size_t)D-1);
        xvalue* New=xrtValueArrayEdit(Files,I);
        uint64 Size=0;
        SdkUInt(SdkGet(New,"after_size"),&Size);
        SdkPut(New,"status","R"); SdkPut(New,"old_path",SdkField(Old,"path"));
        SdkPut(New,"before",Hash); SdkPutUInt(New,"before_size",Size);
        /* Identical-content rename has no text hunks. */
        xrtValueObjectRemove(New,XRT_STR_LITERAL("patch"));
        xrtValueObjectRemove(New,XRT_STR_LITERAL("patch_bytes"));
        SdkPutUInt(New,"additions",0); SdkPutUInt(New,"deletions",0);
        SdkPut(Old,"status","paired");
    }
    for (size_t I=xrtValueCount(Files); I>0; --I) {
        cstr Status=SdkField(xrtValueArrayGet(Files,I-1),"status");
        if (Status && !strcmp(Status,"paired")) xrtValueArrayRemove(Files,I-1,1);
    }
    xrtValueRelease(Added); xrtValueRelease(Deleted);
}

#include "turn_merge.inc.c"

static void TurnSummarize(const mdo_sdk_context_v1* C,MdoTurnCapture* T,xvalue* V)
{
    xvalue* Files=xrtValueArray();
    T->Deadline=MdoDeadlineAfterUs(5000000);
    /* Prefer explicitly touched paths even if the shell produced thousands
     * of build outputs or exhausted the inventory budget. */
    for (unsigned Pass=0; Pass<2; ++Pass) {
        if (Pass && T->Scanned) TurnInventory(T,false);
        for (size_t I=0; I<T->Count; ++I) {
            TurnFileEntry* Item=T->Entries[I];
            if (Item->Direct != (Pass==0) || Item->Before.Unknown ||
                (Item->External && !Item->Confirmed)) continue;
            if (xrtValueCount(Files)>=TURN_MAX_RESULTS || T->SummaryBytes>TURN_RECEIPT_BYTES-32768 ||
                TurnExpired(T)) { T->Partial=true; break; }
            if (Item->Seen && !Item->Direct && Item->Before.Info.Type==XFILE_TYPE_FILE) {
                xfileinfo Current;
                if (xrtRootStat(T->Root,Item->Path,false,&Current) &&
                    SdkGitStable(&Item->Before.Info,&Current)) continue;
            }
            if (Item->Confirmed && !Item->Mixed && !Item->InFlight &&
                (Item->External || Item->EffectEpoch==T->EffectEpoch)) {
                TurnDescribe(C,T,Item,&Item->After,Files);
            } else if (!Item->Direct || Item->Confirmed || T->Scanned) {
                TurnFileVersion After={0};
                TurnDirectRead(T,Item,&After,false);
                /* A later command may also have changed this direct target. */
                if (Item->Confirmed && !TurnSameVersion(&Item->After,&After)) Item->Mixed=true;
                TurnDescribe(C,T,Item,&After,Files);
                xrtFree(After.Text);
            }
        }
    }
    TurnMerge(C,T,Files);
    TurnPairRenames(Files);
    uint64 Added=0,Removed=0,Unknown=0;
    for (size_t I=0; I<xrtValueCount(Files); ++I) {
        const xvalue* File=xrtValueArrayGet(Files,I);
        bool Available=false;
        uint64 A=0,D=0;
        xrtValueGetBool(SdkGet(File,"stats_available"),&Available);
        SdkUInt(SdkGet(File,"additions"),&A); SdkUInt(SdkGet(File,"deletions"),&D);
        Added+=A; Removed+=D; Unknown+=!Available;
    }
    SdkPutUInt(V,"additions",Added); SdkPutUInt(V,"deletions",Removed);
    SdkPutUInt(V,"unmeasured_files",Unknown);
    xrtValueObjectSetNew(V,XRT_STR_LITERAL("partial"),xrtValueBool(T->Partial));
    xrtValueObjectSetNew(V,XRT_STR_LITERAL("files"),Files);
}

/* Publish atomically against the durable root agent_start event. Never
 * reconstruct missing historical comparisons from the current disk. */
void MdoApplicationTurnChangesFinish(const mdo_sdk_context_v1* C,MdoTurnCapture* T,bool Started)
{
    if (!T) return;
    xerror* Saved=xrtTakeError();
    TurnDetach(T);
    if (!Started) goto done;
    xvalue* V=T->Receipt;
    uint64 After=0,Native=0,Lower=0,Event=0;
    SdkUInt(SdkGet(V,"after_event"),&After);
    SdkUInt(SdkGet(V,"native_run"),&Native);
    SdkUInt(SdkGet(V,"started_after_us"),&Lower);
    xwork_error Error;
    MdoSessionEventSnapshot* Events=MdoSessionEventReplay(C->ProjectId,C->SessionId,After,256,&Error);
    for (size_t I=0; Events && I<MdoSessionEventSnapshotCount(Events); ++I) {
        MdoSessionEventInfo Info={0}; Info.Size=sizeof(Info);
        if (MdoSessionEventSnapshotAt(Events,I,&Info) && Info.Kind==XWORK_EVENT_AGENT_START &&
            !Info.AgentDepth && Info.RunId==Native && Info.OccurredAt>=(int64)Lower) {
            Event=Info.EventId; break;
        }
    }
    MdoSessionEventSnapshotRelease(Events);
    char Path[512];
    if (!SdkGitTurnPath(C,Event,Path)) goto done;
    TurnSummarize(C,T,V);
    SdkPutUInt(V,"turn",Event); SdkPutUInt(V,"completed_at_us",(uint64)MdoUtcUs());
    xrtValueObjectSetNew(V,XRT_STR_LITERAL("available"),xrtValueBool(true));
    if (MdoPathField(V,"workspace",false) && MdoPathField(V,"repository",false)) {
        char Revision[65];
        char* Raw=SdkJson(V);
        if (Raw && MdoExtensionHash(Raw,Revision) && SdkPut(V,"revision",Revision)) {
            char* Json=SdkJson(V);
            if (Json && strlen(Json)<=TURN_RECEIPT_BYTES && MdoHomeAtomicWrite(Path,Json,strlen(Json),false)) {
                char Head[640],Link[192];
                if (TurnHeadPath(C,SdkField(V,"logical_turn"),Head)) {
                    int N=snprintf(Link,sizeof(Link),"{\"turn\":%llu,\"revision\":\"%s\"}",
                        (unsigned long long)Event,Revision);
                    if (N > 0 && (size_t)N < sizeof(Link))
                        (void)MdoHomeAtomicWrite(Head, Link, (size_t)N, false);
                }
            }
            xrtFree(Json);
        }
        xrtFree(Raw);
    }
done:
    xrtClearError();
    if (Saved) xrtSetErrorTake(Saved);
}

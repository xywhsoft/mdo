/* A receipt is immutable. The small, separate operation record also fences
 * retries after a lost response or an interrupted multi-file restore. */
typedef struct TurnUndoFile {
    const xvalue* Entry;
    cstr Path;
    char *Temp, *Backup, *Original;
    uint64 Size, Mode;
    bool Added, Staged, Moved, Published;
    char StageStamp[96], Expected[96];
} TurnUndoFile;

static bool TurnUndoEligible(const xvalue* File)
{
    cstr Source=SdkField(File,"source"), Status=SdkField(File,"status"), Path=SdkField(File,"path");
    uint64 Count=0;
    return Source && !strcmp(Source,"tool") && Status && (!strcmp(Status,"A") || !strcmp(Status,"M")) &&
        SdkUInt(SdkGet(File,"edits"),&Count) && Count && !SdkGet(File,"external") &&
        !SdkGet(File,"mixed") && !SdkGet(File,"old_path") && !SdkGet(File,"notice") &&
        SdkField(File,"after_file") && SdkField(File,"patch") && SdkField(File,"after") &&
        SdkGitPath(Path) && !strchr(Path,':') && !strchr(Path,'\\') && Path[0]!='@' &&
        !TurnPrivatePath(Path) && !SdkFileContains(Path,".git/") &&
        !SdkFileContains(Path,".hg/") && !SdkFileContains(Path,".svn/");
}

static cstr TurnUndoState(const mdo_sdk_context_v1* C, const xvalue* Review, char Marker[600])
{
    char Path[512];
    uint64 Event;
    cstr Revision=SdkField(Review,"revision");
    if (!Revision || strlen(Revision)!=64 || !SdkGitOid(Revision) ||
        !SdkUInt(SdkGet(Review,"turn"),&Event) || !SdkGitTurnPath(C,Event,Path)) return "blocked";
    snprintf(Marker,600,"%s.undo-%s",Path,Revision);
    bool Missing=false;
    char* Record=MdoExtensionRead(Marker,true,128,&Missing);
    cstr State=Missing ? "ready" : Record && !strcmp(Record,"done") ? "done" : "blocked";
    xrtFree(Record);
    return State;
}

static void TurnUndoDescribe(const mdo_sdk_context_v1* C, xvalue* Review)
{
    const xvalue* Files=SdkGet(Review,"files");
    size_t Count=0;
    for (size_t I=0; I<xrtValueCount(Files); ++I) {
        xvalue* Entry=(xvalue*)xrtValueArrayGet(Files,I);
        if (TurnUndoEligible(Entry)) {
            xrtValueObjectSetNew(Entry,XRT_STR_LITERAL("undoable"),xrtValueBool(true));
            ++Count;
        }
    }
    if (Count) {
        char Marker[600];
        SdkPutUInt(Review,"undo_count",Count);
        SdkPut(Review,"undo_state",TurnUndoState(C,Review,Marker));
    }
}

/* Check identity as well as bytes, including for empty files. Use anchored
 * no-follow reads again after moving the candidate out of the way. */
static bool TurnUndoMatch(xroot Root, cstr Path, cstr Stamp, cstr Hash, uint64 Size, uint64 Mode)
{
    MdoTurnCapture Scratch={0};
    TurnFileVersion Current={0};
    char Actual[96];
    TurnReadVersion(&Scratch,Root,Path,&Current,false,false);
    bool Ok=Current.Text && Hash && Stamp && Current.Info.Size==Size && Current.Info.Mode==Mode &&
        TurnFingerprint(&Current.Info,Actual) && !strcmp(Actual,Stamp) && !strcmp(Current.Hash,Hash);
    xrtFree(Current.Text);
    return Ok;
}

static bool TurnUndoCurrent(xroot Root, const TurnUndoFile* F, cstr Path)
{
    uint64 Size,Mode;
    return SdkUInt(SdkGet(F->Entry,"after_size"),&Size) && SdkUInt(SdkGet(F->Entry,"after_mode"),&Mode) &&
        TurnUndoMatch(Root,Path,F->Expected,SdkField(F->Entry,"after"),Size,Mode);
}

/* A successful restore writes a new file identity. Authorize that exact
 * replacement only for the matching preimage in this workspace and session.
 * Content, mode and link checks still run before and after the rename. */
static bool TurnUndoLinkPath(const mdo_sdk_context_v1* C,cstr Path,cstr Stamp,cstr Hash,char Link[640])
{
    char Directory[512],Digest[65];
    if (!Stamp || !Hash || !TurnObjectDirectory(C,Directory)) return false;
    char* Key=xrtFormat("%u:%s%u:%s%s:%s",(unsigned)strlen(C->Workspace),C->Workspace,
        (unsigned)strlen(Path),Path,Stamp,Hash);
    bool Ok=Key && MdoExtensionHash(Key,Digest);
    xrtFree(Key);
    return Ok && snprintf(Link,640,"%s/%s.restore",Directory,Digest)<640;
}

static bool TurnUndoLink(const mdo_sdk_context_v1* C,const xvalue* Review,TurnUndoFile* F)
{
    cstr Stamp=SdkField(F->Entry,"before_file");
    if (F->Added || !Stamp) return true;
    uint64 Turn=0;
    char Path[640],Record[320];
    if (!SdkUInt(SdkGet(Review,"turn"),&Turn) ||
        !TurnUndoLinkPath(C,F->Path,Stamp,SdkField(F->Entry,"before"),Path)) return false;
    int N=snprintf(Record,sizeof(Record),"{\"turn\":%llu,\"revision\":\"%s\",\"stamp\":\"%s\"}",
        (unsigned long long)Turn,SdkField(Review,"revision"),F->StageStamp);
    return N>0 && (size_t)N<sizeof(Record) && MdoHomeAtomicWrite(Path,Record,(size_t)N,false);
}

static bool TurnUndoResolve(const mdo_sdk_context_v1* C,xroot Root,TurnUndoFile* F)
{
    cstr Original=SdkField(F->Entry,"after_file");
    if (!Original || strlen(Original)>=sizeof(F->Expected)) return false;
    snprintf(F->Expected,sizeof(F->Expected),"%s",Original);
    for (size_t i=0;i<64;++i) {
        if (TurnUndoCurrent(Root,F,F->Path)) return true;
        char Link[640],Marker[600];
        if (!TurnUndoLinkPath(C,F->Path,F->Expected,SdkField(F->Entry,"after"),Link)) return false;
        bool Missing=false;
        char* Text=MdoExtensionRead(Link,true,320,&Missing);
        xvalue* Record=Text ? SdkParse(Text) : NULL;
        xrtFree(Text);
        cstr Next=SdkField(Record,"stamp");
        bool Ok=Next && strlen(Next)<sizeof(F->Expected) && strcmp(F->Expected,Next) &&
            !strcmp(TurnUndoState(C,Record,Marker),"done");
        if (Ok) snprintf(F->Expected,sizeof(F->Expected),"%s",Next);
        xrtValueRelease(Record);
        if (!Ok) return false;
    }
    return false;
}

/* The patch and its two images must agree. Restore the original bytes,
 * including BOM, CRLF and missing final newline, without parsing display rows. */
static bool TurnUndoPrepare(const mdo_sdk_context_v1* C, TurnUndoFile* F, cstr Id, size_t Index)
{
    const xvalue* Entry=F->Entry;
    uint64 New,Bytes;
    if (!SdkUInt(SdkGet(Entry,"before_size"),&F->Size) || !SdkUInt(SdkGet(Entry,"before_mode"),&F->Mode) ||
        !SdkUInt(SdkGet(Entry,"after_size"),&New) || !SdkUInt(SdkGet(Entry,"patch_bytes"),&Bytes) ||
        (F->Added && F->Size) || F->Size>TURN_TEXT_BYTES || New>TURN_TEXT_BYTES || Bytes>TURN_TEXT_BYTES)
        return false;
    F->Original=TurnObjectRead(C,SdkField(Entry,"before"),F->Size);
    char* After=TurnObjectRead(C,SdkField(Entry,"after"),New);
    char* Stored=TurnObjectRead(C,SdkField(Entry,"patch"),Bytes);
    TurnDelta D={0};
    TurnPatch Patch={0,0,TurnDeltaEmit,&D};
    bool Ok=F->Original && After && Stored &&
        TurnCompare(&Patch,F->Original,(size_t)F->Size,After,(size_t)New) &&
        !D.Overflow && D.Buffer.Size==Bytes && (!Bytes || !memcmp(Stored,D.Buffer.Data,(size_t)Bytes));
    xrtFree(After); xrtFree(Stored); xrtFree(D.Buffer.Data);
    if (!Ok) return false;
    cstr Slash=strrchr(F->Path,'/');
    int Prefix=Slash ? (int)(Slash+1-F->Path) : 0;
    F->Temp=xrtFormat("%.*s.mdo-undo-%s-%u.tmp",Prefix,F->Path,Id,(unsigned)Index);
    F->Backup=xrtFormat("%.*s.mdo-undo-%s-%u.bak",Prefix,F->Path,Id,(unsigned)Index);
    return F->Temp && F->Backup;
}

static bool TurnUndoStage(xroot Root, TurnUndoFile* F)
{
    if (F->Added) return true;
    xfileoptions Options;
    xrtFileOptionsInit(&Options);
    Options.Flags=XFILE_WRITE|XFILE_CREATE|XFILE_EXCLUSIVE|XFILE_NOFOLLOW;
    Options.Mode=(uint32)F->Mode & 0777;
    xfile Out=xrtRootFileOpen(Root,F->Temp,&Options);
    if (!Out) return false;
    F->Staged=true;
    bool Ok=xrtWriteFull(Out,F->Original,(size_t)F->Size,NULL) && xrtFlush(Out);
    xrtClose(Out);
#if !defined(_WIN32)
    if (Ok) Ok=xrtRootSetMode(Root,F->Temp,false,Options.Mode);
#endif
    xfileinfo Info={0};
    return Ok && xrtRootStat(Root,F->Temp,false,&Info) && TurnFingerprint(&Info,F->StageStamp) &&
        TurnUndoMatch(Root,F->Temp,F->StageStamp,SdkField(F->Entry,"before"),F->Size,F->Mode);
}

static bool TurnUndoRollback(xroot Root, TurnUndoFile* Batch, size_t Count)
{
    bool Ok=true;
    while (Count) {
        TurnUndoFile* F=&Batch[--Count];
        if (F->Published) {
            if (!TurnUndoMatch(Root,F->Path,F->StageStamp,SdkField(F->Entry,"before"),F->Size,F->Mode) ||
                !xrtRootFileRename(Root,F->Path,F->Temp,false)) { Ok=false; continue; }
            F->Staged=true;
        }
        if (F->Moved && !xrtRootFileRename(Root,F->Backup,F->Path,false)) Ok=false;
        if (F->Staged && (!TurnUndoMatch(Root,F->Temp,F->StageStamp,SdkField(F->Entry,"before"),F->Size,F->Mode) ||
            !xrtRootRemove(Root,F->Temp))) Ok=false;
    }
    return Ok;
}

static bool TurnUndo(const mdo_sdk_context_v1* C, const xvalue* Review, xvalue** R, mdo_error_v1* E)
{
    char Marker[600], Id[33];
    cstr State=TurnUndoState(C,Review,Marker);
    if (!strcmp(State,"done")) {
        *R=xrtValueObject();
        return SdkPut(*R,"undo_state","done");
    }
    if (strcmp(State,"ready") || !SdkCallIdentity(Id))
        return SdkGitFail(E,"turn_undo_blocked","Inspect the interrupted undo before changing files",409);
    const xvalue* Files=SdkGet(Review,"files");
    size_t N=xrtValueCount(Files),Count=0;
    if (!N || N>TURN_MAX_RESULTS) return SdkGitFail(E,"turn_undo_unavailable","No reversible patches",409);
    TurnUndoFile* Batch=xrtCalloc(N,sizeof(*Batch));
    xroot Root=xrtRootOpen(C->Workspace);
    uint64 Memory=0;
    bool Ok=false;
    if (!Root || !Batch) goto unavailable;
    for (size_t I=0; I<N; ++I) {
        const xvalue* Entry=xrtValueArrayGet(Files,I);
        if (!TurnUndoEligible(Entry)) continue;
        TurnUndoFile* F=&Batch[Count++];
        F->Entry=Entry; F->Path=SdkField(Entry,"path");
        F->Added=!strcmp(SdkField(Entry,"status"),"A");
        if (SdkCancelled(C) || !TurnUndoPrepare(C,F,Id,I)) goto unavailable;
        Memory+=F->Size;
        if (Memory>TURN_MEMORY) goto unavailable;
        if (!TurnUndoResolve(C,Root,F)) {
            char Message[512];
            snprintf(Message,sizeof(Message),"File changed since the reply: %.400s",F->Path);
            SdkGitFail(E,"turn_undo_conflict",Message,409);
            goto done;
        }
    }
    if (!Count || !MdoHomeAtomicWrite(Marker,Id,strlen(Id),false)) goto unavailable;
    for (size_t I=0; I<Count; ++I)
        if (SdkCancelled(C) || !TurnUndoStage(Root,&Batch[I])) goto rollback;

    /* Never rename with replacement. If another writer wins the race, keep
     * both versions and leave the operation fenced for manual inspection. */
    for (size_t I=0; I<Count; ++I) {
        TurnUndoFile* F=&Batch[I];
        if (SdkCancelled(C) || !xrtRootFileRename(Root,F->Path,F->Backup,false)) goto rollback;
        F->Moved=true;
        if (!TurnUndoCurrent(Root,F,F->Backup)) goto rollback;
        if (!F->Added) {
            cstr Before=SdkField(F->Entry,"before");
            if (!TurnUndoMatch(Root,F->Temp,F->StageStamp,Before,F->Size,F->Mode) ||
                !xrtRootFileRename(Root,F->Temp,F->Path,false)) goto rollback;
            F->Staged=false;
            F->Published=true;
            if (!TurnUndoMatch(Root,F->Path,F->StageStamp,Before,F->Size,F->Mode)) goto rollback;
        }
    }
    /* Links are inert until this operation's durable marker says done. */
    for (size_t I=0; I<Count; ++I)
        if (!TurnUndoLink(C,Review,&Batch[I])) goto rollback;
    if (!MdoHomeAtomicWrite(Marker,"done",4,false)) goto rollback;
    *R=xrtValueObject();
    Ok=SdkPut(*R,"undo_state","done") && SdkPutUInt(*R,"undo_count",Count);
    for (size_t I=0; I<Count; ++I) {
        TurnUndoFile* F=&Batch[I];
        if (!TurnUndoCurrent(Root,F,F->Backup) || !xrtRootRemove(Root,F->Backup))
            xrtValueObjectSetNew(*R,XRT_STR_LITERAL("cleanup_pending"),xrtValueBool(true));
    }
    goto done;
rollback:
    if (!TurnUndoRollback(Root,Batch,Count) || !MdoHomeRemove(Marker,false)) {
        SdkGitFail(E,"turn_undo_blocked","Undo interrupted. Preserve .mdo-undo-* backups and inspect the workspace",409);
        if (E) E->MayHaveCompleted=true;
    } else SdkGitFail(E,"turn_undo_conflict","Could not safely replace every file. Undo rolled back",409);
    goto done;
unavailable:
    SdkGitFail(E,"turn_undo_unavailable","Cannot verify the original patch or prepare the restore",409);
done:
    for (size_t I=0; I<Count; ++I) {
        xrtFree(Batch[I].Temp); xrtFree(Batch[I].Backup); xrtFree(Batch[I].Original);
    }
    if (Root) xrtRootClose(Root);
    xrtFree(Batch);
    return Ok;
}

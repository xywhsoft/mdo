/* Store the head separately so every execution retains its own immutable
 * receipt. The head names the newest cumulative review of one user turn. */
static bool TurnHeadPath(const mdo_sdk_context_v1* C,cstr Id,char Path[640])
{
    char Base[512],Hash[65];
    return Id && *Id && TurnObjectDirectory(C,Base) && MdoExtensionHash(Id,Hash) &&
        snprintf(Path,640,"%s/%s.head",Base,Hash)<640;
}

static xvalue* TurnHead(const mdo_sdk_context_v1* C,cstr Id)
{
    char Path[640];
    if (!TurnHeadPath(C,Id,Path)) return NULL;
    bool Missing=false;
    char* Text=MdoExtensionRead(Path,true,256,&Missing);
    xvalue* Data=Text ? SdkParse(Text) : NULL;
    xrtFree(Text);
    return Data;
}

static uint64 TurnSuperseded(const mdo_sdk_context_v1* C,const xvalue* Review)
{
    uint64 Next=0,Event=0;
    xvalue* Head=TurnHead(C,SdkField(Review,"logical_turn"));
    SdkUInt(SdkGet(Head,"turn"),&Next);
    SdkUInt(SdkGet(Review,"turn"),&Event);
    xrtValueRelease(Head);
    return Next>Event ? Next : 0;
}

static cstr TurnUndoState(const mdo_sdk_context_v1* C,const xvalue* Review,char Marker[600]);

static xvalue* TurnPrevious(const mdo_sdk_context_v1* C,MdoTurnCapture* T)
{
    cstr Id=SdkField(T->Receipt,"logical_turn");
    if (!Id || !SdkGet(T->Receipt,"resumed")) return NULL;
    xvalue* Head=TurnHead(C,Id);
    if (!Head) { T->Partial=true; return NULL; }
    /* Use the same revision, workspace and event checks required by undo. */
    mdo_sdk_context_v1 Context=*C;
    Context.Method="changes.undo";
    mdo_error_v1 Error={0};
    xvalue* Old=SdkGitTurnRead(&Context,Head,&Error);
    xrtValueRelease(Head);
    char Marker[600];
    if (!Old || !SdkField(Old,"logical_turn") || strcmp(SdkField(Old,"logical_turn"),Id) ||
        strcmp(TurnUndoState(C,Old,Marker),"ready")) {
        T->Partial=true;
        xrtValueRelease(Old);
        return NULL;
    }
    bool Partial=false;
    xrtValueGetBool(SdkGet(Old,"partial"),&Partial);
    T->Partial|=Partial;
    xrtValueObjectSet(T->Receipt,XRT_STR_LITERAL("previous_turn"),SdkGet(Old,"turn"));
    return Old;
}

static bool TurnEqualField(const xvalue* A,cstr First,const xvalue* B,cstr Second)
{
    cstr Left=SdkField(A,First),Right=SdkField(B,Second);
    return Left && Right && !strcmp(Left,Right);
}

/* Collapse A -> B -> C only when both receipts agree on the intermediate
 * file. Recompute the patch from A and C, including cancellation of edits. */
static bool TurnJoinFile(const mdo_sdk_context_v1* C,MdoTurnCapture* T,
    const xvalue* First,xvalue* Last,bool* Drop)
{
    uint64 Before,After,Edits=0,Earlier=0,Mode;
    cstr Status=SdkField(First,"status"),End=SdkField(Last,"status");
    if (!Status || !End || *Status=='R' || *End=='R' || SdkGet(First,"external") ||
        SdkGet(Last,"external") || SdkGet(First,"notice") || SdkGet(Last,"notice") ||
        !TurnEqualField(First,"after",Last,"before") ||
        !SdkUInt(SdkGet(First,"before_size"),&Before) || !SdkUInt(SdkGet(Last,"after_size"),&After) ||
        !SdkUInt(SdkGet(First,"before_mode"),&Mode)) return false;
    bool Direct=TurnEqualField(First,"after_file",Last,"before_file") &&
        SdkField(Last,"after_file") && !SdkGet(First,"mixed") && !SdkGet(Last,"mixed");
    cstr A=SdkField(First,"before"),B=SdkField(Last,"after");
    if (!A || !B) return false;
    bool Had=*Status!='A',Has=*End!='D';
    if (Had==Has && (!Had || !strcmp(A,B))) {
        *Drop=true;
        return true;
    }
    char* Left=TurnObjectRead(C,A,Before);
    char* Right=TurnObjectRead(C,B,After);
    TurnDelta Delta={0};
    TurnPatch Patch={0,0,TurnDeltaEmit,&Delta};
    char Hash[65];
    bool Ok=Left && Right && TurnCompare(&Patch,Left,(size_t)Before,Right,(size_t)After) &&
        !Delta.Overflow && MdoExtensionHashBytes(Delta.Buffer.Data ? Delta.Buffer.Data : "",Delta.Buffer.Size,Hash) &&
        TurnObjectPut(C,&T->Store,Delta.Buffer.Data,Delta.Buffer.Size,Hash);
    xrtFree(Left); xrtFree(Right); xrtFree(Delta.Buffer.Data);
    if (!Ok) return false;
    SdkUInt(SdkGet(First,"edits"),&Earlier);
    SdkUInt(SdkGet(Last,"edits"),&Edits);
    SdkPut(Last,"status",!Had ? "A" : !Has ? "D" : "M");
    SdkPut(Last,"before",A);
    SdkPutUInt(Last,"before_size",Before);
    SdkPutUInt(Last,"before_mode",Mode);
    xrtValueObjectRemove(Last,XRT_STR_LITERAL("before_file"));
    if (SdkField(First,"before_file")) SdkPut(Last,"before_file",SdkField(First,"before_file"));
    SdkPutUInt(Last,"edits",Earlier+Edits);
    SdkPut(Last,"patch",Hash);
    SdkPutUInt(Last,"patch_bytes",Delta.Buffer.Size);
    SdkPutUInt(Last,"additions",Patch.Added);
    SdkPutUInt(Last,"deletions",Patch.Removed);
    return Direct;
}

static void TurnMerge(const mdo_sdk_context_v1* C,MdoTurnCapture* T,xvalue* Files)
{
    xvalue* Old=TurnPrevious(C,T);
    if (!Old) return;
    const xvalue* Previous=SdkGet(Old,"files");
    xvalue* Index=xrtValueObject();
    char Key[8193];
    for (size_t i=0;i<xrtValueCount(Files);++i)
        SdkPutUInt(Index,TurnIndexKey(SdkField(xrtValueArrayGet(Files,i),"path"),Key),i+1);
    for (size_t i=0;i<xrtValueCount(Previous);++i) {
        const xvalue* First=xrtValueArrayGet(Previous,i);
        cstr Path=SdkField(First,"path");
        uint64 At=0;
        if (!SdkUInt(SdkGet(Index,TurnIndexKey(Path,Key)),&At) || !At) {
            if (xrtValueCount(Files)>=TURN_MAX_RESULTS || T->SummaryBytes>TURN_RECEIPT_BYTES-32768 ||
                !xrtValueArrayAppend(Files,First)) T->Partial=true;
            else T->SummaryBytes+=1024+strlen(Path)*2;
            continue;
        }
        xvalue* Last=xrtValueArrayEdit(Files,(size_t)At-1);
        bool Drop=false;
        if (!TurnJoinFile(C,T,First,Last,&Drop)) {
            T->Partial=true;
            SdkPut(Last,"source","workspace");
            xrtValueObjectSetNew(Last,XRT_STR_LITERAL("mixed"),xrtValueBool(true));
        }
        if (Drop) SdkPut(Last,"status","paired");
    }
    xrtValueRelease(Index);
    xrtValueRelease(Old);
}

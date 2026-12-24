/* Version 2 reviews are private to this session. Neither API accepts an
 * object name from the caller. Only the frozen receipt selects its blobs. */
#define TURN_TEXT_BYTES (2u * 1024u * 1024u)
#define TURN_STORE_BYTES (128u * 1024u * 1024u)

typedef struct TurnStore {
    char Directory[512];
    uint64 Bytes;
    size_t Count;
    bool Initialized;
} TurnStore;

static bool TurnObjectDirectory(const mdo_sdk_context_v1* C, char Out[512])
{
    return SdkIdValid(C->ProjectId) && SdkIdValid(C->SessionId) &&
        snprintf(Out,512,"workbench-baselines/%s/sessions/%s/objects",
            C->ProjectId,C->SessionId) < 512;
}

/* Account for existing compressed objects once per changed turn. A full
 * store still admits references to existing versions and file summaries. */
static bool TurnStoreOpen(const mdo_sdk_context_v1* C, TurnStore* Store)
{
    if (Store->Initialized) return Store->Directory[0] != 0;
    Store->Initialized = true;
    char Base[512];
    if (!TurnObjectDirectory(C,Base)) return false;
    xroot Root = MdoHomeOpenStorageDirectory(Base);
    xdir Dir = Root ? xrtRootDirOpen(Root,".",XDIR_STAT) : NULL;
    xdirentry Entry;
    xdirnext Next = XDIR_NEXT_ERROR;
    while (Dir && (Next = xrtDirNext(Dir,&Entry)) == XDIR_NEXT_ITEM) {
        if (Entry.Info.Type != XFILE_TYPE_FILE || ++Store->Count > 20000 ||
            Entry.Info.Size > TURN_STORE_BYTES - Store->Bytes) break;
        Store->Bytes += Entry.Info.Size;
    }
    if (Dir) xrtDirClose(Dir);
    if (Root) xrtRootClose(Root);
    if (Next != XDIR_NEXT_END) return false;
    snprintf(Store->Directory,sizeof(Store->Directory),"%s",Base);
    return true;
}

/* Only a user action in this session may resolve the opaque external name.
 * Keep the private lookup out of the receipt, exports and model context. */
static bool TurnLocationKey(cstr Alias, char Key[65])
{
    return Alias && !strncmp(Alias,"@external/",10) && MdoExtensionHash(Alias,Key);
}

static void TurnSaveLocation(const mdo_sdk_context_v1* C,TurnStore* Store,cstr Alias,cstr Native)
{
    char Key[65],Path[608];
    size_t Length=strlen(Native);
    if (!Length || Length>4096 || !TurnLocationKey(Alias,Key) || !TurnStoreOpen(C,Store) ||
        Store->Count>=20000 || Store->Bytes+Length>TURN_STORE_BYTES) return;
    snprintf(Path,sizeof(Path),"%s/%s.path",Store->Directory,Key);
    bool Exists; xfileinfo Info={0};
    if (MdoHomeExternalStat(Path,&Exists,&Info) && !Exists && MdoHomeAtomicWrite(Path,Native,Length,false)) {
        ++Store->Count; Store->Bytes+=Length;
    }
}

static char* TurnReadLocation(const mdo_sdk_context_v1* C,cstr Alias)
{
    char Key[65],Base[512],Path[608],Data[4097];
    if (!TurnLocationKey(Alias,Key) || !TurnObjectDirectory(C,Base)) return NULL;
    snprintf(Path,sizeof(Path),"%s/%s.path",Base,Key);
    xfile File=MdoHomeOpenRead(Path);
    if (!File) return NULL;
    xfileinfo Info={0};
    bool Ok=xrtFileStat(File,&Info) && Info.Type==XFILE_TYPE_FILE && Info.Size && Info.Size<sizeof(Data) &&
        xrtReadFull(File,Data,(size_t)Info.Size,NULL);
    xrtClose(File);
    if (!Ok || memchr(Data,0,(size_t)Info.Size)) return NULL;
    Data[Info.Size]=0;
    cstr Name=strrchr(Data,'/');
    if (!Name || !MdoExtensionHash(Data,Key) || strncmp(Alias+10,Key,16) || strcmp(Alias+26,Name)) return NULL;
    return xrtStrDup(Data);
}

static bool TurnObjectPut(const mdo_sdk_context_v1* C, TurnStore* Store,
    const char* Data, size_t Size, cstr Hash)
{
    if (!Size) return true;
    if (!Data || !Hash || strlen(Hash)!=64 || !SdkGitOid(Hash) ||
        Size > TURN_TEXT_BYTES || !TurnStoreOpen(C,Store)) return false;
    char Path[608];
    snprintf(Path,sizeof(Path),"%s/%s.gz",Store->Directory,Hash);
    bool Exists;
    xfileinfo Info;
    if (!MdoHomeExternalStat(Path,&Exists,&Info)) return false;
    if (Exists) return Info.Type == XFILE_TYPE_FILE && Info.Size > 0;
    if (Store->Count >= 20000 || Store->Bytes >= TURN_STORE_BYTES) return false;
    xdeflateconfig Config;
    xrtDeflateConfigInit(&Config);
    Config.Format = XDEFLATE_GZIP;
    Config.Level = 1;
    Config.OutputLimit = TURN_TEXT_BYTES + 65536u;
    size_t Length = 0;
    bytes Packed = xrtDeflateAll((xbytesview){(const uint8*)Data,Size},&Config,&Length);
    bool Ok = Packed && Length <= TURN_STORE_BYTES - Store->Bytes &&
        MdoHomeAtomicWrite(Path,Packed,Length,false);
    if (Ok) { Store->Bytes += Length; ++Store->Count; }
    xrtFree(Packed);
    return Ok;
}

static char* TurnObjectRead(const mdo_sdk_context_v1* C, cstr Hash, uint64 Size)
{
    if (!Size) return xrtStrDup("");
    char Base[512], Path[608], Actual[65];
    if (Size > TURN_TEXT_BYTES || !Hash || strlen(Hash)!=64 || !SdkGitOid(Hash) ||
        !TurnObjectDirectory(C,Base)) return NULL;
    snprintf(Path,sizeof(Path),"%s/%s.gz",Base,Hash);
    xfile File = MdoHomeOpenRead(Path);
    xfileinfo Info;
    if (!File) return NULL;
    bool Ok = xrtFileStat(File,&Info) && Info.Type == XFILE_TYPE_FILE &&
        Info.Size && Info.Size <= TURN_TEXT_BYTES + 65536u;
    uint8* Packed = Ok ? xrtMalloc((size_t)Info.Size) : NULL;
    Ok = Packed && xrtReadFull(File,Packed,(size_t)Info.Size,NULL);
    xrtClose(File);
    xinflateconfig Config;
    xrtInflateConfigInit(&Config);
    Config.Format = XINFLATE_GZIP;
    Config.OutputLimit = Size;
    size_t Length = 0;
    char* Text = Ok ? (char*)xrtInflateAll((xbytesview){Packed,(size_t)Info.Size},&Config,&Length) : NULL;
    xrtFree(Packed);
    if (!Text || Length != Size || !MdoExtensionHashBytes(Text,Length,Actual) ||
        strcmp(Hash,Actual) || memchr(Text,0,Length) || !xrtUtf8Valid(xrtStrViewN(Text,Length),NULL)) {
        xrtFree(Text);
        return NULL;
    }
    return Text;
}

/* Reuse the workbench's line protocol, UTF-8 handling and page limits. */
static void TurnPageEmit(void* User, char Kind, const char* Text, size_t Size)
{
    SdkGitDiffPage* Page = User;
    size_t Prefix = Kind != '@';
    Page->LineBytes = Prefix + Size;
    Page->Used = Page->LineBytes > GIT_DIFF_LINE_BYTES ? GIT_DIFF_LINE_BYTES : (size_t)Page->LineBytes;
    if (Prefix) Page->Line[0] = Kind;
    memcpy(Page->Line + Prefix,Text,Page->Used - Prefix);
    SdkGitDiffLine(Page);
}

/* Store the actual unified hunks once. Diff pagination reads these bytes
 * even if an editor, a later turn or a commit changes the working tree. */
typedef struct TurnDelta {
    SdkGitBuffer Buffer;
    bool Overflow;
} TurnDelta;

static void TurnDeltaEmit(void* Data, char Kind, const char* Text, size_t Size)
{
    TurnDelta* D = Data;
    if (D->Overflow) return;
    D->Overflow = Size + D->Buffer.Size + 2u > TURN_TEXT_BYTES ||
        (Kind != '@' && !SdkGitAppend(&D->Buffer, &Kind, 1)) ||
        !SdkGitAppend(&D->Buffer, Text, Size) || !SdkGitAppendText(&D->Buffer, "\n");
}

static bool TurnDeltaRead(const mdo_sdk_context_v1* C, const xvalue* File, SdkGitDiffPage* Page)
{
    uint64 Size;
    if (!SdkUInt(SdkGet(File,"patch_bytes"),&Size) || Size>TURN_TEXT_BYTES) return false;
    char* Raw = TurnObjectRead(C,SdkField(File,"patch"),Size);
    if (!Raw) return false;
    size_t At = 0;
    while (At < Size && !Page->Failed) {
        const char* End = memchr(Raw+At,'\n',(size_t)Size-At);
        if (!End || End == Raw+At || !strchr("@+- \\",Raw[At])) break;
        size_t Start = At + (Raw[At] != '@');
        TurnPageEmit(Page,Raw[At],Raw+Start,(size_t)(End-Raw)-Start);
        At = (size_t)(End-Raw)+1u;
    }
    xrtFree(Raw);
    return At == Size && !Page->Failed && !SdkCancelled(C);
}

static bool TurnReviewDiff(const mdo_sdk_context_v1* C, const xvalue* P,
    const xvalue* Review, xvalue** R, mdo_error_v1* E)
{
    cstr Path = SdkField(P,"path"), Revision = SdkField(Review,"revision"), Expected = SdkField(P,"revision");
    if (!SdkGitPath(Path)) return SdkGitFail(E,"git_path_invalid","Invalid review path",400);
    if (!Revision || (Expected && strcmp(Expected,Revision)))
        return SdkGitFail(E,"git_comparison_changed","Refresh the file list before reading its diff",409);
    const xvalue* File = SdkGitFind((xvalue*)SdkGet(Review,"files"),Path);
    if (!File) return SdkGitFail(E,"git_file_missing","No change for this file",404);
    SdkGitDiffPage Page = {0};
    Page.Context = C;
    Page.Limit = 400;
    if ((SdkGet(P,"offset") && !SdkUInt(SdkGet(P,"offset"),&Page.Offset)) ||
        (SdkGet(P,"limit") && (!SdkUInt(SdkGet(P,"limit"),&Page.Limit) || !Page.Limit || Page.Limit>2000)))
        return SdkGitFail(E,"git_arguments_invalid","Invalid diff page",400);
    Page.Next = Page.Offset;
    Page.Rows = xrtValueArray();
    bool Available = false, Ok = false;
    uint64 Old = 0, New = 0;
    xrtValueGetBool(SdkGet(File,"binary"),&Page.Binary);
    xrtValueGetBool(SdkGet(File,"stats_available"),&Available);
    if (!SdkUInt(SdkGet(File,"before_size"),&Old) || !SdkUInt(SdkGet(File,"after_size"),&New))
        goto corrupt;
    if (Available && !Page.Binary && SdkGet(File,"patch")) {
        if (!TurnDeltaRead(C,File,&Page)) goto corrupt;
    } else if (Available && !Page.Binary) {
        char* A = TurnObjectRead(C,SdkField(File,"before"),Old);
        char* B = TurnObjectRead(C,SdkField(File,"after"),New);
        TurnPatch Patch = {0,0,TurnPageEmit,&Page};
        bool Complete = A && B && TurnCompare(&Patch,A,(size_t)Old,B,(size_t)New);
        xrtFree(A); xrtFree(B);
        if (!Complete || Page.Failed || SdkCancelled(C)) goto corrupt;
    }
    if (Page.Offset > Page.Total) {
        SdkGitFail(E,"git_range_invalid","Diff offset is beyond the selected file",416);
        goto done;
    }
    *R = xrtValueObject();
    SdkPut(*R,"scope","turn"); SdkPut(*R,"path",Path); SdkPut(*R,"revision",Revision);
    SdkPut(*R,"repository",SdkField(Review,"repository"));
    SdkPutUInt(*R,"before_size",Old); SdkPutUInt(*R,"after_size",New);
    if (SdkField(File,"notice")) SdkPut(*R,"notice",SdkField(File,"notice"));
    xrtValueObjectSetNew(*R,XRT_STR_LITERAL("stats_available"),xrtValueBool(Available));
    SdkPutUInt(*R,"offset",Page.Offset); SdkPutUInt(*R,"next",Page.Next); SdkPutUInt(*R,"total",Page.Total);
    SdkPutUInt(*R,"additions",Page.Additions); SdkPutUInt(*R,"deletions",Page.Deletions);
    xrtValueObjectSetNew(*R,XRT_STR_LITERAL("more"),xrtValueBool(Page.Next<Page.Total));
    xrtValueObjectSetNew(*R,XRT_STR_LITERAL("binary"),xrtValueBool(Page.Binary));
    Ok = xrtValueObjectSet(*R,XRT_STR_LITERAL("rows"),Page.Rows);
    goto done;
corrupt:
    SdkGitFail(E,"turn_content_unavailable","A saved file version is missing or damaged",503);
done:
    xrtValueRelease(Page.Rows);
    return Ok;
}

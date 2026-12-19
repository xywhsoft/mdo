/* A run owns one capture. Keep original bytes in memory until we know
 * they changed. Never persist an inventory of the user's workspace. */
#define TURN_MAX_ENTRIES 50000u
#define TURN_MAX_RESULTS 2000u
#define TURN_MEMORY (48u * 1024u * 1024u)
#define TURN_DIRECT_RESERVE (8u * 1024u * 1024u)
#define TURN_CACHE_SLOTS 8192u
#define TURN_CACHE_BYTES (24u * 1024u * 1024u)

typedef struct TurnFileVersion {
    xfileinfo Info;
    char Hash[65];
    char* Text;
    bool Binary, Private, Unknown;
} TurnFileVersion;

typedef struct TurnFileEntry {
    char* Path;
    char* External;
    TurnFileVersion Before, After;
    uint32 InFlight, Edits, EffectEpoch;
    bool Direct, Seen, Confirmed, Mixed;
} TurnFileEntry;

struct MdoTurnCapture {
    MdoAgentSession* Agent;
    xvalue* Receipt;
    xvalue* Index;
    TurnFileEntry** Entries;
    size_t Count, Capacity, Used;
    char *Workspace, *Home;
    xroot Root;
    bool Scanned, Incomplete, Partial;
    uint32 EffectEpoch;
    uint64 Deadline;
    size_t SummaryBytes;
    TurnStore Store;
};

typedef struct TurnCacheEntry {
    char* Path;
    TurnFileVersion File;
} TurnCacheEntry;

static struct {
    xmutex* Lock;
    TurnCacheEntry Slots[TURN_CACHE_SLOTS];
    size_t Bytes, Cursor;
} TurnCache;

bool MdoApplicationChangesInit(void)
{
    SdkGitBaselineLock=xrtMutexCreate();
    TurnCache.Lock=xrtMutexCreate();
    return SdkGitBaselineLock!=NULL;
}

static void TurnCacheDrop(TurnCacheEntry* Slot)
{
    if (Slot->File.Text) TurnCache.Bytes -= (size_t)Slot->File.Info.Size;
    xrtFree(Slot->Path);
    xrtFree(Slot->File.Text);
    memset(Slot,0,sizeof(*Slot));
}

void MdoApplicationChangesUnit(void)
{
    if (SdkGitBaselineLock) xrtMutexDestroy(SdkGitBaselineLock);
    SdkGitBaselineLock=NULL;
    for (size_t i=0; i<TURN_CACHE_SLOTS; ++i) TurnCacheDrop(&TurnCache.Slots[i]);
    if (TurnCache.Lock) xrtMutexDestroy(TurnCache.Lock);
    TurnCache.Lock = NULL;
}

/* Never share direct-tool or external preimages across permission scopes.
 * Only a strong, unchanged filesystem identity permits inventory reuse. */
static bool TurnCacheAccess(MdoTurnCapture* T, cstr Path, TurnFileVersion* V, bool Save)
{
    unsigned Need = XFILE_INFO_IDENTITY | XFILE_INFO_SIZE | XFILE_INFO_MODIFY_TIME;
    if (!TurnCache.Lock || V->Private || V->Info.Size > 256*1024 ||
        (V->Info.Available & Need)!=Need || !V->Info.Identity ||
        (Save && !V->Text)) return false;
    char* Key = xrtPathJoin(T->Workspace,Path);
    if (!Key) return false;
    uint32 H = 2166136261u;
    for (size_t I=0; Key[I]; ++I) H = (H ^ (uint8)Key[I]) * 16777619u;
    bool Hit = false;
    size_t N = (size_t)V->Info.Size;
    xrtMutexLock(TurnCache.Lock);
    TurnCacheEntry* Slot = &TurnCache.Slots[H % TURN_CACHE_SLOTS];
    if (Save) {
        TurnCacheDrop(Slot);
        while (TurnCache.Bytes + N > TURN_CACHE_BYTES)
            TurnCacheDrop(&TurnCache.Slots[TurnCache.Cursor++ % TURN_CACHE_SLOTS]);
        char* Copy = xrtStrDupN(V->Text,N);
        if (Copy) {
            Slot->Path = Key; Key = NULL;
            Slot->File = *V;
            Slot->File.Text = Copy;
            TurnCache.Bytes += N;
        }
    } else if (Slot->Path && !strcmp(Key,Slot->Path) && SdkGitStable(&Slot->File.Info,&V->Info)) {
        V->Text = xrtStrDupN(Slot->File.Text,N);
        if (V->Text) { memcpy(V->Hash,Slot->File.Hash,65); Hit = true; }
    }
    xrtMutexUnlock(TurnCache.Lock);
    xrtFree(Key);
    return Hit;
}

static void TurnSlash(char* Path)
{
#if defined(_WIN32) || defined(_WIN64)
    for (; Path && *Path; ++Path) if (*Path=='\\') *Path='/';
#else
    (void)Path;
#endif
}

static bool TurnPathEqual(cstr A, cstr B)
{
#if defined(_WIN32) || defined(_WIN64)
    while (*A && *B) {
        unsigned char X = *A++, Y = *B++;
        if (X>='A' && X<='Z') X += 32;
        if (Y>='A' && Y<='Z') Y += 32;
        if (X!=Y) return false;
    }
#endif
    return !strcmp(A,B);
}

/* Match the same Windows file when a command enumerates the original
 * casing after a direct tool supplied a differently cased spelling. */
static cstr TurnIndexKey(cstr Path, char Key[8193])
{
#if defined(_WIN32) || defined(_WIN64)
    size_t I=0;
    for (; Path[I]; ++I) {
        unsigned char C=Path[I];
        Key[I]=C>='A' && C<='Z' ? C+32 : C;
    }
    Key[I]=0;
    return Key;
#else
    (void)Key;
    return Path;
#endif
}

static bool TurnPrivatePath(cstr Path)
{
    cstr Name = strrchr(Path,'/');
    Name = Name ? Name+1 : Path;
    return SdkFileContains(Name,".env") || SdkFileContains(Name,"credential") ||
        SdkFileContains(Name,"secret") || SdkFileContains(Name,".pem") ||
        SdkFileContains(Name,".key") || SdkFileContains(Name,".p12") ||
        SdkFileContains(Name,".pfx") || SdkFileContains(Name,"id_rsa") ||
        SdkFileContains(Name,"id_ed25519") || SdkFileContains(Name,".npmrc") ||
        SdkFileContains(Name,".netrc") || SdkFileContains(Path,".ssh/") ||
        SdkFileContains(Path,"secrets/") || SdkFileContains(Path,".aws/");
}

static bool TurnExpired(MdoTurnCapture* T)
{
    if (!MdoDeadlineExpired(T->Deadline)) return false;
    T->Partial = true;
    return true;
}

/* An unknown read is never interpreted as deletion. Oversized files
 * retain metadata without saving their bytes. */
static void TurnReadVersion(MdoTurnCapture* T, xroot Root, cstr Path,
    TurnFileVersion* V, bool Cacheable, bool Baseline)
{
    xfileinfo* Info = &V->Info;
    if (!Root || !xrtRootStat(Root,Path,false,Info)) {
        bool Missing = Root && xrtGetError() && xrtErrorKind(xrtGetError())==XERR_NOT_FOUND;
        xrtClearError();
        memset(Info,0,sizeof(*Info));
        if (!Missing) V->Unknown = T->Partial = true;
        return;
    }
    if (Info->Type == XFILE_TYPE_DIRECTORY) {
        memset(Info,0,sizeof(*Info));
        return;
    }
    if (Info->Type != XFILE_TYPE_FILE || !(Info->Available & XFILE_INFO_SIZE)) {
        V->Unknown = T->Partial = true;
        return;
    }
    V->Private = V->Private || TurnPrivatePath(Path);
    size_t Budget = Cacheable ? TURN_MEMORY - TURN_DIRECT_RESERVE : TURN_MEMORY;
    if (Info->Size > TURN_TEXT_BYTES ||
        (Baseline && (T->Used > Budget || Info->Size > Budget - T->Used))) return;
    size_t Size = (size_t)Info->Size;
    if (Cacheable && Baseline && TurnCacheAccess(T,Path,V,false)) {
        T->Used += Size;
        return;
    }
    xfileoptions Options;
    xrtFileOptionsInit(&Options);
    Options.Flags = XFILE_READ | XFILE_NOFOLLOW;
    xfile File = xrtRootFileOpen(Root,Path,&Options);
    xfileinfo End = {0};
    char* Data = File ? xrtMalloc(Size + 1) : NULL;
    bool Ok = Data && xrtReadFull(File,Data,Size,NULL) && xrtFileStat(File,&End) &&
        SdkGitStable(Info,&End) && MdoExtensionHashBytes(Data,Size,V->Hash);
    if (File) xrtClose(File);
    if (!Ok) {
        xrtFree(Data);
        V->Unknown = T->Partial = true;
        return;
    }
    Data[Size] = 0;
    V->Binary = memchr(Data,0,Size)!=NULL || !xrtUtf8Valid(xrtStrViewN(Data,Size),NULL);
    if (!V->Binary && strstr(Data,"PRIVATE KEY-----")) V->Private=true;
    if (V->Binary || V->Private) { xrtFree(Data); return; }
    V->Text = Data;
    if (Baseline) T->Used += Size;
    if (Cacheable) (void)TurnCacheAccess(T,Path,V,true);
}

static TurnFileEntry* TurnLookup(MdoTurnCapture* T, cstr Path)
{
    uint64 I;
    char Key[8193];
    return SdkUInt(SdkGet(T->Index,TurnIndexKey(Path,Key)),&I) && I<T->Count ? T->Entries[I] : NULL;
}

static TurnFileEntry* TurnRemember(MdoTurnCapture* T, cstr Path)
{
    if (T->Count >= TURN_MAX_ENTRIES || !SdkGitPath(Path)) goto fail;
    if (T->Count == T->Capacity) {
        size_t N = T->Count ? T->Count*2 : 16;
        TurnFileEntry** Entries = xrtRealloc(T->Entries,N*sizeof(*Entries));
        if (!Entries) goto fail;
        T->Capacity = N; T->Entries = Entries;
    }
    TurnFileEntry* Item = xrtCalloc(1,sizeof(*Item));
    if (!Item) goto fail;
    Item->Path = xrtStrDup(Path);
    char Key[8193];
    if (!Item->Path || !SdkPutUInt(T->Index,TurnIndexKey(Path,Key),T->Count)) {
        xrtFree(Item->Path); xrtFree(Item); goto fail;
    }
    T->Entries[T->Count++] = Item;
    return Item;
fail:
    T->Partial = true;
    return NULL;
}

static bool TurnSkip(MdoTurnCapture* T, cstr Path, cstr Name)
{
    if (!strcmp(Name,".") || !strcmp(Name,"..") || TurnPathEqual(Name,".git") ||
        TurnPathEqual(Name,".hg") || TurnPathEqual(Name,".svn")) return true;
    return T->Home && TurnPathEqual(Path,T->Home);
}

/* Two bounded inventories only for commands, external services and other
 * tools with unknown write targets. Direct preimages always take precedence. */
static void TurnInventory(MdoTurnCapture* T, bool Before)
{
    if (Before) T->Scanned = true;
    xvalue* Queue = xrtValueArray();
    bool Ok = Queue && xrtValueArrayAppendNew(Queue,SdkString(""));
    size_t Nodes = 0;
    for (size_t I=0; Ok && I<xrtValueCount(Queue); ++I) {
        if (TurnExpired(T)) { Ok=false; break; }
        char* Parent = xrtStrDup(SdkText(xrtValueArrayGet(Queue,I)));
        xdir Dir = Parent ? xrtRootDirOpen(T->Root,*Parent ? Parent : ".",XDIR_STAT) : NULL;
        xdirentry Entry;
        xdirnext Next = XDIR_NEXT_ERROR;
        while (Dir && (Next=xrtDirNext(Dir,&Entry))==XDIR_NEXT_ITEM) {
            if (++Nodes>TURN_MAX_ENTRIES || TurnExpired(T)) { Ok=false; break; }
            if (!(Entry.Flags&XDIR_ENTRY_UTF8)) { T->Partial=true; continue; }
            char* Name = xrtStrDupN(Entry.Name.Data,Entry.Name.Size);
            char* Path = Name ? (*Parent ? xrtFormat("%s/%s",Parent,Name) : xrtStrDup(Name)) : NULL;
            if (!Path) { xrtFree(Name); Ok=false; break; }
            if (!TurnSkip(T,Path,Name) && SdkGitPath(Path)) {
                if (Entry.Info.Type==XFILE_TYPE_DIRECTORY) {
                    Ok = xrtValueArrayAppendNew(Queue,SdkString(Path));
                } else if (Entry.Info.Type==XFILE_TYPE_FILE) {
                    TurnFileEntry* Item = TurnLookup(T,Path);
                    if (!Item && (Before || !T->Incomplete)) {
                        Item = TurnRemember(T,Path);
                        if (Item && Before) TurnReadVersion(T,T->Root,Path,&Item->Before,true,true);
                    }
                    if (Item && !Before) Item->Seen=true;
                }
            }
            xrtFree(Path); xrtFree(Name);
            if (!Ok) break;
        }
        if (Next!=XDIR_NEXT_END) {
            T->Partial = true;
            if (Before) T->Incomplete=true;
        }
        if (Dir) xrtDirClose(Dir);
        xrtFree(Parent);
    }
    if (!Ok) {
        T->Partial = true;
        if (Before) T->Incomplete = true;
    }
    xrtValueRelease(Queue);
}

static void TurnDirectRead(MdoTurnCapture* T, TurnFileEntry* Item, TurnFileVersion* V, bool Before)
{
    if (!Item->External) {
        TurnReadVersion(T,T->Root,Item->Path,V,false,Before);
        return;
    }
    char* Parent = xrtPathParent(Item->External);
    cstr Name = strrchr(Item->External,'/');
    xroot Root = Parent && Name ? xrtRootOpen(Parent) : NULL;
    V->Private = TurnPrivatePath(Item->External);
    TurnReadVersion(T,Root,Name ? Name+1 : "",V,false,Before);
    if (Root) xrtRootClose(Root);
    xrtFree(Parent);
}

/* Anchor a direct edit to the bytes at its tool boundary. A write between
 * two tool calls must never be absorbed into a reversible mdo patch. */
static bool TurnSameVersion(const TurnFileVersion*,const TurnFileVersion*);
static void TurnDropText(MdoTurnCapture* T, TurnFileVersion* V)
{
    if (V->Text) {
        T->Used -= (size_t)V->Info.Size;
        xrtFree(V->Text);
    }
    memset(V,0,sizeof(*V));
}

static bool TurnConfirmEdit(MdoTurnCapture* T, TurnFileEntry* Item, const xwork_hook_event* Event)
{
    if (!Item || !Item->InFlight) return false;
    --Item->InFlight;
    if (!Event->bSuccess) return false;
    char Last[65];
    memcpy(Last,Item->Confirmed ? Item->After.Hash : Item->Before.Hash,sizeof(Last));
    TurnDropText(T,&Item->After);
    TurnDirectRead(T,Item,&Item->After,true);
    Item->Confirmed = true;
    if (Item->After.Info.Type != XFILE_TYPE_FILE || Item->After.Unknown)
        Item->Mixed = T->Partial = true;
    ++Item->Edits;
    return Last[0] && !Item->Mixed && !strcmp(Last,Item->After.Hash);
}

/* Only resolved, explicitly authorized direct writes may use an external
 * path. The opaque display key is never used as a filesystem path. */
static bool TurnDirect(MdoTurnCapture* T, const xwork_hook_event* Event, bool External)
{
    xvalue* Args = SdkParse(Event->sArgumentsJson);
    cstr Input = SdkField(Args,"path");
    char *Full = NULL, *Path = NULL;
    bool Outside = false, Unchanged = false;
    /* @alias/ references an xwork mount, never a workspace subdirectory. */
    if (!Input || !*Input || (*Input=='@' && strchr(Input,'/'))) { T->Partial=true; goto done; }
    Full = xrtPathIsAbs(Input) ? xrtPathClean(xrtStrView(Input),XPATH_NATIVE) : xrtPathJoin(T->Workspace,Input);
    if (!Full) goto done;
    Path = xrtPathRelative(xrtStrView(T->Workspace),xrtStrView(Full),XPATH_NATIVE);
    TurnSlash(Path); TurnSlash(Full);
    if (SdkFileContains(Full,"/.git/") || SdkFileContains(Full,"/.hg/") ||
        SdkFileContains(Full,"/.svn/")) goto done;
    if (!SdkGitPath(Path) || (T->Home && SdkGitPath(T->Home))) {
        MdoHomeSnapshot Home={0}; Home.Size=sizeof(Home);
        if (!MdoHomeGetSnapshot(&Home) || !Home.Path) goto done;
        char* Relative=xrtPathRelative(xrtStrView(Home.Path),xrtStrView(Full),XPATH_NATIVE);
        TurnSlash(Relative);
        bool Internal=SdkGitPath(Relative);
        xrtFree(Relative);
        if (Internal) goto done;
    }
    if (!SdkGitPath(Path)) {
        char Hash[65];
        cstr Name = strrchr(Full,'/');
        if (!External || !Name || !MdoExtensionHash(Full,Hash)) { T->Partial=true; goto done; }
        xrtFree(Path); Path=xrtFormat("@external/%.16s/%s",Hash,Name+1);
        Outside = true;
    }
    if (!Path || !SdkGitPath(Path)) goto done;
    TurnFileEntry* Item = TurnLookup(T,Path);
    if (Event->ePhase==XWORK_HOOK_AFTER_TOOL) {
        Unchanged=TurnConfirmEdit(T,Item,Event);
        goto done;
    }
    if (!Item) {
        Item = TurnRemember(T,Path);
        if (!Item) goto done;
        if (Outside) { Item->External=Full; Full=NULL; }
        TurnDirectRead(T,Item,&Item->Before,true);
        if (!Outside && T->Scanned && !T->Incomplete && Item->Before.Info.Type==XFILE_TYPE_FILE) {
            /* Created since the shell inventory. Its original state was absent. */
            TurnDropText(T,&Item->Before);
            Item->Mixed=true;
        }
    } else {
        TurnFileVersion Current={0};
        TurnDirectRead(T,Item,&Current,false);
        if (Item->Confirmed) {
            if (!TurnSameVersion(&Item->After,&Current) || Current.Unknown ||
                !Item->After.Hash[0]) Item->Mixed=true;
        } else if (T->Scanned && !Outside && (Current.Unknown || !TurnSameVersion(&Item->Before,&Current))) {
            /* A command or another writer got here first. Keep the original
             * inventory for the net diff, but never reverse it as our edit. */
            Item->Mixed=true;
        } else {
            /* Upgrade a metadata-only baseline if the file is still unchanged. */
            TurnDropText(T,&Item->Before);
            Item->Before=Current;
            Current.Text=NULL;
            if (Item->Before.Text) {
                if (T->Used + Item->Before.Info.Size > TURN_MEMORY) {
                    xrtFree(Item->Before.Text); Item->Before.Text=NULL;
                    T->Partial=true;
                } else T->Used+=(size_t)Item->Before.Info.Size;
            }
        }
        xrtFree(Current.Text);
    }
    if (Item->InFlight++) Item->Mixed=true;
    Item->EffectEpoch=T->EffectEpoch;
    Item->Direct=true;
done:
    xrtFree(Full); xrtFree(Path); xrtValueRelease(Args);
    return Unchanged;
}

bool MdoTurnObserve(MdoTurnCapture* T, const xwork_hook_event* Event, bool External)
{
    if (!T || !Event || !Event->sToolName) return false;
    bool Direct = !strcmp(Event->sToolName,"write") || !strcmp(Event->sToolName,"edit");
    if (!Direct && (Event->ePhase!=XWORK_HOOK_BEFORE_TOOL ||
        !(Event->uEffects & (XWORK_TOOL_EFFECT_WORKSPACE_WRITE | XWORK_TOOL_EFFECT_PROCESS |
            XWORK_TOOL_EFFECT_EXTERNAL_SERVICE)))) return false;
    xerror* Saved = xrtTakeError();
    bool Unchanged=false;
    if (Direct) Unchanged=TurnDirect(T,Event,External);
    else {
        ++T->EffectEpoch;
        if (!T->Scanned) {
            T->Deadline=MdoDeadlineAfterUs(3000000);
            TurnInventory(T,true);
        }
    }
    xrtClearError();
    if (Saved) xrtSetErrorTake(Saved);
    return Unchanged;
}

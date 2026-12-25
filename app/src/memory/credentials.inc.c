/* One authenticated device envelope per project. The switch, revision and
 * records commit together. No generic vault reference or plaintext sidecar.
 * Format v1: NUL-terminated project generation, flag, revision and pairs of
 * alias/value. Bounded fields borrow a single wipeable plaintext allocation. */
typedef struct MdoCredentialBundle {
    MdoCredentialView* View;
    cstr Values[64];
    char Created[24];
    char Scope[128], Path[128];
    bytes Plain;
    size_t Size;
} MdoCredentialBundle;

static bool MdoCredentialIdentity(cstr Project, MdoCredentialBundle* B)
{
    /* The built-in project can exist without a project definition. Never
     * grant a newly registered project its predecessor's authorization. */
    char Path[96], *Data = NULL;
    size_t Size = 0;
    uint64 Created = 0;
    bool Exists=false;
    xfileinfo Info={0};
    snprintf(Path,sizeof(Path),"projects/%s.json",Project);
    if (!MdoHomeExternalStat(Path,&Exists,&Info) || (!Exists && strcmp(Project,"default")))
        return false;
    if (Exists) {
        if (!MdoMemoryReadBounded(Path,8192u,&Data,&Size)) return false;
        xvalue* Doc = xrtJsonParse(xrtStrViewN(Data,Size));
        xstrview Id;
        bool Ok = Doc && MdoMemoryValueString(Doc,"id",&Id) &&
            xrtStrEqual(Id,xrtStrView(Project)) &&
            MdoMemoryValueUInt(Doc,"created_at_us",&Created) && Created;
        xrtValueRelease(Doc);
        xrtFree(Data);
        if (!Ok) return false;
    }
    snprintf(B->Created,sizeof(B->Created),"%llu",(unsigned long long)Created);
    snprintf(B->Scope,sizeof(B->Scope),"mdo.project.credentials.v1/%s",Project);
    return true;
}

static cstr MdoCredentialNext(MdoCredentialBundle* B, size_t* At, size_t Limit)
{
    if (*At >= B->Size) return NULL;
    cstr Start = (cstr)B->Plain + *At;
    cstr End = memchr(Start,0,B->Size - *At);
    if (!End || End == Start || (size_t)(End-Start) > Limit ||
        !xrtUtf8Valid(xrtStrViewN(Start,(size_t)(End-Start)),NULL)) return NULL;
    *At += (size_t)(End-Start)+1u;
    return Start;
}

static size_t MdoCredentialFind(const MdoCredentialView* V, cstr Name)
{
    for (size_t i=0; i<V->Count; ++i)
        if (!strcmp(V->Names[i],Name)) return i;
    return V->Count;
}

static bool MdoCredentialLoad(MdoCredentialBundle* B)
{
    char* Sealed = NULL;
    size_t Size = 0, At = 0;
    MdoCredentialView* V = B->View;
    bool Ok = MdoMemoryReadBounded(B->Path,XS_CREDENTIAL_ENVELOPE_LIMIT,&Sealed,&Size) &&
        xsCredentialUnseal(B->Scope,Sealed,Size,&B->Plain,&B->Size);
    xrtFree(Sealed);
    if (!Ok) return false;
    cstr Created = MdoCredentialNext(B,&At,23u);
    if (!Created) return false;
    if (strcmp(Created,B->Created)) return true; /* same ID, different project */
    cstr Flag = MdoCredentialNext(B,&At,1u);
    cstr Revision = MdoCredentialNext(B,&At,32u);
    if (!Flag || (*Flag!='0' && *Flag!='1') || !Revision ||
        strlen(Revision)!=32u || strspn(Revision,"0123456789abcdef")!=32u) return false;
    V->Enabled = *Flag=='1';
    strcpy(V->Revision,Revision);
    while (At<B->Size) {
        cstr Name = MdoCredentialNext(B,&At,64u);
        cstr Value = MdoCredentialNext(B,&At,4096u);
        if (!MdoMemoryInternalId(Name,65u) || !Value || V->Count>=64u ||
            MdoCredentialFind(V,Name)!=V->Count) return false;
        strcpy(V->Names[V->Count],Name);
        B->Values[V->Count++] = Value;
    }
    return true;
}

static cstr MdoCredentialPublish(MdoCredentialBundle* B)
{
    MdoCredentialView* V = B->View;
    unsigned char Random[16];
    if (!xrtSecureRandom(Random,sizeof(Random))) return "credential_unavailable";
    for (size_t i=0; i<sizeof(Random); ++i)
        snprintf(V->Revision+2*i,3u,"%02x",Random[i]);
    cstr Fields[131] = {B->Created,V->Enabled?"1":"0",V->Revision};
    size_t Count = 3u, Size = 0, Written = 0, SealedSize = 0;
    for (size_t i=0; i<V->Count; ++i) {
        Fields[Count++] = V->Names[i];
        Fields[Count++] = B->Values[i];
    }
    for (size_t i=0; i<Count; ++i) Size += strlen(Fields[i])+1u;
    if (Size>XS_CREDENTIAL_PLAIN_LIMIT) return "credential_limit";
    bytes Plain = xrtMalloc(Size), Sealed = NULL;
    if (!Plain) return "credential_unavailable";
    for (size_t i=0; i<Count; ++i) {
        size_t N = strlen(Fields[i])+1u;
        memcpy(Plain+Written,Fields[i],N);
        Written += N;
    }
    bool Ok = xsCredentialSeal(B->Scope,Plain,Size,&Sealed,&SealedSize);
    xrtSecureZero(Plain,Size);
    xrtFree(Plain);
    Ok = Ok && MdoHomeAtomicWrite(B->Path,Sealed,SealedSize,false);
    xrtFree(Sealed);
    return Ok ? NULL : "credential_unavailable";
}

cstr MdoMemoryCredentials(cstr Project, MdoCredentialOp Op, cstr Revision,
    cstr Name, cstr Value, MdoCredentialView* View, char** Secret)
{
    MdoCredentialBundle B = {0};
    bool Exists = false, Write = Op!=MDO_CRED_LIST && Op!=MDO_CRED_USE;
    xfileinfo Stat = {0};
    cstr Failure = "credential_unavailable";
    if (Secret) *Secret = NULL;
    if (!View || !MdoMemoryInternalId(Project,MDO_MEMORY_PROJECT_CAPACITY) ||
        Op<MDO_CRED_LIST || Op>MDO_CRED_USE ||
        (Write && !Revision && Op!=MDO_CRED_ADD) ||
        (Op>=MDO_CRED_ADD && !MdoMemoryInternalId(Name,65u)) ||
        ((Op==MDO_CRED_ADD || Op==MDO_CRED_REPLACE) &&
         (!MdoMemoryText(Value,4097u,false) || !strcmp(Name,Value))) ||
        (Op==MDO_CRED_USE && !Secret)) return "credential_invalid";
    memset(View,0,sizeof(*View));
    strcpy(View->Revision,"0");
    B.View = View;
    snprintf(B.Path,sizeof(B.Path),"config/secrets/projects/%s.sealed",Project);
    if (!g_MdoMemory.Lock || !xrtMutexLock(g_MdoMemory.Lock)) return Failure;
    if ((Write && !MdoMemoryWriterLock(NULL)) ||
        !MdoHomeExternalStat(B.Path,&Exists,&Stat)) goto done;
    if ((Exists || Write) && !MdoCredentialIdentity(Project,&B)) goto done;
    if (Exists && (Stat.Type!=XFILE_TYPE_FILE || !MdoCredentialLoad(&B))) goto done;
    if (Op==MDO_CRED_LIST) { Failure=NULL; goto done; }
    if (Revision && strcmp(Revision,View->Revision)) { Failure="credential_conflict"; goto done; }
    if (Op==MDO_CRED_ENABLE || Op==MDO_CRED_DISABLE) {
        View->Enabled = Op==MDO_CRED_ENABLE;
    } else {
        if (!View->Enabled && Op!=MDO_CRED_DELETE) { Failure="credential_disabled"; goto done; }
        size_t Index = MdoCredentialFind(View,Name);
        if (Op==MDO_CRED_ADD) {
            if (Index!=View->Count) { Failure="credential_exists"; goto done; }
            if (Index>=64u) { Failure="credential_limit"; goto done; }
            strcpy(View->Names[Index],Name);
            View->Count++;
        } else if (Index==View->Count) { Failure="credential_missing"; goto done; }
        if (Op==MDO_CRED_USE) {
            *Secret=xrtStrDup(B.Values[Index]);
            if (*Secret) Failure=NULL;
            goto done;
        }
        if (Op==MDO_CRED_DELETE) {
            --View->Count;
            if (Index!=View->Count) {
                strcpy(View->Names[Index],View->Names[View->Count]);
                B.Values[Index]=B.Values[View->Count];
            }
        } else B.Values[Index]=Value;
    }
    Failure=MdoCredentialPublish(&B);
done:
    if (B.Plain) { xrtSecureZero(B.Plain,B.Size); xrtFree(B.Plain); }
    xrtMutexUnlock(g_MdoMemory.Lock);
    if (Failure) memset(View,0,sizeof(*View));
    return Failure;
}

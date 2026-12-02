/* Only fully validated manifests replace a known policy, including on restart. */
#ifdef MDO_UPDATE_PUBLIC_KEY_HEX
static bool MdoUpdatePolicySignature(const MdoUpdateStatus* Status)
{
    uint8 Public[32], Signature[64];
    size_t KeyBytes = 0u, SignatureBytes = 0u;
    if (!Status->HasVersionCode ||
        !xrtHexDecode(XRT_STR_LITERAL(MDO_UPDATE_PUBLIC_KEY_HEX), Public, sizeof(Public), &KeyBytes, 0u) ||
        KeyBytes != sizeof(Public) ||
        !xrtHexDecode(xrtStrView(Status->Signature), Signature, sizeof(Signature), &SignatureBytes, 0u) ||
        SignatureBytes != sizeof(Signature)) return false;
    char Code[9], Message[1400];
    MdoVersionCodeFormat(Status->VersionCode, Code);
    int Size = snprintf(Message, sizeof(Message), "mdo-update-v1\n%s\n%s\n%llu\n%s\n%s\n%llu\n%u\n%s",
        Status->Platform, Status->Edition, (unsigned long long)Status->BuildId, Code, Status->Hash,
        (unsigned long long)Status->Bytes, Status->Required ? 1u : 0u, Status->Notes);
    return Size > 0 && (size_t)Size < sizeof(Message) &&
        xrtEd25519Verify(Public, Message, (size_t)Size, Signature);
}
#endif

static bool MdoUpdatePolicyNewer(const MdoUpdateStatus* Status)
{
    /* Android itself forbids a lower/equal installation serial. */
    if (!strncmp(Status->Platform,"android-",8) && Status->BuildId && Status->BuildId<=MdoBuildId()) return false;
    if (Status->HasVersionCode) {
        int Order=MdoVersionCodeCompare(Status->VersionCode,MDO_VERSION_CODE);
        return Order>0 || (Order==0 && Status->BuildId>MdoBuildId());
    }
    return !Status->BuildId || Status->BuildId>MdoBuildId();
}
static bool MdoUpdatePolicyParse(xvalue* Root,MdoUpdateStatus* Status)
{
    char Platform[32], Download[160], Expected[160]; uint64 Size = 0; int64 Signed;
    xvalue* Number = xrtValueObjectGet(Root,XRT_STR_LITERAL("size"));
    xvalue* Required = xrtValueObjectGet(Root,XRT_STR_LITERAL("required"));
    if((!strncmp(Status->Platform,"linux-",6)||(!strcmp(Status->Platform,"windows-x86_64")&&!strcmp(Status->Edition,"server"))) &&
       (!xrtValueObjectGet(Root,XRT_STR_LITERAL("edition")) || !xrtValueObjectGet(Root,XRT_STR_LITERAL("build_id"))))return false;
    bool Force = false;
    bool Ok = xrtValueGetUInt(Number,&Size) ||
        (xrtValueGetInt(Number,&Signed) && Signed > 0 && (Size=(uint64)Signed)!=0);
    Ok = Ok && Root && xrtValueType(Root) == XVALUE_OBJECT && Size && Size <= MDO_UPDATE_LIMIT &&
        (!Required || xrtValueGetBool(Required,&Force)) &&
        MdoUpdateText(Root,"platform",Platform,sizeof(Platform)) && !strcmp(Platform,Status->Platform) &&
        MdoUpdateText(Root,"sha256",Status->Hash,sizeof(Status->Hash)) && MdoUpdateHashValid(Status->Hash) &&
        MdoUpdateText(Root,"url",Download,sizeof(Download)) &&
        MdoUpdateText(Root,"notes",Status->Notes,sizeof(Status->Notes));
    if (!Ok) return false;
    snprintf(Expected,sizeof(Expected),"/update/download/%s/%s",Status->Platform,Status->Hash);
    if (strcmp(Expected,Download)) {
        snprintf(Expected,sizeof(Expected),"/mdo/blob/%s",Status->Hash);
        if(strcmp(Expected,Download))return false;
    }
    snprintf(Status->DownloadPath,sizeof(Status->DownloadPath),"%s",Download);
    Status->BuildId=0;
    xvalue* Build=xrtValueObjectGet(Root,XRT_STR_LITERAL("build_id"));
    if(Build) {if(!xrtValueGetUInt(Build,&Status->BuildId)) {int64 Id=0; if(!xrtValueGetInt(Build,&Id)||Id<10000000)return false; Status->BuildId=(uint64)Id;} if(Status->BuildId<10000000||Status->BuildId>99999999)return false;}
    Status->VersionCode=0; Status->HasVersionCode=false;
    if(xrtValueObjectGet(Root,XRT_STR_LITERAL("version_code"))) {
        char Code[12];
        if(!Status->BuildId || !MdoUpdateText(Root,"version_code",Code,sizeof(Code)) || !MdoVersionCodeParse(Code,&Status->VersionCode))return false;
        Status->HasVersionCode=true;
    }
    char Edition[16];
    if(xrtValueObjectGet(Root,XRT_STR_LITERAL("edition"))) {
        if(!MdoUpdateText(Root,"edition",Edition,sizeof(Edition)) ||
           ((!strncmp(Status->Platform,"linux-",6)||!strcmp(Status->Platform,"windows-x86_64"))?strcmp(Edition,Status->Edition):(strcmp(Edition,"lite")&&strcmp(Edition,"full"))))return false;
        snprintf(Status->Edition,sizeof(Status->Edition),"%s",Edition);
    }
    Status->Required = Force; Status->Bytes = Size;
    Status->Signature[0] = 0;
#ifdef MDO_UPDATE_PUBLIC_KEY_HEX
    if (strncmp(Status->Platform, "android-", 8u))
        return xrtValueObjectGet(Root, XRT_STR_LITERAL("edition")) && Required &&
            MdoUpdateText(Root, "signature", Status->Signature, sizeof(Status->Signature)) &&
            MdoUpdatePolicySignature(Status);
#endif
    return true;
}
static bool MdoUpdatePolicyWrite(const MdoUpdateStatus* Status)
{
    xvalue* Root = xrtValueObject(); size_t Size = 0; char Url[128],Code[9]; str Json = NULL;
    MdoVersionCodeFormat(Status->VersionCode,Code);
    snprintf(Url,sizeof(Url),"%s",Status->DownloadPath);
    bool Ok = Root &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("platform"),xrtValueString(xrtStrView(Status->Platform))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("edition"),xrtValueString(xrtStrView(Status->Edition))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("sha256"),xrtValueString(xrtStrView(Status->Hash))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("url"),xrtValueString(xrtStrView(Url))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("notes"),xrtValueString(xrtStrView(Status->Notes))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("size"),xrtValueUInt(Status->Bytes)) &&
        (!Status->BuildId || xrtValueObjectSetNew(Root,XRT_STR_LITERAL("build_id"),xrtValueUInt(Status->BuildId))) &&
        (!Status->HasVersionCode || xrtValueObjectSetNew(Root,XRT_STR_LITERAL("version_code"),xrtValueString(xrtStrView(Code)))) &&
        (!Status->Signature[0] || xrtValueObjectSetNew(Root,XRT_STR_LITERAL("signature"),xrtValueString(xrtStrView(Status->Signature)))) &&
        xrtValueObjectSetNew(Root,XRT_STR_LITERAL("required"),xrtValueBool(Status->Required));
    if (Ok) Json = xrtJsonStringify(Root,false,&Size);
    Ok = Json && MdoHomeAtomicWrite("data/update/policy.json",Json,Size,false);
    xrtFree(Json); xrtValueRelease(Root); return Ok;
}
static bool MdoUpdatePolicySave(const MdoUpdateStatus* Status)
{
    bool Exists=false;xfileinfo Info;
    if(!MdoHomeExternalStat("data/update/policy.json",&Exists,&Info))return false;
    /* Ordinary startup checks remain read only. Explicit downloads always
     * write their accepted policy so they can be recovered after restart. */
    return !Status->Required&&!Exists?true:MdoUpdatePolicyWrite(Status);
}
static void MdoUpdatePolicyLoad(MdoUpdateStatus* Status)
{
    xfile File = MdoHomeOpenRead("data/update/policy.json");
    if (!File) return;
    char Text[8192]; uint64 Size = 0; size_t Got = 0; xvalue* Root = NULL;
    MdoUpdateStatus Next = *Status; xjsonreadconfig Config;
    xrtJsonReadConfigInit(&Config); Config.MaxInputBytes = sizeof(Text);
    Config.MaxDepth = 4; Config.MaxValues = 64;
    if (xrtFileSize(File,&Size) && Size && Size <= sizeof(Text) &&
        xrtRead(File,Text,(size_t)Size,&Got) && Got == Size)
        Root = xrtJsonRead(xrtStrViewN(Text,Got),&Config);
    if (MdoUpdatePolicyParse(Root,&Next)) {
        bool HasHash = MdoUpdateFileHash(g_MdoUpdate.Source,Next.LocalHash,
            !strcmp(Next.Platform,"windows-x86_64"));
        Next.Available = (!HasHash || strcmp(Next.LocalHash,Next.Hash) != 0) && MdoUpdatePolicyNewer(&Next);
        /* Reuse a downloaded package only after independently checking disk. */
        str Path = MdoHomeExternalPath(MdoUpdateDownloadRelative()); char Hash[65];
        Next.Ready = Next.Available && Path && MdoUpdateFileHash(Path,Hash,false) && !strcmp(Hash,Next.Hash);
        xrtFree(Path); *Status = Next;
        MdoUpdateComplete(Status,Next.Available ? (Next.Ready ? "ready" : "available") : "current","");
    } else MdoUpdateComplete(Status,"error","Invalid cached update policy; check again online");
    xrtValueRelease(Root); xrtClose(File);
}

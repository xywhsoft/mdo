#include <string.h>
#include "store.h"

bool MdoServiceRead(cstr Path, size_t Limit, xvalue** Document)
{
    return MdoServiceReadSized(Path, Limit, Document, NULL, NULL);
}

void MdoBindingCacheClear(MdoBindingCache* Cache)
{
    xrtValueRelease(Cache->Parsed);
    if (Cache->Raw) xrtSecureZero(Cache->Raw,Cache->Length);
    xrtFree(Cache->Raw);
    Cache->Raw=NULL;
    Cache->Parsed=NULL;
    Cache->Length=0;
}

static xvalue* MdoBindingDecode(MdoBindingCache* Cache, cstr Path, xstrview Bytes,
    const xjsonreadconfig* Config)
{
    /* Never serve a hit from a timestamp, identity or length alone. */
    if (Cache->Parsed && Cache->Length==Bytes.Size && !strcmp(Cache->Path,Path) &&
        !memcmp(Cache->Raw,Bytes.Data,Bytes.Size)) return xrtValueRetain(Cache->Parsed);
    MdoBindingCacheClear(Cache);
    xallocationscope Scope={0};
    if (!Cache->Budget || Bytes.Size<16384u || strlen(Path)>=sizeof(Cache->Path))
        return xrtJsonRead(Bytes,Config);
    xallocationbudgetinfo Info={.Size=sizeof(Info)};
    if (!xrtAllocationBudgetInfo(Cache->Budget,&Info) || Info.Limit-Info.LiveBytes<=Bytes.Size ||
        !xrtAllocationBudgetEnter(Cache->Budget,&Scope)) {
        xrtClearError();
        return xrtJsonRead(Bytes,Config);
    }
    /* Do not override an enclosing caller's allocation limit. */
    xvalue* Parsed=Scope.Previous ? NULL : xrtJsonRead(Bytes,Config);
    char* Raw=xrtValueType(Parsed)==XVALUE_OBJECT ? xrtMalloc(Bytes.Size) : NULL;
    bool Bypass=Scope.Previous || Scope.Rejections;
    if (!xrtAllocationBudgetLeave(&Scope)) {
        xrtFree(Raw);
        xrtValueRelease(Parsed);
        return NULL;
    }
    if (Raw && (Cache->Parsed=xrtValueRetain(Parsed))) {
        memcpy(Raw,Bytes.Data,Bytes.Size);
        memcpy(Cache->Path,Path,strlen(Path)+1u);
        Cache->Raw=Raw;
        Cache->Length=Bytes.Size;
    } else if (Parsed || Bypass) {
        xrtFree(Raw);
        xrtClearError();
        if (!Parsed) return xrtJsonRead(Bytes,Config);
    }
    return Parsed;
}

bool MdoServiceReadSized(cstr Path, size_t Limit, xvalue** Document, size_t* Size, MdoBindingCache* Cache)
{
    *Document = NULL;
    if (Size) *Size = 0u;
    xfileinfo Stat;
    bool Exists = false;
    if (!MdoHomeExternalStat(Path, &Exists, &Stat)) return false;
    if (!Exists) return true;
    if (Stat.Type != XFILE_TYPE_FILE) return false;
    /* The writer may publish a different generation after the path check.
     * Size, limit and bytes must describe the same open file. */
    xfile File = MdoHomeOpenRead(Path);
    if (!File) return false;
    bool Ok = xrtFileStat(File, &Stat) && Stat.Type == XFILE_TYPE_FILE &&
        (Stat.Available & XFILE_INFO_SIZE) && Stat.Size && Stat.Size <= Limit;
    char* Bytes = Ok ? xrtMalloc((size_t)Stat.Size) : NULL;
    Ok = Bytes && xrtReadFull(File, Bytes, (size_t)Stat.Size, NULL);
    if (!xrtClose(File)) Ok = false;
    xjsonreadconfig Config;
    xrtJsonReadConfigInit(&Config);
    Config.MaxInputBytes = Limit;
    Config.MaxStringBytes = Limit;
    if (Ok) {
        xstrview Input=xrtStrViewN(Bytes,(size_t)Stat.Size);
        *Document=Cache ? MdoBindingDecode(Cache,Path,Input,&Config) : xrtJsonRead(Input,&Config);
    }
    if (Bytes) xrtSecureZero(Bytes, (size_t)Stat.Size);
    xrtFree(Bytes);
    if (xrtValueType(*Document) == XVALUE_OBJECT) {
        if (Size) *Size = (size_t)Stat.Size;
        return true;
    }
    xrtValueRelease(*Document);
    *Document = NULL;
    return false;
}

bool MdoServiceWrite(cstr Path, size_t Limit, const xvalue* Document)
{
    size_t Size = 0u;
    char* Json = xrtJsonStringify(Document, false, &Size);
    bool Ok = Json && Size && Size <= Limit && MdoHomeAtomicWrite(Path, Json, Size, false);
    if (Json) xrtSecureZero(Json, Size);
    xrtFree(Json);
    return Ok;
}

static void MdoServiceHex(const unsigned char* Bytes, size_t Count, char* Out)
{
    static const char Digits[] = "0123456789abcdef";
    for (size_t i = 0; i < Count; ++i) {
        Out[2*i] = Digits[Bytes[i] >> 4];
        Out[2*i + 1] = Digits[Bytes[i] & 15u];
    }
    Out[2*Count] = 0;
}

bool MdoServiceRandom(char* Out, size_t Bytes)
{
    unsigned char Random[32];
    if (!Bytes || Bytes > sizeof(Random) || !xrtSecureRandom(Random, Bytes)) return false;
    MdoServiceHex(Random, Bytes, Out);
    xrtSecureZero(Random, sizeof(Random));
    return true;
}

bool MdoServiceDigest(const void* Bytes, size_t Size, char Out[65])
{
    unsigned char Hash[32];
    if (!xrtSha256(Bytes, Size, Hash)) return false;
    MdoServiceHex(Hash, sizeof(Hash), Out);
    xrtSecureZero(Hash, sizeof(Hash));
    return true;
}

bool MdoServiceHexId(cstr Text, size_t Length)
{
    if (!Text || strlen(Text) != Length) return false;
    for (size_t i = 0; i < Length; ++i)
        if (!((Text[i] >= 'a' && Text[i] <= 'f') || (Text[i] >= '0' && Text[i] <= '9')))
            return false;
    return true;
}

bool MdoServiceText(cstr Text, size_t MaxBytes)
{
    if (!Text || !Text[0] || strlen(Text) > MaxBytes || !xrtUtf8Valid(xrtStrView(Text), NULL)) return false;
    for (size_t i = 0; Text[i]; ++i)
        if ((unsigned char)Text[i] < 32u || Text[i] == 127) return false;
    return true;
}

/* Delimited whitelist for small, closed request documents. */
bool MdoServiceFields(const xvalue* Doc, cstr Allowed)
{
    if (xrtValueType(Doc) != XVALUE_OBJECT) return false;
    for (size_t i = 0; i < xrtValueCount(Doc); ++i) {
        xstrview Key = {0};
        if (!xrtValueObjectAt(Doc, i, &Key) || !Key.Size) return false;
        cstr Start = Allowed;
        for (;;) {
            cstr End = strchr(Start, ' ');
            size_t Size = End ? (size_t)(End - Start) : strlen(Start);
            if (Size == Key.Size && !memcmp(Start, Key.Data, Size)) break;
            if (!End) return false;
            Start = End + 1;
        }
    }
    return true;
}

bool MdoServiceBool(const xvalue* Doc, cstr Field)
{
    bool Flag = false;
    return xrtValueGetBool(SdkGet(Doc, Field), &Flag) && Flag;
}

uint64 MdoServiceNumber(const xvalue* Doc, cstr Field)
{
    uint64 Number = 0;
    return SdkUInt(SdkGet(Doc, Field), &Number) ? Number : 0u;
}

bool MdoServicePutBool(xvalue* Doc, cstr Field, bool Value)
{
    return xrtValueObjectSetNew(Doc, xrtStrView(Field), xrtValueBool(Value));
}

bool MdoServiceInvalid(MdoOperationFailure* Failure, cstr Message)
{
    return MdoOperationFail(Failure, 422u, "invalid_request", Message);
}

bool MdoServiceUnavailable(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 503u, "service_unavailable", "The service operation could not be completed");
}

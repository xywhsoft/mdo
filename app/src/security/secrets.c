#include <string.h>
#include <stdio.h>

#include "../../include/mdo/home.h"
#include "../../include/mdo/secrets.h"

#define MDO_SECRET_ERROR_DOMAIN "mdo.secrets"
#define MDO_SECRET_REFERENCE_LIMIT 2048u

typedef enum MdoSecretError {
    MDO_SECRET_ERROR_ARGUMENT = 1,
    MDO_SECRET_ERROR_UNAVAILABLE,
    MDO_SECRET_ERROR_STORAGE,
    MDO_SECRET_ERROR_LIMIT
} MdoSecretError;

static void MdoSecretSetError(xerrkind Kind, MdoSecretError Code,
    cstr Message)
{
    xerror* pError = xrtErrorCreate(Kind, MDO_SECRET_ERROR_DOMAIN,
        (int32)Code, Message);
    if ( pError != NULL ) xrtSetErrorTake(pError);
}

static bool MdoSecretBytesContainZero(const void* Data, size_t Size)
{
    const unsigned char* pBytes = (const unsigned char*)Data;
    size_t i;
    for ( i = 0u; i < Size; ++i )
        if ( pBytes[i] == 0u ) return true;
    return false;
}

static bool MdoSecretPrefix(xstrview Reference, cstr Prefix)
{
    size_t Length = strlen(Prefix);
    return Reference.Data != NULL && Reference.Size > Length &&
        memcmp(Reference.Data, Prefix, Length) == 0;
}

static bool MdoSecretVaultReference(xstrview Reference, cstr Prefix)
{
    if (Reference.Size != 70u || !MdoSecretPrefix(Reference, Prefix)) return false;
    for (size_t i = 6u; i < Reference.Size; ++i) {
        char Byte = Reference.Data[i];
        if (!((Byte >= '0' && Byte <= '9') || (Byte >= 'a' && Byte <= 'f'))) return false;
    }
    return true;
}

bool MdoSearchSecretReference(xstrview Reference)
{
    return MdoSecretVaultReference(Reference, "srchv:");
}

bool MdoSecretReferenceSyntaxValid(xstrview Reference)
{
    if ( Reference.Size == 0u ||
         Reference.Size > MDO_SECRET_REFERENCE_LIMIT ||
         MdoSecretBytesContainZero(Reference.Data, Reference.Size) )
        return false;
    if ( MdoSecretVaultReference(Reference, "vault:") ) return true;
    return MdoSecretPrefix(Reference, "env:") ||
        MdoSecretPrefix(Reference, "file:") ||
        MdoSecretPrefix(Reference, "keychain:") ||
        MdoSecretPrefix(Reference, "prompt:");
}

static bool MdoSecretVaultPath(cstr Reference, char Path[112])
{
    if ( Reference == NULL || strncmp(Reference, "vault:", 6u) != 0 ||
         !MdoSecretReferenceSyntaxValid(xrtStrView(Reference)) ) return false;
    snprintf(Path, 112u, "config/secrets/models/%s.key", Reference + 6u);
    return true;
}

static bool MdoSearchSecretPath(cstr Reference, char Path[112])
{
    if (!MdoSearchSecretReference(xrtStrView(Reference))) return false;
    snprintf(Path, 112u, "config/secrets/search/%s.key", Reference + 6u);
    return true;
}

static bool MdoSecretStoreScoped(cstr Value, char Reference[MDO_SECRET_VAULT_REFERENCE_CAPACITY], bool Search)
{
    unsigned char Random[32]; char Path[112]; bytes Envelope = NULL;
    size_t Size, EnvelopeSize = 0u, i; bool Ok;
    if ( Value == NULL || Reference == NULL || (Size = strlen(Value)) == 0u || Size > 4096u ) return false;
    Reference[0] = '\0';
    /* Consumers validate their own syntax: HTTP auth can contain spaces,
     * and environment credentials can contain non-ASCII text. */
    if ( !xrtUtf8Valid((xstrview){ Value, Size }, NULL) ) return false;
    if ( !xrtSecureRandom(Random, sizeof(Random)) ) return false;
    strcpy(Reference, Search ? "srchv:" : "vault:");
    for ( i = 0u; i < sizeof(Random); i++ ) snprintf(Reference + 6u + i * 2u, 3u, "%02x", Random[i]);
    xrtSecureZero(Random, sizeof(Random));
    Ok = (Search ? MdoSearchSecretPath(Reference, Path) : MdoSecretVaultPath(Reference, Path)) &&
        xsCredentialSeal(Reference, Value, Size, &Envelope, &EnvelopeSize) &&
        MdoHomeAtomicWrite(Path, Envelope, EnvelopeSize, false);
    xrtFree(Envelope);
    if ( !Ok ) Reference[0] = '\0';
    return Ok;
}

bool MdoSecretStore(cstr Value, char Reference[MDO_SECRET_VAULT_REFERENCE_CAPACITY])
{
    return MdoSecretStoreScoped(Value, Reference, false);
}

bool MdoSearchSecretStore(cstr Value, char Reference[MDO_SECRET_VAULT_REFERENCE_CAPACITY])
{
    return MdoSecretStoreScoped(Value, Reference, true);
}

bool MdoSecretDiscard(cstr Reference)
{
    char Path[112];
    return MdoSecretVaultPath(Reference, Path) && MdoHomeRemove(Path, false);
}

bool MdoSearchSecretDiscard(cstr Reference)
{
    char Path[112];
    return MdoSearchSecretPath(Reference, Path) && MdoHomeRemove(Path, false);
}

static bool MdoSecretEnvelope(cstr Path, bytes* Envelope, size_t* Size)
{
    xfile File = MdoHomeOpenRead(Path);
    xfileinfo Info = {0};
    bytes Contents = NULL;
    bool Ok = File && xrtFileStat(File, &Info) && Info.Size &&
        Info.Size <= XS_CREDENTIAL_ENVELOPE_LIMIT;
    if (Ok) {
        Contents = xrtMalloc((size_t)Info.Size);
        Ok = Contents && xrtReadFull(File, Contents, (size_t)Info.Size, NULL);
    }
    if (File && !xrtClose(File)) Ok = false;
    if (!Ok) { xrtFree(Contents); return false; }
    *Envelope = Contents;
    *Size = (size_t)Info.Size;
    return true;
}

bool MdoSearchSecretEnvelope(cstr Reference, bytes* Envelope, size_t* Size)
{
    char Path[112];
    return MdoSearchSecretPath(Reference, Path) && MdoSecretEnvelope(Path, Envelope, Size);
}

static bool MdoSecretUnseal(cstr Reference, const void* Envelope, size_t EnvelopeSize,
    size_t Limit, char** Value)
{
    bytes Plain = NULL;
    size_t Size = 0u;
    bool Ok = Envelope && xsCredentialUnseal(Reference, Envelope, EnvelopeSize, &Plain, &Size) &&
        Size && Size <= Limit && !MdoSecretBytesContainZero(Plain, Size) &&
        xrtUtf8Valid(xrtStrViewN((cstr)Plain, Size), NULL);
    if (Ok) { *Value = xrtStrDupN((cstr)Plain, Size); Ok = *Value != NULL; }
    if (Plain) { xrtSecureZero(Plain, Size); xrtFree(Plain); }
    return Ok;
}

bool MdoSearchSecretUnseal(cstr Reference, const void* Envelope, size_t Size, char** Value)
{
    return MdoSearchSecretReference(xrtStrView(Reference)) &&
        MdoSecretUnseal(Reference, Envelope, Size, 4096u, Value);
}

static bool MdoSecretReadVault(cstr Reference, size_t Limit, char** Value)
{
    char Path[112];
    bytes Envelope = NULL; size_t Size = 0u;
    bool Ok = MdoSecretVaultPath(Reference, Path) && MdoSecretEnvelope(Path, &Envelope, &Size) &&
        MdoSecretUnseal(Reference, Envelope, Size, Limit, Value);
    xrtFree(Envelope);
    if ( !Ok ) { MdoSecretRelease(Value); MdoSecretSetError(XERR_NOT_FOUND,
        MDO_SECRET_ERROR_UNAVAILABLE, "saved API key is unavailable on this device; enter it again"); }
    return Ok;
}

static bool MdoSecretPortablePath(cstr Path)
{
    const unsigned char* p = (const unsigned char*)Path;
    const unsigned char* pSegment;
    if ( p == NULL || p[0] == 0u || p[0] == '/' || p[0] == '\\' )
        return false;
    pSegment = p;
    for ( ; ; ++p ) {
        if ( *p == '\\' || *p == ':' || (*p != 0u && *p < 0x20u) )
            return false;
        if ( *p == '/' || *p == 0u ) {
            size_t Size = (size_t)(p - pSegment);
            if ( Size == 0u || (Size == 1u && pSegment[0] == '.') ||
                 (Size == 2u && pSegment[0] == '.' &&
                  pSegment[1] == '.') ) return false;
            if ( *p == 0u ) return true;
            pSegment = p + 1;
        }
    }
}

void MdoSecretRelease(char** ppValue)
{
    char* Value;
    if ( ppValue == NULL || *ppValue == NULL ) return;
    Value = *ppValue;
    *ppValue = NULL;
    xrtSecureZero(Value, strlen(Value));
    xrtFree(Value);
}

static bool MdoSecretReadFile(cstr Path, size_t Limit, char** ppValue)
{
    xfile File = NULL;
    xfileinfo Info;
    char* Value = NULL;
    size_t Size;
    size_t Utf8Error = 0u;
    bool Ok = false;

    if ( !MdoSecretPortablePath(Path) ) {
        MdoSecretSetError(XERR_ARGUMENT, MDO_SECRET_ERROR_ARGUMENT,
            "file secret reference must be a portable Home-relative path");
        return false;
    }
    File = MdoHomeOpenRead(Path);
    if ( File == NULL ) {
        xrtClearError();
        MdoSecretSetError(XERR_NOT_FOUND, MDO_SECRET_ERROR_UNAVAILABLE,
            "file secret reference is unavailable");
        return false;
    }
    memset(&Info, 0, sizeof(Info));
    if ( !xrtFileStat(File, &Info) ||
         (Info.Available & XFILE_INFO_SIZE) == 0u ||
         Info.Size > Limit || Info.Size > SIZE_MAX - 1u ) {
        MdoSecretSetError(XERR_RANGE, MDO_SECRET_ERROR_LIMIT,
            "file secret exceeds its size limit");
        goto done;
    }
    Size = (size_t)Info.Size;
    Value = (char*)xrtMalloc(Size + 1u);
    if ( Value == NULL ) goto done;
    if ( Size != 0u && !xrtReadFull(File, Value, Size, NULL) ) {
        MdoSecretSetError(XERR_IO, MDO_SECRET_ERROR_STORAGE,
            "file secret cannot be read completely");
        goto done;
    }
    if ( Size != 0u && Value[Size - 1u] == '\n' ) {
        --Size;
        if ( Size != 0u && Value[Size - 1u] == '\r' ) --Size;
    }
    Value[Size] = '\0';
    if ( Size == 0u || MdoSecretBytesContainZero(Value, Size) ||
         !xrtUtf8Valid((xstrview){ Value, Size }, &Utf8Error) ) {
        MdoSecretSetError(XERR_ARGUMENT, MDO_SECRET_ERROR_ARGUMENT,
            "file secret must contain nonempty UTF-8 text without NUL bytes");
        goto done;
    }
    *ppValue = Value;
    Value = NULL;
    Ok = true;

done:
    if ( File != NULL && !xrtClose(File) ) Ok = false;
    if ( Value != NULL ) {
        xrtSecureZero(Value, (size_t)Info.Size);
        xrtFree(Value);
    }
    if ( !Ok ) MdoSecretRelease(ppValue);
    return Ok;
}

bool MdoSecretResolve(xstrview Reference, size_t Limit, char** ppValue)
{
    char* Text = NULL;
    char* Value = NULL;
    bool Ok = false;
    if ( ppValue == NULL || Limit == 0u ||
         !MdoSecretReferenceSyntaxValid(Reference) ) {
        MdoSecretSetError(XERR_ARGUMENT, MDO_SECRET_ERROR_ARGUMENT,
            "secret_ref is invalid");
        return false;
    }
    *ppValue = NULL;
    Text = xrtStrDupN(Reference.Data, Reference.Size);
    if ( Text == NULL ) return false;
    if ( strncmp(Text, "vault:", 6u) == 0 ) {
        Ok = MdoSecretReadVault(Text, Limit, ppValue);
    } else if ( strncmp(Text, "env:", 4u) == 0 ) {
        cstr Name = Text + 4u;
        if ( Name[0] == '\0' || strlen(Name) > 256u ||
             strchr(Name, '=') != NULL || !xrtEnvLookup(Name, &Value) ||
             Value == NULL || Value[0] == '\0' || strlen(Value) > Limit ) {
            xrtFree(Value);
            Value = NULL;
            MdoSecretSetError(XERR_NOT_FOUND, MDO_SECRET_ERROR_UNAVAILABLE,
                "environment secret reference is unavailable");
        } else {
            *ppValue = Value;
            Value = NULL;
            Ok = true;
        }
    } else if ( strncmp(Text, "file:", 5u) == 0 ) {
        Ok = MdoSecretReadFile(Text + 5u, Limit, ppValue);
    } else if ( strncmp(Text, "keychain:", 9u) == 0 ) {
        MdoSecretSetError(XERR_UNSUPPORTED, MDO_SECRET_ERROR_UNAVAILABLE,
            "keychain secret references are unavailable on this build");
    } else if ( strncmp(Text, "prompt:", 7u) == 0 ) {
        MdoSecretSetError(XERR_UNSUPPORTED, MDO_SECRET_ERROR_UNAVAILABLE,
            "prompt secret references require an interactive resolver");
    }
    xrtFree(Text);
    if ( Value != NULL ) {
        xrtSecureZero(Value, strlen(Value));
        xrtFree(Value);
    }
    return Ok;
}

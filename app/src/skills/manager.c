#include "../../include/mdo/extension_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../include/mdo/home.h"
#include "../../include/mdo/extensions.h"
#include "../../include/mdo/extension_manifest.h"
#include "../../include/mdo/skills.h"
#include "../../include/mdo/tool_catalog.h"
#include "discovery.inc.c"
#include "../../include/mdo/extension_files.h"

#define MDO_SKILL_COUNT_LIMIT 256u
#define MDO_SKILL_DIAGNOSTIC_LIMIT 256u
#define MDO_SKILL_DOCUMENT_LIMIT MDO_SKILL_TEXT_LIMIT
#define MDO_SKILL_RESOURCE_LIMIT (8u * 1024u * 1024u)
#define MDO_SKILL_RESOURCE_COUNT_LIMIT MDO_EXTENSION_DIRECTORY_ENTRIES
#define MDO_SKILL_PATH_LIMIT MDO_EXTENSION_PATH_BYTES
#define MDO_SKILL_ERROR_LIMIT 1024u

typedef struct MdoSkillResource {
    MdoSkillResourceKind Kind;
    char* Path;
    size_t Bytes;
    xfileinfo Info;
    bytes CachedData;
} MdoSkillResource;

typedef struct MdoSkillEntry {
    bool External;
    bool Visible;
    const char* Scope;
    char* NativeRoot;
    char *DirectoryId,*EntryFile;
    MdoExtensionLease* DirectoryLease;
    xwork_skill_document* Header;
    xwork_skill_info Info;
    const char** Tools;
    char* Id;
    char* SourcePath;
    char* VirtualDirectory;
    char* RelativeDirectory;
    xfileinfo DocumentInfo;
    size_t BodyOffset;
    size_t BodyBytes;
    size_t EstimatedTokens;
    char* CachedBody;
    MdoSkillResource* Resources;
    size_t ResourceCount;
    size_t ResourceCapacity;
} MdoSkillEntry;

struct MdoSkillCatalog {
    xatomic32 Refs;
    xmutex* CacheLock;
    uint64 Generation;
    MdoSkillEntry* Entries;
    size_t Count;
    size_t Capacity;
    MdoSkillDiagnostics* Diagnostics;
};

typedef struct MdoSkillDiagnosticEntry {
    MdoSkillDiagnosticStage Stage;
    char* SkillId;
    char* SourcePath;
    char* Message;
} MdoSkillDiagnosticEntry;

struct MdoSkillDiagnostics {
    xatomic32 Refs;
    MdoSkillDiagnosticEntry* Entries;
    size_t Count;
    size_t Capacity;
};

typedef struct MdoSkillSource {
    bool External;
    const char* Scope;
    char* NativeRoot;
    char *DirectoryId,*EntryFile;
    char* Id;
    char* VirtualDirectory;
    char* RelativeDirectory;
} MdoSkillSource;

typedef struct MdoSkillState {
    xmutex* Lock;
    MdoSkillCatalog* Catalog;
    MdoSkillDiagnostics* Diagnostics;
    uint64 NextGeneration;
    bool Initialized;
} MdoSkillState;

typedef enum MdoSkillLoadStatus {
    MDO_SKILL_LOAD_OK = 0,
    MDO_SKILL_LOAD_INVALID,
    MDO_SKILL_LOAD_FATAL
} MdoSkillLoadStatus;

static MdoSkillState g_MdoSkills;

static void MdoSkillsSetError(cstr Message)
{
    xerror* pError = xrtErrorCreate(XERR_STATE, "mdo.skills", 1,
        Message != NULL ? Message : "Skill operation failed");
    if ( pError != NULL ) xrtSetErrorTake(pError);
}

static void MdoSkillsCopyError(char* Target, size_t Capacity, cstr Message)
{
    if ( Target == NULL || Capacity == 0u ) return;
    snprintf(Target, Capacity, "%s", Message != NULL ? Message :
        "Skill operation failed");
}

static bool MdoSkillsMemoryError(void)
{
    const xerror* pError = xrtGetError();
    return pError != NULL && xrtErrorKind(pError) == XERR_MEMORY;
}

static bool MdoSkillsGrow(void** ppItems, size_t* pCapacity,
    size_t Count, size_t ItemSize, size_t Limit)
{
    size_t Capacity;
    void* pItems;

    if ( Count > Limit || ItemSize == 0u ) return false;
    if ( Count <= *pCapacity ) return true;
    Capacity = *pCapacity != 0u ? *pCapacity : 4u;
    while ( Capacity < Count ) {
        if ( Capacity > Limit / 2u ) {
            Capacity = Limit;
            break;
        }
        Capacity *= 2u;
    }
    if ( Capacity < Count || Capacity > SIZE_MAX / ItemSize ) return false;
    pItems = xrtRealloc(*ppItems, Capacity * ItemSize);
    if ( pItems == NULL ) return false;
    *ppItems = pItems;
    *pCapacity = Capacity;
    return true;
}

static bool MdoSkillsIdValid(cstr Id)
{
    return MdoExtensionAlias(Id);
}

static bool MdoSkillsContainsByte(const void* Data, size_t Size,
    unsigned char Value)
{
    const unsigned char* pBytes = (const unsigned char*)Data;
    size_t i;
    for ( i = 0u; i < Size; ++i ) {
        if ( pBytes[i] == Value ) return true;
    }
    return false;
}

static void MdoSkillsResourceUnit(MdoSkillResource* pResource)
{
    if ( pResource == NULL ) return;
    xrtFree(pResource->Path);
    xrtFree(pResource->CachedData);
    memset(pResource, 0, sizeof(*pResource));
}

static void MdoSkillsEntryUnit(MdoSkillEntry* pEntry)
{
    size_t i;
    if ( pEntry == NULL ) return;
    for ( i = 0u; i < pEntry->ResourceCount; ++i )
        MdoSkillsResourceUnit(&pEntry->Resources[i]);
    xrtFree(pEntry->Resources);
    xrtFree(pEntry->Tools);
    xworkSkillDestroy(pEntry->Header);
    xrtFree(pEntry->Id);
    xrtFree(pEntry->SourcePath);
    xrtFree(pEntry->VirtualDirectory);
    xrtFree(pEntry->RelativeDirectory);
    xrtFree(pEntry->NativeRoot);xrtFree(pEntry->DirectoryId);xrtFree(pEntry->EntryFile);MdoExtensionsRelease(pEntry->DirectoryLease);
    xrtFree(pEntry->CachedBody);
    memset(pEntry, 0, sizeof(*pEntry));
}

static MdoSkillCatalog* MdoSkillsCatalogCreate(uint64 Generation)
{
    MdoSkillCatalog* pCatalog = (MdoSkillCatalog*)xrtCalloc(1u,
        sizeof(*pCatalog));
    if ( pCatalog == NULL ) return NULL;
    pCatalog->CacheLock = xrtMutexCreate();
    if ( pCatalog->CacheLock == NULL ) {
        xrtFree(pCatalog);
        return NULL;
    }
    xrtAtomic32Init(&pCatalog->Refs, 1u);
    pCatalog->Generation = Generation;
    return pCatalog;
}

MdoSkillCatalog* MdoSkillCatalogRef(MdoSkillCatalog* pCatalog)
{
    uint32 Refs;
    if ( pCatalog == NULL ) return NULL;
    Refs = xrtAtomic32Load(&pCatalog->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 Expected = Refs;
        if ( Refs == 0u || Refs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&pCatalog->Refs, &Expected,
                Refs + 1u, XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) )
            return pCatalog;
        Refs = Expected;
    }
}

void MdoSkillCatalogRelease(MdoSkillCatalog* pCatalog)
{
    uint32 Previous;
    size_t i;
    if ( pCatalog == NULL ) return;
    Previous = xrtAtomic32FetchSub(&pCatalog->Refs, 1u, XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    for ( i = 0u; i < pCatalog->Count; ++i )
        MdoSkillsEntryUnit(&pCatalog->Entries[i]);
    MdoSkillDiagnosticsRelease(pCatalog->Diagnostics);
    xrtFree(pCatalog->Entries);
    (void)xrtMutexDestroy(pCatalog->CacheLock);
    xrtFree(pCatalog);
}

static MdoSkillDiagnostics* MdoSkillsDiagnosticsCreate(void)
{
    MdoSkillDiagnostics* pDiagnostics = (MdoSkillDiagnostics*)xrtCalloc(
        1u, sizeof(*pDiagnostics));
    if ( pDiagnostics != NULL ) xrtAtomic32Init(&pDiagnostics->Refs, 1u);
    return pDiagnostics;
}

MdoSkillDiagnostics* MdoSkillDiagnosticsRef(
    MdoSkillDiagnostics* pDiagnostics)
{
    uint32 Refs;
    if ( pDiagnostics == NULL ) return NULL;
    Refs = xrtAtomic32Load(&pDiagnostics->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 Expected = Refs;
        if ( Refs == 0u || Refs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&pDiagnostics->Refs, &Expected,
                Refs + 1u, XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) )
            return pDiagnostics;
        Refs = Expected;
    }
}

void MdoSkillDiagnosticsRelease(MdoSkillDiagnostics* pDiagnostics)
{
    uint32 Previous;
    size_t i;
    if ( pDiagnostics == NULL ) return;
    Previous = xrtAtomic32FetchSub(&pDiagnostics->Refs, 1u,
        XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    for ( i = 0u; i < pDiagnostics->Count; ++i ) {
        xrtFree(pDiagnostics->Entries[i].SkillId);
        xrtFree(pDiagnostics->Entries[i].SourcePath);
        xrtFree(pDiagnostics->Entries[i].Message);
    }
    xrtFree(pDiagnostics->Entries);
    xrtFree(pDiagnostics);
}

static bool MdoSkillsDiagnosticAdd(MdoSkillDiagnostics* pDiagnostics,
    MdoSkillDiagnosticStage Stage, cstr SkillId, cstr SourcePath, cstr Message)
{
    MdoSkillDiagnosticEntry* pEntry;
    if ( pDiagnostics == NULL ||
         !MdoSkillsGrow((void**)&pDiagnostics->Entries,
            &pDiagnostics->Capacity, pDiagnostics->Count + 1u,
            sizeof(*pDiagnostics->Entries), MDO_SKILL_DIAGNOSTIC_LIMIT) )
        return false;
    pEntry = &pDiagnostics->Entries[pDiagnostics->Count];
    memset(pEntry, 0, sizeof(*pEntry));
    if ( SkillId != NULL ) pEntry->SkillId = xrtStrDup(SkillId);
    if ( SourcePath != NULL ) pEntry->SourcePath = xrtStrDup(SourcePath);
    pEntry->Message = xrtStrDup(Message != NULL ? Message :
        "Skill validation failed");
    if ( (SkillId != NULL && pEntry->SkillId == NULL) ||
         (SourcePath != NULL && pEntry->SourcePath == NULL) ||
         pEntry->Message == NULL ) {
        xrtFree(pEntry->SkillId);
        xrtFree(pEntry->SourcePath);
        xrtFree(pEntry->Message);
        memset(pEntry, 0, sizeof(*pEntry));
        return false;
    }
    pEntry->Stage = Stage;
    pDiagnostics->Count++;
    return true;
}

static void MdoSkillsSourceUnit(MdoSkillSource* pSource)
{
    if ( pSource == NULL ) return;
    xrtFree(pSource->Id);
    xrtFree(pSource->VirtualDirectory);
    xrtFree(pSource->RelativeDirectory);
    xrtFree(pSource->NativeRoot);xrtFree(pSource->DirectoryId);xrtFree(pSource->EntryFile);
    memset(pSource, 0, sizeof(*pSource));
}

static void MdoSkillsSourcesUnit(MdoSkillSource* pSources, size_t Count)
{
    size_t i;
    for ( i = 0u; i < Count; ++i ) MdoSkillsSourceUnit(&pSources[i]);
    xrtFree(pSources);
}

static int MdoSkillsSourceCompare(const void* Left, const void* Right)
{
    return strcmp(((const MdoSkillSource*)Left)->Id,
        ((const MdoSkillSource*)Right)->Id);
}

static bool MdoSkillsJoin(char** pOutput, cstr Left, cstr Right)
{
    size_t A = strlen(Left);
    size_t B = strlen(Right);
    if ( A > SIZE_MAX - B - 2u ) return false;
    *pOutput = (char*)xrtMalloc(A + B + 2u);
    if ( *pOutput == NULL ) return false;
    snprintf(*pOutput, A + B + 2u, "%s/%s", Left, Right);
    return true;
}

static bool MdoSkillsDiscover(MdoSkillSource** Sources,size_t* Count,MdoSkillDiagnostics* Diagnostics)
{
    *Sources=NULL;*Count=0;size_t Capacity=0;char Error[512]={0};xvalue* Rows=MdoExtensionsList("skills",Error);bool Ok=Rows!=NULL;
    for(size_t I=0;Ok&&I<xrtValueCount(Rows);I++){
        const xvalue* Row=xrtValueArrayGet(Rows,I);bool Valid=false,Enabled=false;
        xrtValueGetBool(xrtValueObjectGet(Row,XRT_STR_LITERAL("valid")),&Valid);xrtValueGetBool(xrtValueObjectGet(Row,XRT_STR_LITERAL("enabled")),&Enabled);
        cstr Id=MdoExtensionText(Row,"directory_id",96),Alias=MdoExtensionText(Row,"alias",64),Root=MdoExtensionText(Row,"root",MDO_EXTENSION_PATH_BYTES);
        if(!Valid){MdoSkillsDiagnosticAdd(Diagnostics,MDO_SKILL_DIAGNOSTIC_DISCOVERY,Id,Root,MdoExtensionText(Row,"error",511));continue;}
        if(!Enabled)continue;
        xvalue* Unique=MdoExtensionsFindAlias("skills",Alias,Error);bool Callable=Unique&&MdoSkillsIdValid(Alias);xrtValueRelease(Unique);
        if(!Callable){MdoSkillsDiagnosticAdd(Diagnostics,MDO_SKILL_DIAGNOSTIC_DISCOVERY,Alias,Root,"Skill alias is invalid or declared by multiple enabled directories");continue;}
        if(!MdoSkillsGrow((void**)Sources,&Capacity,*Count+1,sizeof(**Sources),MDO_SKILL_COUNT_LIMIT)){Ok=false;break;}
        MdoSkillSource* Source=&(*Sources)[*Count];memset(Source,0,sizeof(*Source));Source->External=true;
        cstr Origin=MdoExtensionText(Row,"source",16);Source->Scope=Origin&&!strcmp(Origin,"builtin")?"builtin":Origin&&!strcmp(Origin,"store")?"store":"user";
        Source->Id=xrtStrDup(Alias);Source->DirectoryId=xrtStrDup(Id);Source->EntryFile=xrtStrDup(MdoExtensionText(Row,"entry",MDO_EXTENSION_PATH_BYTES));
        Source->RelativeDirectory=xrtStrDup(Root);Source->VirtualDirectory=xrtFormat("/app/default-home/%s",Root);
        if(!Source->Id||!Source->DirectoryId||!Source->EntryFile||!Source->RelativeDirectory||!Source->VirtualDirectory){MdoSkillsSourceUnit(Source);Ok=false;break;}(*Count)++;
    }
    xrtValueRelease(Rows);if(!Ok){MdoSkillsSourcesUnit(*Sources,*Count);*Sources=NULL;*Count=0;return false;}
    if(*Count>1)qsort(*Sources,*Count,sizeof(**Sources),MdoSkillsSourceCompare);
    return true;
}

static xfile MdoSkillsOpen(const MdoSkillSource* pSource, cstr Path,
    char** pVirtualPath)
{
    char* Virtual = NULL;
    char* Relative = NULL;
    xfile File = NULL;
    xfileoptions Options;

    *pVirtualPath = NULL;
    if ( !MdoSkillsJoin(&Virtual, pSource->VirtualDirectory, Path) ||
         !MdoSkillsJoin(&Relative, pSource->RelativeDirectory, Path) )
        goto done;
    if (pSource->NativeRoot) {
        xroot Root=xrtRootOpen(pSource->NativeRoot);
        xrtFileOptionsInit(&Options);Options.Flags=XFILE_READ|XFILE_NOFOLLOW;
        if(Root){File=xrtRootFileOpen(Root,Relative,&Options);xrtRootClose(Root);}
    } else if ( pSource->External ) {
        File = MdoHomeOpenRead(Relative);
    } else {
        xrtFileOptionsInit(&Options);
        Options.Flags = XFILE_READ;
        File = xrtVfsOpen(MdoHomeApplicationVfs(), Virtual, &Options);
    }
    *pVirtualPath = Virtual;
    Virtual = NULL;
done:
    xrtFree(Virtual);
    xrtFree(Relative);
    return File;
}

static xfile MdoSkillsOpenEntry(const MdoSkillEntry* pEntry, cstr Path,
    char** pVirtualPath)
{
    MdoSkillSource Source;
    memset(&Source, 0, sizeof(Source));
    Source.External = pEntry->External;
    Source.NativeRoot = pEntry->NativeRoot;
    Source.Id = pEntry->Id;Source.DirectoryId=pEntry->DirectoryId;Source.EntryFile=pEntry->EntryFile;
    Source.VirtualDirectory = pEntry->VirtualDirectory;
    Source.RelativeDirectory = pEntry->RelativeDirectory;
    return MdoSkillsOpen(&Source, Path, pVirtualPath);
}
static bool MdoSkillsInstalledAvailable(const MdoSkillEntry* Entry)
{
    if(!Entry->DirectoryId)return true;
    char Error[512]={0}
    ;
    xvalue* Row=MdoExtensionsRead("skills",Entry->DirectoryId,Error);
    bool Enabled=false;
    xrtValueGetBool(xrtValueObjectGet(Row,XRT_STR_LITERAL("enabled")),&Enabled);
    bool Ok=Row&&Enabled&&MdoExtensionsVerify("skills",Entry->DirectoryId,NULL,Error);xrtValueRelease(Row);
    if(!Ok)MdoSkillsSetError(Error[0]?Error:"Skill directory is disabled or unavailable");
    return Ok;
}

static bool MdoSkillsSameFile(const xfileinfo* pExpected,
    const xfileinfo* pActual)
{
    uint32 Common;
    if ( pExpected->Type != XFILE_TYPE_FILE ||
         pActual->Type != XFILE_TYPE_FILE ||
         (pExpected->Available & XFILE_INFO_SIZE) == 0u ||
         (pActual->Available & XFILE_INFO_SIZE) == 0u ||
         pExpected->Size != pActual->Size ) return false;
    Common = pExpected->Available & pActual->Available;
    if ( (Common & XFILE_INFO_IDENTITY) != 0u &&
         (pExpected->Device != pActual->Device ||
          pExpected->Identity != pActual->Identity) ) return false;
    if ( (Common & XFILE_INFO_CHANGE_TIME) != 0u &&
         pExpected->Changed != pActual->Changed ) return false;
    if ( (Common & XFILE_INFO_MODIFY_TIME) != 0u &&
         pExpected->Modified != pActual->Modified ) return false;
    return true;
}

static bool MdoSkillsResourceAdd(MdoSkillEntry* pEntry,
    MdoSkillResourceKind Kind, char* Path)
{
    size_t i;
    if (!xworkSkillResourcePathValid(Path) || strlen(Path)>MDO_SKILL_PATH_LIMIT ||
        !MdoExtensionRelativePath(Path)) return false;
    for ( i = 0u; i < pEntry->ResourceCount; ++i ) {
        if ( strcmp(pEntry->Resources[i].Path, Path) == 0 ) return false;
    }
    if ( !MdoSkillsGrow((void**)&pEntry->Resources,
            &pEntry->ResourceCapacity, pEntry->ResourceCount + 1u,
            sizeof(*pEntry->Resources), MDO_SKILL_RESOURCE_COUNT_LIMIT) )
        return false;
    memset(&pEntry->Resources[pEntry->ResourceCount], 0,
        sizeof(*pEntry->Resources));
    pEntry->Resources[pEntry->ResourceCount].Kind = Kind;
    pEntry->Resources[pEntry->ResourceCount].Path = Path;
    pEntry->ResourceCount++;
    return true;
}

static bool MdoSkillsReadFrontmatter(xfile File, size_t FileBytes,
    bytes* Header, size_t* HeaderBytes, char* Error, size_t Capacity)
{
    size_t Limit = FileBytes < XWORK_SKILL_HEADER_LIMIT ? FileBytes : XWORK_SKILL_HEADER_LIMIT;
    size_t Used = 0u, Allocated = 0u;
    *Header = NULL;
    *HeaderBytes = 0;
    while (Used < Limit) {
        size_t Page = Used ? Used : 512u;
        size_t Read = 0;
        if (Page > Limit - Used) Page = Limit - Used;
        if (!MdoSkillsGrow((void**)Header, &Allocated, Used + Page, 1, Limit) ||
            !xrtReadAtFull(File, Used, *Header + Used, Page, &Read) || Read != Page) {
            MdoSkillsCopyError(Error, Capacity, "Skill front matter cannot be read");
            goto failed;
        }
        Used += Read;
        *HeaderBytes = xworkSkillHeaderBytes((const char*)*Header, Used, Used == FileBytes);
        if (*HeaderBytes) return true;
    }
    MdoSkillsCopyError(Error, Capacity, "Invalid Skill header or missing closing delimiter within 64 KiB");
failed:
    xrtFree(*Header);
    *Header = NULL;
    return false;
}

static bool MdoSkillsBindHeader(MdoSkillEntry* Entry, const char* Text, size_t Bytes,
    char* Error, size_t Capacity)
{
    xwork_error Failure = {0};
    Entry->Header = xworkSkillParse(Text, Bytes, &Failure);
    if (!Entry->Header || !xworkSkillInfo(Entry->Header, &Entry->Info)) {
        MdoSkillsCopyError(Error, Capacity, Failure.sMessage);
        return false;
    }
    /* Only the host knows which installed tools the external names refer to. */
    const xwork_skill_info* Info = &Entry->Info;
    if (Info->Tools.Count) {
        Entry->Tools = xrtCalloc(Info->Tools.Count, sizeof(*Entry->Tools));
        if (!Entry->Tools) return false;
    }
    for (size_t i = 0; i < Info->Tools.Count; ++i) {
        Entry->Tools[i] = MdoBuiltinToolCanonicalId(Info->Tools.Items[i]);
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(Entry->Tools[i], Entry->Tools[j])) {
                MdoSkillsCopyError(Error, Capacity, "Duplicate Skill tool resolution");
                return false;
            }
        }
    }
    const xwork_skill_strings Lists[] = {Info->Scripts, Info->Templates, Info->Assets};
    const MdoSkillResourceKind Kinds[] = {
        MDO_SKILL_RESOURCE_SCRIPT, MDO_SKILL_RESOURCE_TEMPLATE, MDO_SKILL_RESOURCE_ASSET
    };
    for (size_t j = 0; j < sizeof(Lists)/sizeof(Lists[0]); ++j) {
        for (size_t i = 0; i < Lists[j].Count; ++i) {
            char* Copy = xrtStrDup(Lists[j].Items[i]);
            if (!Copy || !MdoSkillsResourceAdd(Entry, Kinds[j], Copy)) {
                xrtFree(Copy);
                MdoSkillsCopyError(Error, Capacity, "Skill resource is unavailable in this installation");
                return false;
            }
        }
    }
    return true;
}

bool MdoSkillValidateText(cstr Text, char* Error, size_t Capacity)
{
    MdoSkillEntry Entry = {0};
    bool Ok = MdoSkillsBindHeader(&Entry, Text, Text ? strlen(Text) : 0, Error, Capacity);
    MdoSkillsEntryUnit(&Entry);
    return Ok;
}

static bool MdoSkillsHash(const void* Data, size_t Size, char Output[65])
{
    static const char Hex[] = "0123456789abcdef";
    unsigned char Digest[32];
    size_t i;
    if ( !xrtSha256(Data, Size, Digest) ) return false;
    for ( i = 0u; i < sizeof(Digest); ++i ) {
        Output[i * 2u] = Hex[Digest[i] >> 4u];
        Output[i * 2u + 1u] = Hex[Digest[i] & 0x0fu];
    }
    Output[64] = '\0';
    return true;
}

/* Standard Skills need no resource manifest. Discover names and stat only;
 * contents remain lazy and links are never followed. Legacy manifests stay exact. */
static bool MdoSkillsScanResources(const MdoSkillSource* Source,
    MdoSkillEntry* Entry, cstr Prefix, unsigned Depth)
{
    if(Source->DirectoryId){
        char Error[512]={0};xvalue* Files=MdoExtensionsFiles("skills",Source->DirectoryId,NULL,Error);bool Ok=Files!=NULL;
        for(size_t I=0;Ok&&I<xrtValueCount(Files);I++){
            const xvalue* File=xrtValueArrayGet(Files,I);cstr Path=MdoExtensionText(File,"path",MDO_EXTENSION_PATH_BYTES);bool Directory=false;uint64 Size=0;
            xrtValueGetBool(xrtValueObjectGet(File,XRT_STR_LITERAL("directory")),&Directory);xrtValueGetUInt(xrtValueObjectGet(File,XRT_STR_LITERAL("bytes")),&Size);
            if(Directory||!Path||!strcmp(Path,Source->EntryFile)||!strcmp(Path,"extension.json")||Size>MDO_SKILL_RESOURCE_LIMIT)continue;
            MdoSkillResourceKind Kind=!strncmp(Path,"scripts/",8)?MDO_SKILL_RESOURCE_SCRIPT:!strncmp(Path,"templates/",10)?MDO_SKILL_RESOURCE_TEMPLATE:!strncmp(Path,"assets/",7)?MDO_SKILL_RESOURCE_ASSET:MDO_SKILL_RESOURCE_REFERENCE;
            char* Copy=xrtStrDup(Path);Ok=Copy&&MdoSkillsResourceAdd(Entry,Kind,Copy);if(!Ok)xrtFree(Copy);
        }xrtValueRelease(Files);return Ok;
    }
    char Directory[MDO_SKILL_PATH_LIMIT + 128u];
    xdir Dir;
    xdirentry Item;
    xdirnext Next;
    bool Ok = true;
    if (Depth > 8u) return false;
    snprintf(Directory, sizeof(Directory), "%s%s%s", Source->External ?
        Source->RelativeDirectory : Source->VirtualDirectory,
        Prefix[0] ? "/" : "", Prefix);
    if(Source->NativeRoot) {
        xroot Root=xrtRootOpen(Source->NativeRoot);
        Dir=Root?xrtRootDirOpen(Root,Directory,XDIR_STAT):NULL;
        if(Root)xrtRootClose(Root);
    } else {
        char Virtual[MDO_SKILL_PATH_LIMIT+180];snprintf(Virtual,sizeof(Virtual),"/app/default-home/%s",Directory);
        xvalue* Owner=Source->External?MdoApplicationPluginFileOwner(Virtual):NULL;
        Dir=Source->External&&!Owner?MdoHomeOpenDirectory(Directory,XDIR_STAT):xrtVfsDirOpen(MdoHomeApplicationVfs(),Owner?Virtual:Directory,XDIR_STAT);xrtValueRelease(Owner);
    }
    if (Dir == NULL) return false;
    while ((Next = xrtDirNext(Dir, &Item)) == XDIR_NEXT_ITEM) {
        char Path[MDO_SKILL_PATH_LIMIT + 1u];
        int Length;
        MdoSkillResourceKind Kind;
        char* Owned;
        if (!(Item.Flags & XDIR_ENTRY_UTF8) || Item.Name.Size == 0u ||
            Item.Name.Data[0] == '.') continue;
        Length = snprintf(Path, sizeof(Path), "%s%s%.*s", Prefix,
            Prefix[0] ? "/" : "", (int)Item.Name.Size, Item.Name.Data);
        if (Length < 0 || (size_t)Length >= sizeof(Path)) { Ok = false; break; }
        if (Item.Info.Type == XFILE_TYPE_DIRECTORY) {
            if (!MdoSkillsScanResources(Source, Entry, Path, Depth + 1u)) { Ok = false; break; }
        } else if (Item.Info.Type == XFILE_TYPE_FILE && strcmp(Path, "SKILL.md") != 0) {
            Kind = strncmp(Path, "scripts/", 8u) == 0 ? MDO_SKILL_RESOURCE_SCRIPT :
                strncmp(Path, "templates/", 10u) == 0 ? MDO_SKILL_RESOURCE_TEMPLATE :
                strncmp(Path, "assets/", 7u) == 0 ? MDO_SKILL_RESOURCE_ASSET : MDO_SKILL_RESOURCE_REFERENCE;
            Owned = xrtStrDup(Path);
            if (Owned == NULL || !MdoSkillsResourceAdd(Entry, Kind, Owned)) {
                xrtFree(Owned); Ok = false; break;
            }
        }
    }
    if (Next == XDIR_NEXT_ERROR) Ok = false;
    if (!xrtDirClose(Dir)) Ok = false;
    return Ok;
}

static MdoSkillLoadStatus MdoSkillsOpenResources(
    const MdoSkillSource* pSource, MdoSkillEntry* pEntry,
    MdoSkillDiagnostics* pDiagnostics)
{
    size_t i;
    for ( i = 0u; i < pEntry->ResourceCount; ++i ) {
        MdoSkillResource* pResource = &pEntry->Resources[i];
        char* Virtual = NULL;
        xfile File = MdoSkillsOpen(pSource, pResource->Path, &Virtual);
        bool Valid = File != NULL && xrtFileStat(File, &pResource->Info) &&
            pResource->Info.Type == XFILE_TYPE_FILE &&
            (pResource->Info.Available & XFILE_INFO_SIZE) != 0u &&
            pResource->Info.Size <= MDO_SKILL_RESOURCE_LIMIT &&
            pResource->Info.Size <= SIZE_MAX;
        if ( Valid && !xrtClose(File) ) Valid = false;
        else if ( !Valid && File != NULL ) (void)xrtClose(File);
        if ( !Valid ) {
            const xerror* pError = xrtGetError();
            cstr Message = pError != NULL ? xrtErrorMessage(pError) :
                "declared Skill resource is missing or exceeds 8 MiB";
            bool Fatal = MdoSkillsMemoryError();
            if ( !MdoSkillsDiagnosticAdd(pDiagnostics,
                    MDO_SKILL_DIAGNOSTIC_RESOURCE, pEntry->Id,
                    Virtual != NULL ? Virtual : pEntry->SourcePath,
                    Message) ) Fatal = true;
            xrtFree(Virtual);
            return Fatal ? MDO_SKILL_LOAD_FATAL : MDO_SKILL_LOAD_INVALID;
        }
        pResource->Bytes = (size_t)pResource->Info.Size;
        xrtFree(Virtual);
    }
    return MDO_SKILL_LOAD_OK;
}

static MdoSkillLoadStatus MdoSkillsLoad(const MdoSkillSource* pSource,
    MdoSkillEntry* pEntry, MdoSkillDiagnostics* pDiagnostics)
{
    bytes pHeader = NULL;
    size_t HeaderBytes = 0u;
    xfile Document = NULL;
    size_t FileSize = 0u;
    char Error[MDO_SKILL_ERROR_LIMIT];
    MdoSkillLoadStatus Status;

    memset(pEntry, 0, sizeof(*pEntry));
    memset(Error, 0, sizeof(Error));
    pEntry->External = pSource->External;
    pEntry->Visible=true;
    pEntry->Scope=pSource->Scope?pSource->Scope:(pSource->External?"user":"builtin");
    pEntry->NativeRoot=pSource->NativeRoot?xrtStrDup(pSource->NativeRoot):NULL;
    pEntry->Id = xrtStrDup(pSource->Id);
    pEntry->DirectoryId=pSource->DirectoryId?xrtStrDup(pSource->DirectoryId):NULL;
    pEntry->EntryFile=xrtStrDup(pSource->EntryFile?pSource->EntryFile:"SKILL.md");
    if(pSource->DirectoryId){pEntry->DirectoryLease=MdoExtensionsAcquire("skills",pSource->DirectoryId,Error);
        if(!pEntry->DirectoryId||!pEntry->DirectoryLease){MdoSkillsDiagnosticAdd(pDiagnostics,MDO_SKILL_DIAGNOSTIC_OPEN,pSource->Id,pSource->RelativeDirectory,Error);return MDO_SKILL_LOAD_INVALID;}}
    pEntry->VirtualDirectory = xrtStrDup(pSource->VirtualDirectory);
    pEntry->RelativeDirectory = xrtStrDup(pSource->RelativeDirectory);
    Document = MdoSkillsOpen(pSource, pEntry->EntryFile, &pEntry->SourcePath);
    if ( pEntry->Id == NULL || pEntry->VirtualDirectory == NULL ||
         pEntry->RelativeDirectory == NULL || !pEntry->EntryFile || (pSource->NativeRoot && !pEntry->NativeRoot) ) {
        if ( Document != NULL ) (void)xrtClose(Document);
        return MDO_SKILL_LOAD_FATAL;
    }
    if ( Document == NULL || !xrtFileStat(Document, &pEntry->DocumentInfo) ||
         pEntry->DocumentInfo.Type != XFILE_TYPE_FILE ||
         (pEntry->DocumentInfo.Available & XFILE_INFO_SIZE) == 0u ||
         pEntry->DocumentInfo.Size > MDO_SKILL_DOCUMENT_LIMIT ||
         pEntry->DocumentInfo.Size > SIZE_MAX ) {
        const xerror* pError = xrtGetError();
        bool Fatal = MdoSkillsMemoryError();
        if ( !MdoSkillsDiagnosticAdd(pDiagnostics,
                MDO_SKILL_DIAGNOSTIC_OPEN, pEntry->Id,
                pEntry->SourcePath != NULL ? pEntry->SourcePath :
                pSource->VirtualDirectory,
                pError != NULL ? xrtErrorMessage(pError) :
                "SKILL.md is missing or exceeds 128 KiB") ) Fatal = true;
        if ( Document != NULL ) (void)xrtClose(Document);
        return Fatal ? MDO_SKILL_LOAD_FATAL : MDO_SKILL_LOAD_INVALID;
    }
    FileSize = (size_t)pEntry->DocumentInfo.Size;
    if (!MdoSkillsReadFrontmatter(Document, FileSize, &pHeader, &HeaderBytes, Error, sizeof(Error)) ||
        !MdoSkillsBindHeader(pEntry, (const char*)pHeader, HeaderBytes, Error, sizeof(Error))) {
        bool Fatal = MdoSkillsMemoryError();
        if ( !MdoSkillsDiagnosticAdd(pDiagnostics,
                MDO_SKILL_DIAGNOSTIC_FRONTMATTER, pEntry->Id,
                pEntry->SourcePath, Error[0] != '\0' ? Error :
                "Skill front matter could not be parsed") ) Fatal = true;
        xrtFree(pHeader);
        (void)xrtClose(Document);
        return Fatal ? MDO_SKILL_LOAD_FATAL : MDO_SKILL_LOAD_INVALID;
    }
    xrtFree(pHeader);
    if ( !xrtClose(Document) ) {
        bool Fatal = MdoSkillsMemoryError();
        if ( !MdoSkillsDiagnosticAdd(pDiagnostics,
                MDO_SKILL_DIAGNOSTIC_OPEN, pEntry->Id,
                pEntry->SourcePath, "SKILL.md could not be closed") )
            Fatal = true;
        return Fatal ? MDO_SKILL_LOAD_FATAL : MDO_SKILL_LOAD_INVALID;
    }
    pEntry->BodyOffset = HeaderBytes;
    pEntry->BodyBytes = FileSize - HeaderBytes;
    pEntry->EstimatedTokens = (pEntry->BodyBytes + 3u) / 4u;
    if (pEntry->Info.AutoResources && !MdoSkillsScanResources(pSource, pEntry, "", 0u)) {
        (void)MdoSkillsDiagnosticAdd(pDiagnostics, MDO_SKILL_DIAGNOSTIC_RESOURCE,
            pEntry->Id, pEntry->SourcePath, "Skill resources exceed safe path, depth or count limits");
        return MDO_SKILL_LOAD_INVALID;
    }
    Status = MdoSkillsOpenResources(pSource, pEntry, pDiagnostics);
    return Status;
}

static MdoSkillCatalog* MdoSkillsBuildCandidate(uint64 Generation,
    MdoSkillDiagnostics* pDiagnostics)
{
    MdoSkillSource* pSources = NULL;
    size_t SourceCount = 0u;
    size_t i;
    MdoSkillCatalog* pCatalog = NULL;

    if ( !MdoSkillsDiscover(&pSources, &SourceCount, pDiagnostics) )
        return NULL;
    pCatalog = MdoSkillsCatalogCreate(Generation);
    if ( pCatalog == NULL ) goto fatal;
    for ( i = 0u; i < SourceCount; ++i ) {
        MdoSkillEntry Entry;
        MdoSkillLoadStatus Status = MdoSkillsLoad(&pSources[i], &Entry,
            pDiagnostics);
        if ( Status == MDO_SKILL_LOAD_FATAL ) {
            MdoSkillsEntryUnit(&Entry);
            goto fatal;
        }
        if ( Status == MDO_SKILL_LOAD_INVALID ) {
            MdoSkillsEntryUnit(&Entry);
            xrtClearError();
            continue;
        }
        if ( !MdoSkillsGrow((void**)&pCatalog->Entries,
                &pCatalog->Capacity, pCatalog->Count + 1u,
                sizeof(*pCatalog->Entries), MDO_SKILL_COUNT_LIMIT) ) {
            MdoSkillsEntryUnit(&Entry);
            goto fatal;
        }
        pCatalog->Entries[pCatalog->Count++] = Entry;
    }
    MdoSkillsSourcesUnit(pSources, SourceCount);
    return pCatalog;

fatal:
    (void)MdoSkillsDiagnosticAdd(pDiagnostics,
        MDO_SKILL_DIAGNOSTIC_PUBLISH, NULL, NULL,
        "Skill catalog candidate exceeded a memory or capacity limit");
    MdoSkillsSourcesUnit(pSources, SourceCount);
    MdoSkillCatalogRelease(pCatalog);
    return NULL;
}

bool MdoSkillManagerReload(void)
{
    MdoSkillDiagnostics* pDiagnostics = MdoSkillsDiagnosticsCreate();
    MdoSkillDiagnostics* pOldDiagnostics = NULL;
    MdoSkillCatalog* pCandidate = NULL;
    MdoSkillCatalog* pOldCatalog = NULL;
    char Error[MDO_SKILL_ERROR_LIMIT];
    bool Ok = false;

    memset(Error, 0, sizeof(Error));
    if ( pDiagnostics == NULL ) {
        MdoSkillsSetError("failed to allocate Skill diagnostics");
        return false;
    }
    if ( g_MdoSkills.Lock == NULL || !xrtMutexLock(g_MdoSkills.Lock) ) {
        MdoSkillDiagnosticsRelease(pDiagnostics);
        MdoSkillsSetError("Skill manager is unavailable");
        return false;
    }
    if ( !g_MdoSkills.Initialized ) {
        (void)xrtMutexUnlock(g_MdoSkills.Lock);
        MdoSkillDiagnosticsRelease(pDiagnostics);
        MdoSkillsSetError("Skill manager is not initialized");
        return false;
    }
    pCandidate = MdoSkillsBuildCandidate(g_MdoSkills.NextGeneration,
        pDiagnostics);
    if ( pCandidate != NULL ) {
        pOldCatalog = g_MdoSkills.Catalog;
        pOldDiagnostics = g_MdoSkills.Diagnostics;
        g_MdoSkills.Catalog = pCandidate;
        g_MdoSkills.Diagnostics = pDiagnostics;
        g_MdoSkills.NextGeneration++;
        pCandidate = NULL;
        pDiagnostics = NULL;
        Ok = true;
    } else {
        if ( pDiagnostics->Count == 0u )
            (void)MdoSkillsDiagnosticAdd(pDiagnostics,
                MDO_SKILL_DIAGNOSTIC_PUBLISH, NULL, NULL,
                "Skill reload failed without a detailed diagnostic");
        if ( pDiagnostics->Count != 0u )
            MdoSkillsCopyError(Error, sizeof(Error),
                pDiagnostics->Entries[0].Message);
        pOldDiagnostics = g_MdoSkills.Diagnostics;
        g_MdoSkills.Diagnostics = pDiagnostics;
        pDiagnostics = NULL;
    }
    (void)xrtMutexUnlock(g_MdoSkills.Lock);
    MdoSkillCatalogRelease(pCandidate);
    MdoSkillCatalogRelease(pOldCatalog);
    MdoSkillDiagnosticsRelease(pOldDiagnostics);
    MdoSkillDiagnosticsRelease(pDiagnostics);
    if ( !Ok ) MdoSkillsSetError(Error[0] != '\0' ? Error :
        "Skill reload failed");
    return Ok;
}

bool MdoSkillManagerInit(void)
{
    if ( g_MdoSkills.Initialized ) return true;
    memset(&g_MdoSkills, 0, sizeof(g_MdoSkills));
    g_MdoSkills.Lock = xrtMutexCreate();
    g_MdoSkills.Diagnostics = MdoSkillsDiagnosticsCreate();
    g_MdoSkills.NextGeneration = 1u;
    if ( g_MdoSkills.Lock == NULL || g_MdoSkills.Diagnostics == NULL ) {
        MdoSkillManagerUnit();
        MdoSkillsSetError("failed to allocate Skill manager state");
        return false;
    }
    g_MdoSkills.Initialized = true;
    if ( !MdoSkillManagerReload() ) {
        MdoSkillManagerUnit();
        return false;
    }
    return true;
}

void MdoSkillManagerUnit(void)
{
    xmutex* pLock = g_MdoSkills.Lock;
    MdoSkillCatalog* pCatalog;
    MdoSkillDiagnostics* pDiagnostics;
    if ( pLock != NULL ) (void)xrtMutexLock(pLock);
    pCatalog = g_MdoSkills.Catalog;
    pDiagnostics = g_MdoSkills.Diagnostics;
    g_MdoSkills.Catalog = NULL;
    g_MdoSkills.Diagnostics = NULL;
    g_MdoSkills.Initialized = false;
    if ( pLock != NULL ) (void)xrtMutexUnlock(pLock);
    MdoSkillCatalogRelease(pCatalog);
    MdoSkillDiagnosticsRelease(pDiagnostics);
    if ( pLock != NULL ) (void)xrtMutexDestroy(pLock);
    memset(&g_MdoSkills, 0, sizeof(g_MdoSkills));
}

uint64 MdoSkillManagerGeneration(void)
{
    uint64 Generation = 0u;
    if ( g_MdoSkills.Lock != NULL && xrtMutexLock(g_MdoSkills.Lock) ) {
        if ( g_MdoSkills.Catalog != NULL )
            Generation = g_MdoSkills.Catalog->Generation;
        (void)xrtMutexUnlock(g_MdoSkills.Lock);
    }
    return Generation;
}

MdoSkillCatalog* MdoSkillCatalogSnapshot(void)
{
    MdoSkillCatalog* pCatalog = NULL;
    if ( g_MdoSkills.Lock != NULL && xrtMutexLock(g_MdoSkills.Lock) ) {
        pCatalog = MdoSkillCatalogRef(g_MdoSkills.Catalog);
        (void)xrtMutexUnlock(g_MdoSkills.Lock);
    }
    return pCatalog;
}

MdoSkillDiagnostics* MdoSkillDiagnosticsSnapshot(void)
{
    MdoSkillDiagnostics* pDiagnostics = NULL;
    if ( g_MdoSkills.Lock != NULL && xrtMutexLock(g_MdoSkills.Lock) ) {
        pDiagnostics = MdoSkillDiagnosticsRef(g_MdoSkills.Diagnostics);
        (void)xrtMutexUnlock(g_MdoSkills.Lock);
    }
    return pDiagnostics;
}

static const MdoSkillEntry* MdoSkillsFind(const MdoSkillCatalog* pCatalog,
    cstr Id)
{
    size_t Low = 0u;
    size_t High = pCatalog != NULL ? pCatalog->Count : 0u;
    if ( Id == NULL ) return NULL;
    while ( Low < High ) {
        size_t Middle = Low + (High - Low) / 2u;
        int Compare = strcmp(pCatalog->Entries[Middle].Id, Id);
        if ( Compare == 0 ) return &pCatalog->Entries[Middle];
        if ( Compare < 0 ) Low = Middle + 1u;
        else High = Middle;
    }
    return NULL;
}

static void MdoSkillsInfo(const MdoSkillCatalog* pCatalog,
    const MdoSkillEntry* pEntry, MdoSkillInfo* pInfo)
{
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Generation = pCatalog->Generation;
    pInfo->External = pEntry->External;
    pInfo->Trust = pEntry->External ?
        MDO_SKILL_TRUST_EXTERNAL_REFERENCE : MDO_SKILL_TRUST_BUILTIN;
    pInfo->Id = pEntry->Id;
    pInfo->Name = pEntry->Info.Name;
    pInfo->Description = pEntry->Info.Description;
    pInfo->Version = pEntry->Info.Version;
    pInfo->License = pEntry->Info.License;
    pInfo->Compatibility = pEntry->Info.Compatibility;
    pInfo->SourcePath = pEntry->SourcePath;
    pInfo->MetadataHash = pEntry->Info.Digest;
    pInfo->BodyBytes = pEntry->BodyBytes;
    pInfo->EstimatedTokens = pEntry->EstimatedTokens;
    pInfo->RequiredTools = pEntry->Tools;
    pInfo->RequiredToolCount = pEntry->Info.Tools.Count;
    pInfo->RequiredMcpServers = (const char* const*)pEntry->Info.Mcp.Items;
    pInfo->RequiredMcpServerCount = pEntry->Info.Mcp.Count;
    pInfo->RequiredPermissions =
        (const char* const*)pEntry->Info.Permissions.Items;
    pInfo->RequiredPermissionCount = pEntry->Info.Permissions.Count;
    pInfo->ResourceCount = pEntry->ResourceCount;
    pInfo->AutoInvoke=pEntry->Info.AutoInvoke;pInfo->UserInvocable=pEntry->Info.UserInvocable;
    pInfo->ArgumentHint=pEntry->Info.ArgumentHint;
    pInfo->Visible=pEntry->Visible;pInfo->Scope=pEntry->Scope;
    pInfo->ArgumentNames=(const char* const*)pEntry->Info.Arguments.Items;
    pInfo->ArgumentCount=pEntry->Info.Arguments.Count;
    pInfo->DirectoryId=pEntry->DirectoryId;
}

size_t MdoSkillCatalogCount(const MdoSkillCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->Count : 0u;
}

uint64 MdoSkillCatalogGeneration(const MdoSkillCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->Generation : 0u;
}

bool MdoSkillCatalogAt(const MdoSkillCatalog* pCatalog, size_t iIndex,
    MdoSkillInfo* pInfo)
{
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pCatalog->Count )
        return false;
    MdoSkillsInfo(pCatalog, &pCatalog->Entries[iIndex], pInfo);
    return true;
}

bool MdoSkillCatalogFind(const MdoSkillCatalog* pCatalog, cstr Id,
    MdoSkillInfo* pInfo)
{
    const MdoSkillEntry* pEntry;
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) ) return false;
    pEntry = MdoSkillsFind(pCatalog, Id);
    if ( pEntry == NULL ) return false;
    MdoSkillsInfo(pCatalog, pEntry, pInfo);
    return true;
}

size_t MdoSkillCatalogResourceCount(const MdoSkillCatalog* pCatalog,
    cstr SkillId)
{
    const MdoSkillEntry* pEntry = MdoSkillsFind(pCatalog, SkillId);
    return pEntry != NULL ? pEntry->ResourceCount : 0u;
}

bool MdoSkillCatalogResourceAt(const MdoSkillCatalog* pCatalog,
    cstr SkillId, size_t iIndex, MdoSkillResourceInfo* pInfo)
{
    const MdoSkillEntry* pEntry;
    const MdoSkillResource* pResource;
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) ) return false;
    pEntry = MdoSkillsFind(pCatalog, SkillId);
    if ( pEntry == NULL || iIndex >= pEntry->ResourceCount ) return false;
    pResource = &pEntry->Resources[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Generation = pCatalog->Generation;
    pInfo->SkillId = pEntry->Id;
    pInfo->Kind = pResource->Kind;
    pInfo->Path = pResource->Path;
    pInfo->Bytes = pResource->Bytes;
    return true;
}

static bool MdoSkillsCacheBody(MdoSkillEntry* pEntry)
{
    xfile File = NULL;
    char* Virtual = NULL;
    xfileinfo Info;
    bytes pHeader = NULL;
    size_t HeaderBytes = 0u;
    size_t Read = 0u;
    char Hash[65];
    char Error[MDO_SKILL_ERROR_LIMIT];
    char* Body = NULL;
    bool Ok = false;

    if ( pEntry->CachedBody != NULL ) return true;
    memset(&Info, 0, sizeof(Info));
    memset(Error, 0, sizeof(Error));
    File = MdoSkillsOpenEntry(pEntry, pEntry->EntryFile, &Virtual);
    if ( File == NULL || !xrtFileStat(File, &Info) ||
         !MdoSkillsSameFile(&pEntry->DocumentInfo, &Info) ) {
        MdoSkillsSetError("Skill source changed; reload the Skill catalog");
        goto done;
    }
    if ( !MdoSkillsReadFrontmatter(File, (size_t)Info.Size, &pHeader,
            &HeaderBytes,
            Error, sizeof(Error)) ||
         !MdoSkillsHash(pHeader, HeaderBytes, Hash) ||
         strcmp(Hash, pEntry->Info.Digest) != 0 ||
         HeaderBytes != pEntry->BodyOffset ||
         (size_t)Info.Size - HeaderBytes != pEntry->BodyBytes ) {
        MdoSkillsSetError("Skill metadata changed; reload the Skill catalog");
        goto done;
    }
    Body = (char*)xrtMalloc(pEntry->BodyBytes + 1u);
    if ( Body == NULL ) goto done;
    if ( pEntry->BodyBytes != 0u &&
         (!xrtReadAtFull(File, pEntry->BodyOffset, Body,
            pEntry->BodyBytes, &Read) || Read != pEntry->BodyBytes) ) goto done;
    Body[pEntry->BodyBytes] = '\0';
    if ( MdoSkillsContainsByte(Body, pEntry->BodyBytes, '\0') ||
         !xrtUtf8Valid((xstrview){ Body, pEntry->BodyBytes }, NULL) ) {
        MdoSkillsSetError("Skill body is not valid UTF-8 text");
        goto done;
    }
    pEntry->CachedBody = Body;
    Body = NULL;
    Ok = true;
done:
    xrtFree(Body);
    xrtFree(pHeader);
    xrtFree(Virtual);
    if ( File != NULL ) (void)xrtClose(File);
    return Ok;
}

static bool MdoSkillsCacheResource(MdoSkillEntry* pEntry,
    MdoSkillResource* pResource)
{
    xfile File = NULL;
    char* Virtual = NULL;
    xfileinfo Info;
    bytes Data = NULL;
    size_t Read = 0u;
    bool Ok = false;

    if ( pResource->CachedData != NULL ) return true;
    memset(&Info, 0, sizeof(Info));
    File = MdoSkillsOpenEntry(pEntry, pResource->Path, &Virtual);
    if ( File == NULL || !xrtFileStat(File, &Info) ||
         !MdoSkillsSameFile(&pResource->Info, &Info) ) {
        MdoSkillsSetError("Skill resource changed; reload the Skill catalog");
        goto done;
    }
    Data = (bytes)xrtMalloc(pResource->Bytes + 1u);
    if ( Data == NULL ) goto done;
    if ( pResource->Bytes != 0u &&
         (!xrtReadAtFull(File, 0u, Data, pResource->Bytes, &Read) ||
          Read != pResource->Bytes) ) goto done;
    Data[pResource->Bytes] = 0u;
    if ( pResource->Kind != MDO_SKILL_RESOURCE_ASSET &&
         (MdoSkillsContainsByte(Data, pResource->Bytes, '\0') ||
          !xrtUtf8Valid((xstrview){ (const char*)Data,
            pResource->Bytes }, NULL)) ) {
        MdoSkillsSetError("Skill script or template is not valid UTF-8 text");
        goto done;
    }
    pResource->CachedData = Data;
    Data = NULL;
    Ok = true;
done:
    xrtFree(Data);
    xrtFree(Virtual);
    if ( File != NULL ) (void)xrtClose(File);
    return Ok;
}

bool MdoSkillCatalogLoadBody(const MdoSkillCatalog* pCatalog,
    cstr SkillId, MdoSkillContent* pContent)
{
    MdoSkillEntry* pEntry;
    char* Text;
    if ( pCatalog == NULL || pContent == NULL ||
         pContent->Size < sizeof(*pContent) ) return false;
    pEntry = (MdoSkillEntry*)MdoSkillsFind(pCatalog, SkillId);
    if ( pEntry == NULL || !MdoSkillsInstalledAvailable(pEntry) ) return false;
    if ( !xrtMutexLock(pCatalog->CacheLock) ) return false;
    if ( !MdoSkillsCacheBody(pEntry) ) {
        (void)xrtMutexUnlock(pCatalog->CacheLock);
        return false;
    }
    Text = xrtStrDupN(pEntry->CachedBody, pEntry->BodyBytes);
    (void)xrtMutexUnlock(pCatalog->CacheLock);
    if ( Text == NULL )
        return false;
    memset(pContent, 0, sizeof(*pContent));
    pContent->Size = sizeof(*pContent);
    pContent->Generation = pCatalog->Generation;
    pContent->External = pEntry->External;
    pContent->Trust = pEntry->External ?
        MDO_SKILL_TRUST_EXTERNAL_REFERENCE : MDO_SKILL_TRUST_BUILTIN;
    char Why[512]={0};char* Rendered=MdoExtensionSettingsText(pEntry->RelativeDirectory,pEntry->EntryFile,Text,Why);xrtFree(Text);
    if(!Rendered)return false;
    pContent->Text = Rendered;
    pContent->Bytes = strlen(Rendered);
    pContent->EstimatedTokens = (pContent->Bytes+3u)/4u;
    return true;
}

void MdoSkillContentUnit(MdoSkillContent* pContent)
{
    if ( pContent == NULL ) return;
    xrtFree(pContent->Text);
    memset(pContent, 0, sizeof(*pContent));
}

bool MdoSkillCatalogLoadResource(const MdoSkillCatalog* pCatalog,
    cstr SkillId, cstr Path, size_t Limit,
    MdoSkillResourceContent* pContent)
{
    MdoSkillEntry* pEntry;
    MdoSkillResource* pResource = NULL;
    bytes Data;
    size_t i;
    if ( pCatalog == NULL || pContent == NULL ||
         pContent->Size < sizeof(*pContent) || Path == NULL || Limit == 0u )
        return false;
    pEntry = (MdoSkillEntry*)MdoSkillsFind(pCatalog, SkillId);
    if ( pEntry == NULL || !MdoSkillsInstalledAvailable(pEntry) ) return false;
    for ( i = 0u; i < pEntry->ResourceCount; ++i ) {
        if ( strcmp(pEntry->Resources[i].Path, Path) == 0 ) {
            pResource = &pEntry->Resources[i];
            break;
        }
    }
    if ( pResource == NULL || pResource->Bytes > Limit ) {
        MdoSkillsSetError(pResource == NULL ?
            "Skill resource is not declared in front matter" :
            "Skill resource exceeds the caller's byte limit");
        return false;
    }
    if ( !xrtMutexLock(pCatalog->CacheLock) ) return false;
    if ( !MdoSkillsCacheResource(pEntry, pResource) ) {
        (void)xrtMutexUnlock(pCatalog->CacheLock);
        return false;
    }
    Data = (bytes)xrtMalloc(pResource->Bytes + 1u);
    if ( Data != NULL )
        memcpy(Data, pResource->CachedData, pResource->Bytes + 1u);
    (void)xrtMutexUnlock(pCatalog->CacheLock);
    if ( Data == NULL ) return false;
    memset(pContent, 0, sizeof(*pContent));
    pContent->Size = sizeof(*pContent);
    pContent->Generation = pCatalog->Generation;
    pContent->External = pEntry->External;
    pContent->Trust = pEntry->External ?
        MDO_SKILL_TRUST_EXTERNAL_REFERENCE : MDO_SKILL_TRUST_BUILTIN;
    pContent->Kind = pResource->Kind;
    pContent->Data = Data;
    pContent->Bytes = pResource->Bytes;
    return true;
}

void MdoSkillResourceContentUnit(MdoSkillResourceContent* pContent)
{
    if ( pContent == NULL ) return;
    xrtFree(pContent->Data);
    memset(pContent, 0, sizeof(*pContent));
}

size_t MdoSkillDiagnosticsCount(const MdoSkillDiagnostics* pDiagnostics)
{
    return pDiagnostics != NULL ? pDiagnostics->Count : 0u;
}

bool MdoSkillDiagnosticsAt(const MdoSkillDiagnostics* pDiagnostics,
    size_t iIndex, MdoSkillDiagnosticInfo* pInfo)
{
    const MdoSkillDiagnosticEntry* pEntry;
    if ( pDiagnostics == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pDiagnostics->Count )
        return false;
    pEntry = &pDiagnostics->Entries[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Stage = pEntry->Stage;
    pInfo->SkillId = pEntry->SkillId;
    pInfo->SourcePath = pEntry->SourcePath;
    pInfo->Message = pEntry->Message;
    return true;
}

#include "resources.inc.c"

#include "scope.inc.c"
#include "validation.inc.c"

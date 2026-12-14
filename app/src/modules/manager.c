#include "../../include/mdo/time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libtcc.h>

#include "../../include/mdo/home.h"
#include "../../include/mdo/extensions.h"
#include "../../include/mdo/extension_manifest.h"
#include "../../include/mdo/prompt_contribution.h"
#include "../../include/mdo/modules.h"
#include "../../include/mdo/application.h"
#include "../application/internal.h"
#include "../../generated/application-sdk-fingerprint.inc.h"
static const mdo_application_v1* g_MdoModuleApplication;
void MdoModuleManagerAttachApplication(const mdo_application_v1* Api){g_MdoModuleApplication=Api;}
#include "../../include/mdo/agent_file.h"
#include "../../include/mdo/tool_catalog.h"
#include "../../include/mdo/tool_history.h"

#define MDO_MODULE_SOURCE_LIMIT (1024u * 1024u)
#define MDO_MODULE_HEADER_LIMIT (512u * 1024u)
#define MDO_MODULE_COUNT_LIMIT 128u
#define MDO_MODULE_TOOL_LIMIT 256u
#define MDO_MODULE_AGENT_LIMIT 128u
#define MDO_MODULE_DEPENDENCY_LIMIT 64u
#define MDO_MODULE_AGENT_TOOL_LIMIT 256u
#define MDO_MODULE_AGENT_SKILL_LIMIT 128u
#define MDO_MODULE_ID_LIMIT 128u /* plugin. + a 96-byte physical directory ID */
#define MDO_MODULE_NAME_LIMIT 256u
#define MDO_MODULE_DESCRIPTION_LIMIT 4096u
#define MDO_MODULE_SCHEMA_LIMIT (128u * 1024u)
#define MDO_MODULE_PROMPT_LIMIT (256u * 1024u)
#define MDO_MODULE_ERROR_LIMIT 1024u
#define MDO_MODULE_SOURCE "mdo.modules"
#define MDO_MODULE_COMPILE_OPTIONS "-std=c11 -Wall -Wextra -Werror"
#define MDO_MODULE_COMPILE_ID "c11|-Wall|-Wextra|-Werror|application-sdk-v1|builtin-tool-binding"

typedef struct MdoModuleGeneration MdoModuleGeneration;

typedef struct MdoModuleToolBinding {
    MdoModuleGeneration* Owner;
    bool Builtin;
    char* Id;
    char* Name;
    char* Description;
    char* ParametersJson;
    mdo_tool_effects Effects;
    mdo_tool_flags Flags;
    char* SerialGroup;
    char* PermissionResource;
    size_t MaxResultBytes;
    void* UserData;
    mdo_tool_describe_permissions_v1 DescribePermissions;
    mdo_tool_execute_v1 Execute;
    mdo_tool_cancel_v1 Cancel;
    mdo_tool_context_policy_v1 History;
} MdoModuleToolBinding;

typedef struct MdoModuleAgentBinding {
    MdoModuleGeneration* Owner;
    char* Id;
    char* Name;
    char* Description;
    char* Model;
    char* ReasoningEffort;
    char* SystemPrompt;
    char* PermissionProfile;
    char** Tools;
    size_t ToolCount;
    char** Skills;
    size_t SkillCount;
    uint64 ContextWindowTokens;
    uint64 MaxInputTokens;
    uint32 MaxOutputTokens;
    uint32 MaxTurns;
    uint32 TimeoutMilliseconds;
    size_t MaxFinalBytes;
    mdo_tool_effects AllowedEffects;
    uint32 MaxDepth;
    mdo_agent_flags Flags;
    void* UserData;
    mdo_agent_acquire_v1 Acquire;
    mdo_agent_release_v1 Release;
    char* ConfigurationJson;
    mdo_agent_program_v1 Program;
} MdoModuleAgentBinding;

struct MdoModuleGeneration {
    xatomic32 Refs;
    uint64 Generation;
    MdoModuleKind Kind;
    bool External;
    TCCState* Tcc;
    bool Profile;
    bool UseCode;
    char* Id;
    char* Name;
    char* Description;
    char* Version;
    char* SourcePath;
    xvalue* Directory;
    xvalue* ExtensionSettings;
    char* DirectoryNative;
    char DirectoryDigest[65];
    MdoExtensionLease* DirectoryLease;
    char SourceHash[65];
    char SourceRevision[65];
    mdo_capabilities Capabilities;
    char** Dependencies;
    size_t DependencyCount;
    MdoModuleToolBinding* Tools;
    size_t ToolCount;
    size_t ToolCapacity;
    MdoModuleAgentBinding* Agents;
    size_t AgentCount;
    size_t AgentCapacity;
    void* ModuleData;
    mdo_module_unregister_v1 Unregister;
    mdo_module_unregister_v1 Stop;
    xatomic32 Stopped;
    bool UnregisterReady;
    bool PluginEntry;
    mdo_host_core_v1 HostCore;
    mdo_host_services_v1 HostServices;
    mdo_sdk_context_v1 Application;
    mdo_service_v1* Services;
    size_t ServiceCount;
    mdo_hook_v1* Hooks;
    size_t HookCount;
    mdo_lifecycle_v1* Lifecycles;size_t LifecycleCount;
    xvalue* Prompts;
    char CompilerLog[4096];
    size_t CompilerLogLength;
};

struct MdoModuleCatalog {
    xatomic32 Refs;
    uint64 Generation;
    MdoModuleGeneration** Modules;
    size_t ModuleCount;
    MdoModuleToolBinding** Tools;
    size_t ToolCount;
    MdoModuleAgentBinding** Agents;
    size_t AgentCount;
    xvalue* Prompts;
    char PromptSourcesHash[65];
};

typedef struct MdoModuleDiagnosticEntry {
    MdoModuleDiagnosticStage Stage;
    char* SourcePath;
    char* SourceHash;
    char* Message;
} MdoModuleDiagnosticEntry;

struct MdoModuleDiagnostics {
    xatomic32 Refs;
    MdoModuleDiagnosticEntry* Entries;
    size_t Count;
    size_t Capacity;
};

typedef struct MdoModuleSource {
    MdoModuleKind Kind;
    bool External;
    bool Declarative;
    char* VirtualPath;
    char* RelativePath;
    xvalue* Plugin;
    xvalue* Directory;
} MdoModuleSource;

typedef struct MdoModuleRegistrarContext {
    MdoModuleGeneration* Generation;
    bool Failed;
    char Message[MDO_MODULE_ERROR_LIMIT];
} MdoModuleRegistrarContext;

typedef struct MdoModuleAgentScope {xwork_agent* Agent;void* Owner;uint64 AgentId;xvalue* Settings;char Project[128],Session[128],Namespace[129],MemberId[65];struct MdoModuleAgentScope* Next;} MdoModuleAgentScope;
typedef struct MdoModuleState {
    xmutex* Lock;
    xmutex* ReloadLock;
    xwork_runtime* Runtime;
    MdoModuleCatalog* Catalog;
    MdoModuleDiagnostics* Diagnostics;
    uint64 NextGeneration;
    bool Initialized;
    MdoModuleAgentScope* Scopes;
} MdoModuleState;

static MdoModuleState g_MdoModules;
#include "settings.inc.c"
bool MdoModuleAgentIdentityBegin(void* Owner,uint64 AgentId,cstr Project,cstr Session){
    if(!g_MdoModules.Lock||!Owner||!AgentId)return false;
    MdoModuleAgentScope* Scope=xrtCalloc(1,sizeof(*Scope));if(!Scope)return false;
    Scope->Owner=Owner;Scope->AgentId=AgentId;snprintf(Scope->Project,sizeof(Scope->Project),"%s",Project?Project:"");snprintf(Scope->Session,sizeof(Scope->Session),"%s",Session?Session:"");
    xrtMutexLock(g_MdoModules.Lock);for(MdoModuleAgentScope* S=g_MdoModules.Scopes;S;S=S->Next)if(S->Owner==Owner&&S->AgentId==AgentId){xrtMutexUnlock(g_MdoModules.Lock);xrtValueRelease(Scope->Settings);xrtFree(Scope);return true;}
    Scope->Next=g_MdoModules.Scopes;g_MdoModules.Scopes=Scope;xrtMutexUnlock(g_MdoModules.Lock);return true;
}
void MdoModuleAgentIdentityEnd(void* Owner,uint64 AgentId){
    if(!g_MdoModules.Lock||!Owner)return;
    xrtMutexLock(g_MdoModules.Lock);MdoModuleAgentScope** At=&g_MdoModules.Scopes;
    while(*At){MdoModuleAgentScope* Scope=*At;if(Scope->Owner==Owner&&(!AgentId||Scope->AgentId==AgentId)){*At=Scope->Next;xrtValueRelease(Scope->Settings);xrtFree(Scope);}else At=&Scope->Next;}
    xrtMutexUnlock(g_MdoModules.Lock);
}
bool MdoModuleAgentBindContext(xwork_agent* Agent,cstr Project,cstr Session){
    if(!Agent||!g_MdoModules.Lock)return false;
    MdoModuleAgentScope* Scope=xrtCalloc(1,sizeof(*Scope));if(!Scope)return false;Scope->Agent=Agent;
    snprintf(Scope->Project,sizeof(Scope->Project),"%s",Project?Project:"");snprintf(Scope->Session,sizeof(Scope->Session),"%s",Session?Session:"");
    xrtMutexLock(g_MdoModules.Lock);
    for(MdoModuleAgentScope* S=g_MdoModules.Scopes;S;S=S->Next)if(S->Agent==Agent){xrtMutexUnlock(g_MdoModules.Lock);xrtFree(Scope);return true;}
    Scope->Next=g_MdoModules.Scopes;g_MdoModules.Scopes=Scope;xrtMutexUnlock(g_MdoModules.Lock);return true;
}
void MdoModuleAgentUnbindContext(xwork_agent* Agent){
    if(!g_MdoModules.Lock)return;
    xrtMutexLock(g_MdoModules.Lock);MdoModuleAgentScope** At=&g_MdoModules.Scopes;
    while(*At){if((*At)->Agent==Agent){MdoModuleAgentScope* Scope=*At;*At=Scope->Next;xrtValueRelease(Scope->Settings);xrtFree(Scope);break;}At=&(*At)->Next;}
    xrtMutexUnlock(g_MdoModules.Lock);
}
char* MdoModuleAgentProject(xwork_agent* Agent,uint64 AgentId){
    if(!g_MdoModules.Lock)return xrtStrDup("");
    char* Project=NULL;bool Found=false;
    xrtMutexLock(g_MdoModules.Lock);for(MdoModuleAgentScope* S=g_MdoModules.Scopes;S;S=S->Next)if((Agent&&S->Agent==Agent)||(AgentId&&S->AgentId==AgentId)){Found=true;Project=xrtStrDup(S->Project);break;}xrtMutexUnlock(g_MdoModules.Lock);return Found?Project:xrtStrDup("");
}
void MdoModuleAgentSetMemberContext(xwork_agent* Agent,void* Owner,uint64 AgentId,cstr Namespace,cstr MemberId){
    if(!g_MdoModules.Lock)return;
    xrtMutexLock(g_MdoModules.Lock);
    for(MdoModuleAgentScope* S=g_MdoModules.Scopes;S;S=S->Next)if((Agent&&S->Agent==Agent)||(Owner&&S->Owner==Owner&&S->AgentId==AgentId)){
        snprintf(S->Namespace,sizeof(S->Namespace),"%s",Namespace?Namespace:"");snprintf(S->MemberId,sizeof(S->MemberId),"%s",MemberId?MemberId:"");break;}
    xrtMutexUnlock(g_MdoModules.Lock);
}

static void MdoModulesSetError(cstr Message)
{
    xerror* pError = xrtErrorCreate(XERR_STATE, "mdo.modules", 1,
        Message != NULL ? Message : "module operation failed");
    if ( pError != NULL ) xrtSetErrorTake(pError);
}

static void MdoModulesCopyError(char* Target, size_t Capacity, cstr Message)
{
    if ( Target == NULL || Capacity == 0u ) return;
    snprintf(Target, Capacity, "%s", Message != NULL ? Message :
        "module operation failed");
}

static bool MdoModulesGrow(void** ppItems, size_t* pCapacity,
    size_t Count, size_t ItemSize, size_t Limit)
{
    size_t iCapacity;
    void* pItems;

    if ( Count > Limit ) return false;
    if ( Count <= *pCapacity ) return true;
    iCapacity = *pCapacity != 0u ? *pCapacity : 4u;
    while ( iCapacity < Count ) {
        if ( iCapacity > Limit / 2u ) {
            iCapacity = Limit;
            break;
        }
        iCapacity *= 2u;
    }
    if ( iCapacity < Count || iCapacity > SIZE_MAX / ItemSize ) return false;
    pItems = xrtRealloc(*ppItems, iCapacity * ItemSize);
    if ( pItems == NULL ) return false;
    *ppItems = pItems;
    *pCapacity = iCapacity;
    return true;
}

static bool MdoModulesStringCopy(char** pTarget, cstr Source, size_t Limit,
    bool Required)
{
    size_t iLength = 0u;

    *pTarget = NULL;
    if ( Source == NULL || Source[0] == '\0' ) return !Required;
    while ( iLength <= Limit && Source[iLength] != '\0' ) iLength++;
    if ( iLength > Limit ) return false;
    *pTarget = xrtStrDupN(Source, iLength);
    return *pTarget != NULL;
}

static bool MdoModulesIdValid(cstr Id)
{
    return MdoExtensionIdentifier(Id,MDO_MODULE_ID_LIMIT);
}

static bool MdoModulesOneBit(uint64 Value)
{
    return Value != 0u && (Value & (Value - 1u)) == 0u;
}

static bool MdoModulesContainsZero(const void* Data, size_t Size)
{
    const unsigned char* pBytes = (const unsigned char*)Data;
    size_t i;
    for ( i = 0u; i < Size; ++i ) {
        if ( pBytes[i] == 0u ) return true;
    }
    return false;
}

static void MdoModulesToolUnit(MdoModuleToolBinding* pTool)
{
    if ( pTool == NULL ) return;
    xrtFree(pTool->Id);
    xrtFree(pTool->Name);
    xrtFree(pTool->Description);
    xrtFree(pTool->ParametersJson);
    xrtFree(pTool->SerialGroup);
    xrtFree(pTool->PermissionResource);
    memset(pTool, 0, sizeof(*pTool));
}

static void MdoModulesStringArrayUnit(char** pItems, size_t Count)
{
    size_t i;
    for ( i = 0u; i < Count; ++i ) xrtFree(pItems[i]);
    xrtFree(pItems);
}

static void MdoModulesAgentUnit(MdoModuleAgentBinding* pAgent)
{
    if ( pAgent == NULL ) return;
    xrtFree(pAgent->Id);
    xrtFree(pAgent->Name);
    xrtFree(pAgent->Description);
    xrtFree(pAgent->Model);
    xrtFree(pAgent->ReasoningEffort);
    xrtFree(pAgent->SystemPrompt);
    xrtFree(pAgent->ConfigurationJson);
    xrtFree(pAgent->PermissionProfile);
    MdoModulesStringArrayUnit(pAgent->Tools, pAgent->ToolCount);
    MdoModulesStringArrayUnit(pAgent->Skills, pAgent->SkillCount);
    memset(pAgent, 0, sizeof(*pAgent));
}

static bool MdoModulesGenerationRef(MdoModuleGeneration* pGeneration)
{
    uint32 iRefs;

    if ( pGeneration == NULL ) return false;
    iRefs = xrtAtomic32Load(&pGeneration->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 iExpected = iRefs;
        if ( iRefs == 0u || iRefs == UINT32_MAX ) return false;
        if ( xrtAtomic32CompareExchange(&pGeneration->Refs, &iExpected,
                iRefs + 1u, XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) ) return true;
        iRefs = iExpected;
    }
}

static void MdoModulesGenerationStop(MdoModuleGeneration* G){
    if(!G||!G->UnregisterReady)return;
    uint32 Expected=0;
    if(xrtAtomic32CompareExchange(&G->Stopped,&Expected,1u,XMEMORY_ACQ_REL,XMEMORY_ACQUIRE)&&G->Stop)G->Stop(G->ModuleData);
}
static void MdoModulesCatalogStop(MdoModuleCatalog* C){for(size_t i=0;C&&i<C->ModuleCount;i++)MdoModulesGenerationStop(C->Modules[i]);}
void MdoModuleManagerStop(void){MdoModuleCatalog* C=MdoModuleCatalogSnapshot();MdoModulesCatalogStop(C);MdoModuleCatalogRelease(C);}

static void MdoModulesGenerationRelease(MdoModuleGeneration* pGeneration)
{
    size_t i;
    uint32 iPrevious;

    if ( pGeneration == NULL ) return;
    iPrevious = xrtAtomic32FetchSub(&pGeneration->Refs, 1u,
        XMEMORY_ACQ_REL);
    if ( iPrevious > 1u ) return;
    if ( iPrevious == 0u ) abort();
    MdoModulesGenerationStop(pGeneration);
    if ( pGeneration->UnregisterReady && pGeneration->Unregister != NULL )
        pGeneration->Unregister(pGeneration->ModuleData);
    if ( pGeneration->Tcc != NULL ) xsDestroyTCC(pGeneration->Tcc);
    for(i=0;i<pGeneration->ServiceCount;i++){
        xrtFree((void*)pGeneration->Services[i].Id);xrtFree((void*)pGeneration->Services[i].Description);
        xrtFree((void*)pGeneration->Services[i].InputSchema);xrtFree((void*)pGeneration->Services[i].OutputSchema);
    }
    for(i=0;i<pGeneration->HookCount;i++){xrtFree((void*)pGeneration->Hooks[i].Id);xrtFree((void*)pGeneration->Hooks[i].Topic);}
    xrtFree(pGeneration->Services);xrtFree(pGeneration->Hooks);
    for(i=0;i<pGeneration->LifecycleCount;i++){xrtFree((void*)pGeneration->Lifecycles[i].Id);xrtFree((void*)pGeneration->Lifecycles[i].AgentPattern);}
    xrtFree(pGeneration->Lifecycles);
    xrtValueRelease(pGeneration->Prompts);
    for ( i = 0u; i < pGeneration->ToolCount; ++i )
        MdoModulesToolUnit(&pGeneration->Tools[i]);
    for ( i = 0u; i < pGeneration->AgentCount; ++i )
        MdoModulesAgentUnit(&pGeneration->Agents[i]);
    MdoModulesStringArrayUnit(pGeneration->Dependencies,
        pGeneration->DependencyCount);
    xrtFree(pGeneration->Tools);
    xrtFree(pGeneration->Agents);
    xrtFree(pGeneration->Id);
    xrtFree(pGeneration->Name);
    xrtFree(pGeneration->Description);
    xrtFree(pGeneration->Version);
    xrtFree(pGeneration->SourcePath);
    xrtFree(pGeneration->DirectoryNative);xrtValueRelease(pGeneration->ExtensionSettings);xrtValueRelease(pGeneration->Directory);MdoExtensionsRelease(pGeneration->DirectoryLease);
    memset(pGeneration, 0, sizeof(*pGeneration));
    xrtFree(pGeneration);
}

static bool MdoModulesToolOwnerRetain(void* pUserData)
{
    MdoModuleToolBinding* pTool = (MdoModuleToolBinding*)pUserData;
    return pTool != NULL && MdoModulesGenerationRef(pTool->Owner);
}

static void MdoModulesToolOwnerRelease(void* pUserData)
{
    MdoModuleToolBinding* pTool = (MdoModuleToolBinding*)pUserData;
    if ( pTool != NULL ) MdoModulesGenerationRelease(pTool->Owner);
}

static MdoModuleCatalog* MdoModulesCatalogCreate(uint64 Generation,
    size_t ModuleCount)
{
    MdoModuleCatalog* pCatalog = (MdoModuleCatalog*)xrtCalloc(1u,
        sizeof(*pCatalog));
    if ( pCatalog == NULL ) return NULL;
    if ( ModuleCount != 0u ) {
        pCatalog->Modules = (MdoModuleGeneration**)xrtCalloc(ModuleCount,
            sizeof(*pCatalog->Modules));
        if ( pCatalog->Modules == NULL ) {
            xrtFree(pCatalog);
            return NULL;
        }
    }
    xrtAtomic32Init(&pCatalog->Refs, 1u);
    pCatalog->Generation = Generation;
    pCatalog->ModuleCount = ModuleCount;
    return pCatalog;
}

MdoModuleCatalog* MdoModuleCatalogRef(MdoModuleCatalog* pCatalog)
{
    uint32 iRefs;
    if ( pCatalog == NULL ) return NULL;
    iRefs = xrtAtomic32Load(&pCatalog->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 iExpected = iRefs;
        if ( iRefs == 0u || iRefs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&pCatalog->Refs, &iExpected,
                iRefs + 1u, XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) )
            return pCatalog;
        iRefs = iExpected;
    }
}

void MdoModuleCatalogRelease(MdoModuleCatalog* pCatalog)
{
    size_t i;
    uint32 iPrevious;
    if ( pCatalog == NULL ) return;
    iPrevious = xrtAtomic32FetchSub(&pCatalog->Refs, 1u, XMEMORY_ACQ_REL);
    if ( iPrevious > 1u ) return;
    if ( iPrevious == 0u ) abort();
    for ( i = 0u; i < pCatalog->ModuleCount; ++i )
        MdoModulesGenerationRelease(pCatalog->Modules[i]);
    xrtFree(pCatalog->Modules);
    xrtFree(pCatalog->Tools);
    xrtFree(pCatalog->Agents);
    xrtValueRelease(pCatalog->Prompts);
    memset(pCatalog, 0, sizeof(*pCatalog));
    xrtFree(pCatalog);
}

static MdoModuleDiagnostics* MdoModulesDiagnosticsCreate(void)
{
    MdoModuleDiagnostics* pDiagnostics = (MdoModuleDiagnostics*)xrtCalloc(
        1u, sizeof(*pDiagnostics));
    if ( pDiagnostics != NULL ) xrtAtomic32Init(&pDiagnostics->Refs, 1u);
    return pDiagnostics;
}

MdoModuleDiagnostics* MdoModuleDiagnosticsRef(
    MdoModuleDiagnostics* pDiagnostics)
{
    uint32 iRefs;
    if ( pDiagnostics == NULL ) return NULL;
    iRefs = xrtAtomic32Load(&pDiagnostics->Refs, XMEMORY_ACQUIRE);
    for ( ; ; ) {
        uint32 iExpected = iRefs;
        if ( iRefs == 0u || iRefs == UINT32_MAX ) return NULL;
        if ( xrtAtomic32CompareExchange(&pDiagnostics->Refs, &iExpected,
                iRefs + 1u, XMEMORY_ACQ_REL, XMEMORY_ACQUIRE) )
            return pDiagnostics;
        iRefs = iExpected;
    }
}

void MdoModuleDiagnosticsRelease(MdoModuleDiagnostics* pDiagnostics)
{
    size_t i;
    uint32 iPrevious;
    if ( pDiagnostics == NULL ) return;
    iPrevious = xrtAtomic32FetchSub(&pDiagnostics->Refs, 1u,
        XMEMORY_ACQ_REL);
    if ( iPrevious > 1u ) return;
    if ( iPrevious == 0u ) abort();
    for ( i = 0u; i < pDiagnostics->Count; ++i ) {
        xrtFree(pDiagnostics->Entries[i].SourcePath);
        xrtFree(pDiagnostics->Entries[i].SourceHash);
        xrtFree(pDiagnostics->Entries[i].Message);
    }
    xrtFree(pDiagnostics->Entries);
    xrtFree(pDiagnostics);
}

static bool MdoModulesDiagnosticAdd(MdoModuleDiagnostics* pDiagnostics,
    MdoModuleDiagnosticStage Stage, cstr SourcePath, cstr SourceHash,
    cstr Message)
{
    MdoModuleDiagnosticEntry* pEntry;
    if ( pDiagnostics == NULL ||
         !MdoModulesGrow((void**)&pDiagnostics->Entries,
            &pDiagnostics->Capacity, pDiagnostics->Count + 1u,
            sizeof(*pDiagnostics->Entries), MDO_MODULE_COUNT_LIMIT) )
        return false;
    pEntry = &pDiagnostics->Entries[pDiagnostics->Count];
    memset(pEntry, 0, sizeof(*pEntry));
    pEntry->Stage = Stage;
    if ( !MdoModulesStringCopy(&pEntry->SourcePath, SourcePath, 4096u, false) ||
         !MdoModulesStringCopy(&pEntry->SourceHash, SourceHash, 64u, false) ||
         !MdoModulesStringCopy(&pEntry->Message, Message,
            MDO_MODULE_ERROR_LIMIT - 1u, true) ) {
        xrtFree(pEntry->SourcePath);
        xrtFree(pEntry->SourceHash);
        xrtFree(pEntry->Message);
        memset(pEntry, 0, sizeof(*pEntry));
        return false;
    }
    pDiagnostics->Count++;
    return true;
}

static void MdoModulesSourceUnit(MdoModuleSource* pSource)
{
    if ( pSource == NULL ) return;
    xrtFree(pSource->VirtualPath);
    xrtFree(pSource->RelativePath);
    xrtValueRelease(pSource->Plugin);xrtValueRelease(pSource->Directory);
    memset(pSource, 0, sizeof(*pSource));
}

static void MdoModulesSourcesUnit(MdoModuleSource* pSources, size_t Count)
{
    size_t i;
    for ( i = 0u; i < Count; ++i ) MdoModulesSourceUnit(&pSources[i]);
    xrtFree(pSources);
}

static int MdoModulesSourceCompare(const void* pLeft, const void* pRight)
{
    const MdoModuleSource* pA = (const MdoModuleSource*)pLeft;
    const MdoModuleSource* pB = (const MdoModuleSource*)pRight;
    return strcmp(pA->VirtualPath, pB->VirtualPath);
}

static bool MdoModulesDirectorySource(MdoModuleKind Kind,const xvalue* Meta,cstr Entry,bool Declarative,
    MdoModuleSource** Sources,size_t* Count,size_t* Capacity)
{
    cstr Root=MdoExtensionText(Meta,"root",MDO_EXTENSION_PATH_BYTES);
    if(!Root||!Entry||!MdoModulesGrow((void**)Sources,Capacity,*Count+1,sizeof(**Sources),MDO_MODULE_COUNT_LIMIT))return false;
    MdoModuleSource* S=&(*Sources)[*Count];memset(S,0,sizeof(*S));S->Kind=Kind;S->External=true;S->Declarative=Declarative;
    S->Directory=xrtValueClone(Meta);S->RelativePath=xrtFormat("%s/%s",Root,Entry);S->VirtualPath=S->RelativePath?xrtFormat("/app/default-home/%s",S->RelativePath):NULL;
    if(!S->Directory||!S->RelativePath||!S->VirtualPath){MdoModulesSourceUnit(S);return false;}(*Count)++;return true;
}
static bool MdoModulesDiscoverDirectory(MdoModuleKind Kind,cstr Type,const xvalue* Rows,MdoModuleSource** Sources,size_t* Count,size_t* Capacity,MdoModuleDiagnostics* Diagnostics)
{
    char Error[512]={0};bool Ok=true;
    for(size_t I=0;Ok&&I<xrtValueCount(Rows);I++){
        const xvalue* Meta=xrtValueArrayGet(Rows,I);
        cstr Category=MdoExtensionText(Meta,"kind",32);
        if(!Category||strcmp(Category,Type))continue;
        bool Valid=false,Enabled=false;
        xrtValueGetBool(xrtValueObjectGet(Meta,XRT_STR_LITERAL("valid")),&Valid);xrtValueGetBool(xrtValueObjectGet(Meta,XRT_STR_LITERAL("enabled")),&Enabled);
        if(!Valid){MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_DISCOVERY,MdoExtensionText(Meta,"directory_id",96),NULL,MdoExtensionText(Meta,"error",511));continue;}
        if(!Enabled)continue;
        /* An unapproved edited directory is quarantined at startup, so its
         * settings and repair UI remain available. Reloads keep the existing
         * live catalog rather than silently removing its definitions. */
        cstr DirectoryId=MdoExtensionText(Meta,"directory_id",96);
        if(!DirectoryId||!MdoExtensionsVerify(Type,DirectoryId,NULL,Error)){
            cstr Root=MdoExtensionText(Meta,"root",MDO_EXTENSION_PATH_BYTES);
            MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,Root?Root:Type,NULL,
                Error[0]?Error:"Extension directory could not be verified");
            if(g_MdoModules.Catalog){Ok=false;break;}
            Error[0]=0;continue;
        }
        cstr Entry=MdoExtensionText(Meta,"entry",MDO_EXTENSION_PATH_BYTES),Native=MdoExtensionText(Meta,"native",MDO_EXTENSION_PATH_BYTES);
        bool Code=Entry&&strlen(Entry)>2&&!strcmp(Entry+strlen(Entry)-2,".c");
        if(Kind==MDO_MODULE_TOOLS&&!Code){snprintf(Error,sizeof(Error),"Agent tool directory requires a C entry");Ok=false;break;}
        Ok=MdoModulesDirectorySource(Kind,Meta,Entry,!Code,Sources,Count,Capacity);
        if(Ok&&Native&&strcmp(Native,Entry))Ok=MdoModulesDirectorySource(Kind,Meta,Native,false,Sources,Count,Capacity);
    }
    if(!Ok)MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_DISCOVERY,Type,NULL,Error[0]?Error:"Cannot enumerate extension directory entries");
    return Ok;
}

static bool MdoModulesDiscover(MdoModuleSource** ppSources, size_t* pCount,
    MdoModuleDiagnostics* pDiagnostics)
{
    size_t iCapacity = 0u;

    *ppSources = NULL;
    *pCount = 0u;
    char Error[512]={0};
    xvalue* Rows=MdoExtensionsSnapshot(Error);
    if(!Rows){
        MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_DISCOVERY,NULL,NULL,Error[0]?Error:"Cannot read extension directory snapshot");
        return false;
    }
    bool Ok=MdoModulesDiscoverDirectory(MDO_MODULE_TOOLS,"tools",Rows,ppSources,pCount,&iCapacity,pDiagnostics)&&
        MdoModulesDiscoverDirectory(MDO_MODULE_AGENTS,"agents",Rows,ppSources,pCount,&iCapacity,pDiagnostics)&&
        MdoModulesDiscoverDirectory(MDO_MODULE_SUBAGENTS,"subagents",Rows,ppSources,pCount,&iCapacity,pDiagnostics);
    if(!Ok){
        xrtValueRelease(Rows);
        MdoModulesSourcesUnit(*ppSources,*pCount);*ppSources=NULL;*pCount=0;return false;
    }
    xvalue* Plugins=MdoApplicationPluginNativeSources();
    for(size_t I=0;I<xrtValueCount(Plugins);I++){
        const xvalue* Row=xrtValueArrayGet(Plugins,I);cstr Path=MdoExtensionText(Row,"path",4607);
        if(!Path||!MdoModulesGrow((void**)ppSources,&iCapacity,*pCount+1,sizeof(**ppSources),MDO_MODULE_COUNT_LIMIT)){Ok=false;break;}
        MdoModuleSource* Source=&(*ppSources)[*pCount];memset(Source,0,sizeof(*Source));Source->Kind=MDO_MODULE_TOOLS;Source->External=true;
        Source->VirtualPath=xrtStrDup(Path);Source->RelativePath=xrtStrDup(Path+5);Source->Plugin=xrtValueClone(Row);
        cstr Directory=MdoExtensionText(Row,"directory_id",96);
        for(size_t J=0;Directory&&J<xrtValueCount(Rows);J++){
            const xvalue* Meta=xrtValueArrayGet(Rows,J);
            cstr Category=MdoExtensionText(Meta,"kind",32),Id=MdoExtensionText(Meta,"directory_id",96);
            if(Category&&Id&&!strcmp(Category,"plugins")&&!strcmp(Id,Directory)){
                Source->Directory=xrtValueClone(Meta);
                break;
            }
        }
        Ok=Source->VirtualPath&&Source->RelativePath&&Source->Plugin&&Source->Directory;
        if(!Ok){MdoModulesSourceUnit(Source);break;}
        (*pCount)++;
    }
    xrtValueRelease(Plugins);
    xrtValueRelease(Rows);
    if(!Ok){MdoModulesSourcesUnit(*ppSources,*pCount);*ppSources=NULL;*pCount=0;return false;}
    if ( *pCount > 1u ) qsort(*ppSources, *pCount, sizeof(**ppSources),
        MdoModulesSourceCompare);
    return true;
}

static bool MdoModulesHashField(xsha256* pHash, const void* pData,
    size_t iSize)
{
    static const unsigned char Zero = 0u;
    return xrtSha256Update(pHash, pData, iSize) &&
        xrtSha256Update(pHash, &Zero, 1u);
}

static bool MdoModulesSourceHash(cstr Path, const void* pSource,
    size_t iSource, const void* pHeader, size_t iHeader,cstr DirectoryDigest, char Output[65])
{
    static const char Hex[] = "0123456789abcdef";
    unsigned char Digest[32];
    xsha256 Hash;
    size_t i;

    xrtSha256Init(&Hash);
    if ( !MdoModulesHashField(&Hash, Path, strlen(Path)) ||
         !MdoModulesHashField(&Hash,DirectoryDigest?DirectoryDigest:"",DirectoryDigest?strlen(DirectoryDigest):0) ||
         !MdoModulesHashField(&Hash, pSource, iSource) ||
         !MdoModulesHashField(&Hash, pHeader, iHeader) ||
         !MdoModulesHashField(&Hash, MDO_APPLICATION_SDK_FINGERPRINT,64) ||
         !MdoModulesHashField(&Hash, MDO_MODULE_COMPILE_ID,
            strlen(MDO_MODULE_COMPILE_ID)) ||
         !xrtSha256Final(&Hash, Digest) ) return false;
    for ( i = 0u; i < sizeof(Digest); ++i ) {
        Output[i * 2u] = Hex[Digest[i] >> 4u];
        Output[i * 2u + 1u] = Hex[Digest[i] & 0x0fu];
    }
    Output[64] = '\0';
    return true;
}

static void MdoModulesTccError(void* pOpaque, const char* Message)
{
    MdoModuleGeneration* pGeneration = (MdoModuleGeneration*)pOpaque;
    size_t iLength;
    size_t iAvailable;

    if ( pGeneration == NULL || Message == NULL ) return;
    iLength = strlen(Message);
    iAvailable = sizeof(pGeneration->CompilerLog) - 1u -
        pGeneration->CompilerLogLength;
    if ( iLength > iAvailable ) iLength = iAvailable;
    if ( iLength != 0u ) {
        memcpy(pGeneration->CompilerLog + pGeneration->CompilerLogLength,
            Message, iLength);
        pGeneration->CompilerLogLength += iLength;
    }
    if ( pGeneration->CompilerLogLength <
         sizeof(pGeneration->CompilerLog) - 1u )
        pGeneration->CompilerLog[pGeneration->CompilerLogLength++] = '\n';
    pGeneration->CompilerLog[pGeneration->CompilerLogLength] = '\0';
}

static void MdoModulesHostLog(void* pContext, mdo_log_level Level,
    const char* Message)
{
    static const char* Levels[] = { "debug", "info", "warning", "error" };
    MdoModuleGeneration* pGeneration = (MdoModuleGeneration*)pContext;
    const char* sLevel = (Level >= MDO_LOG_DEBUG && Level <= MDO_LOG_ERROR)
        ? Levels[(unsigned)Level] : "unknown";
    if ( pGeneration == NULL ||
         (pGeneration->Capabilities & MDO_CAPABILITY_LOG) == 0u ) return;
    printf("[mdo] module[%s] %s: %.2048s\n",
        pGeneration->Id != NULL ? pGeneration->Id : "unregistered",
        sLevel, Message != NULL ? Message : "");
}

static uint64_t MdoModulesHostClock(void* pContext)
{
    MdoModuleGeneration* pGeneration = (MdoModuleGeneration*)pContext;
    return pGeneration != NULL &&
        (pGeneration->Capabilities & MDO_CAPABILITY_CLOCK) != 0u
        ? MdoMonotonicUs() : 0u;
}

static int64_t MdoModulesHostUnix(void* pContext)
{
    MdoModuleGeneration* pGeneration = (MdoModuleGeneration*)pContext;
    return pGeneration != NULL &&
        (pGeneration->Capabilities & MDO_CAPABILITY_CLOCK) != 0u
        ? (int64_t)MdoUtcUs() : 0;
}

static bool MdoModulesHostCancelled(void* pContext, const void* pCancel)
{
    (void)pContext;
    return pCancel != NULL && xrtCancelRequested((const xcancel*)pCancel);
}

static bool MdoModulesCopyStringArray(char*** ppTarget, size_t Count,
    const char* const* pSource, size_t CountLimit, size_t StringLimit,
    bool ValidateIds)
{
    char** pTarget;
    size_t i;

    *ppTarget = NULL;
    if ( Count == 0u ) return true;
    if ( Count > CountLimit || pSource == NULL ||
         Count > SIZE_MAX / sizeof(*pTarget) ) return false;
    pTarget = (char**)xrtCalloc(Count, sizeof(*pTarget));
    if ( pTarget == NULL ) return false;
    for ( i = 0u; i < Count; ++i ) {
        if ( (ValidateIds && !MdoModulesIdValid(pSource[i])) ||
             !MdoModulesStringCopy(&pTarget[i], pSource[i], StringLimit,
                true) ) {
            MdoModulesStringArrayUnit(pTarget, Count);
            return false;
        }
    }
    *ppTarget = pTarget;
    return true;
}

static bool MdoModulesCopyDescriptor(MdoModuleGeneration* pGeneration,
    const mdo_module_v1* pModule, char* Error, size_t ErrorCapacity)
{
    size_t i;

    if ( pModule == NULL || pModule->Size < sizeof(*pModule) ||
         pModule->AbiVersion != MDO_MODULE_ABI_VERSION ||
         !MdoModulesIdValid(pModule->Id) || pModule->Register == NULL ||
         (pModule->RequiredCapabilities & ~MDO_CAPABILITY_ALL) != 0u ||
         pModule->DependencyCount > MDO_MODULE_DEPENDENCY_LIMIT ||
         (pModule->DependencyCount != 0u && pModule->Dependencies == NULL) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "invalid module descriptor or ABI version");
        return false;
    }
    if ( !MdoModulesStringCopy(&pGeneration->Id, pModule->Id,
            MDO_MODULE_ID_LIMIT, true) ||
         !MdoModulesStringCopy(&pGeneration->Name, pModule->Name,
            MDO_MODULE_NAME_LIMIT, true) ||
         !MdoModulesStringCopy(&pGeneration->Description,
            pModule->Description, MDO_MODULE_DESCRIPTION_LIMIT, true) ||
         !MdoModulesStringCopy(&pGeneration->Version, pModule->Version,
            MDO_MODULE_NAME_LIMIT, true) ||
         !MdoModulesCopyStringArray(&pGeneration->Dependencies,
            pModule->DependencyCount, pModule->Dependencies,
            MDO_MODULE_DEPENDENCY_LIMIT, MDO_MODULE_ID_LIMIT, true) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "module descriptor exceeds a string, dependency, or memory limit");
        return false;
    }
    pGeneration->DependencyCount = pModule->DependencyCount;
    for ( i = 0u; i < pGeneration->DependencyCount; ++i ) {
        size_t j;
        if ( strcmp(pGeneration->Dependencies[i], pGeneration->Id) == 0 ) {
            MdoModulesCopyError(Error, ErrorCapacity,
                "module cannot depend on itself");
            return false;
        }
        for ( j = 0u; j < i; ++j ) {
            if ( strcmp(pGeneration->Dependencies[i],
                    pGeneration->Dependencies[j]) == 0 ) {
                MdoModulesCopyError(Error, ErrorCapacity,
                    "module dependency list contains a duplicate");
                return false;
            }
        }
    }
    pGeneration->Capabilities = pModule->RequiredCapabilities;
    pGeneration->Unregister = pModule->Unregister;
    pGeneration->Stop=pModule->Stop;
    pGeneration->HostCore.Size = sizeof(pGeneration->HostCore);
    pGeneration->HostCore.AbiVersion = MDO_MODULE_ABI_VERSION;
    pGeneration->HostCore.Context = pGeneration;
    pGeneration->HostCore.Log =
        (pGeneration->Capabilities & MDO_CAPABILITY_LOG) != 0u
        ? MdoModulesHostLog : NULL;
    pGeneration->HostCore.MonotonicMicroseconds =
        (pGeneration->Capabilities & MDO_CAPABILITY_CLOCK) != 0u
        ? MdoModulesHostClock : NULL;
    pGeneration->HostCore.UnixMicroseconds =
        (pGeneration->Capabilities & MDO_CAPABILITY_CLOCK) != 0u
        ? MdoModulesHostUnix : NULL;
    pGeneration->HostCore.CancelRequested = MdoModulesHostCancelled;
    pGeneration->HostServices.Size = sizeof(pGeneration->HostServices);
    pGeneration->HostServices.AbiVersion = MDO_MODULE_ABI_VERSION;
    pGeneration->HostServices.GrantedCapabilities =
        pGeneration->Capabilities;
    pGeneration->HostServices.Core = &pGeneration->HostCore;
    pGeneration->Application.Size=sizeof(pGeneration->Application);pGeneration->Application.Version=MDO_SDK_VERSION;
    pGeneration->Application.Api=g_MdoModuleApplication;pGeneration->Application.ExtensionId=pGeneration->Id;
    pGeneration->Application.InvocationId="";pGeneration->Application.DeviceId="local";
    pGeneration->Application.ProjectId="";pGeneration->Application.SessionId="";
    pGeneration->Application.RunId="";pGeneration->Application.Workspace="";
    pGeneration->Application.Origin=MDO_ORIGIN_EXTENSION;
    pGeneration->Application.ExtensionKind=MdoExtensionText(pGeneration->Directory,"kind",32);
    pGeneration->Application.DirectoryId=MdoExtensionText(pGeneration->Directory,"directory_id",96);
    pGeneration->Application.ExtensionRoot=pGeneration->DirectoryNative;
    char SettingsWhy[512]={0};cstr SettingsRef=MdoExtensionText(pGeneration->Directory,"id",192);
    pGeneration->ExtensionSettings=SettingsRef?MdoExtensionSettingsSnapshot(SettingsRef,true,SettingsWhy):xrtValueObject();
    pGeneration->Application.ExtensionSettings=pGeneration->ExtensionSettings;
    pGeneration->HostServices.Application=&pGeneration->Application;
    return true;
}

static mdo_result MdoModulesRegisterShippedTool(const mdo_host_services_v1* Host,
    const mdo_registrar_v1* Registrar, void** Data, char* Error, size_t Capacity)
{
    (void)Data;
    return Registrar->AddBuiltinTool(Registrar->Context,
        Host->Application->DirectoryId, Error, Capacity);
}

/* Recognize only the exact checked-in registration declaration. A custom
 * file, even in a tool with the same ID, follows the normal C entry path. */
static cstr MdoModulesShippedTool(const MdoModuleSource* Source,
    const char* Text, size_t Size)
{
    if ( Source->Plugin || Source->Kind != MDO_MODULE_TOOLS ) return NULL;
    cstr Origin = MdoExtensionText(Source->Directory, "source", 16);
    cstr Id = MdoExtensionText(Source->Directory, "directory_id", 96);
    if ( !Origin || strcmp(Origin, "builtin") || !Id || !MdoBuiltinToolFind(Id) )
        return NULL;
    char Expected[180];
    int Length = snprintf(Expected, sizeof(Expected),
        "#include \"mdo/builtin_tool.h\"\n\nMDO_BUILTIN_TOOL(\"%s\")\n", Id);
    if ( Length < 0 || (size_t)Length >= sizeof(Expected) ) return NULL;
    size_t At = 0;
    for ( size_t I = 0; I < Size; ++I ) {
        if ( Text[I] == '\r' && I + 1u < Size && Text[I + 1u] == '\n' ) continue;
        if ( At == (size_t)Length || Text[I] != Expected[At++] ) return NULL;
    }
    return At == (size_t)Length ? Id : NULL;
}

static MdoModuleGeneration* MdoModulesCompile(const MdoModuleSource* pSource,
    uint64 Generation, const void* pHeader, size_t iHeader,
    mdo_module_register_v1* pRegister, MdoModuleDiagnostics* pDiagnostics)
{
    MdoModuleGeneration* pGeneration = NULL;
    mdo_module_entry_v1 Entry;
    const mdo_module_v1* pModule;
    xs_tcc_config Config;
    xerror* pTccError = NULL;
    bytes pBytes = NULL;
    size_t iBytes = 0u;
    char sError[MDO_MODULE_ERROR_LIMIT];
    char BuiltinId[112], BuiltinDescription[124];
    mdo_module_v1 Builtin = {.Size = sizeof(mdo_module_v1), .AbiVersion = MDO_MODULE_ABI_VERSION};
    union {
        void* Pointer;
        mdo_module_entry_v1 Function;
    } EntryCast;

    *pRegister = NULL;
    pBytes = xrtVfsReadAllLimit(MdoHomeApplicationVfs(), pSource->VirtualPath,
        MDO_MODULE_SOURCE_LIMIT, &iBytes);
    if ( pBytes == NULL || MdoModulesContainsZero(pBytes, iBytes) ) {
        const xerror* pError = xrtGetError();
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_READ, pSource->VirtualPath, NULL,
            pError != NULL ? xrtErrorMessage(pError) :
            "module source cannot be read or contains an embedded NUL byte");
        xrtFree(pBytes);
        return NULL;
    }
    pGeneration = (MdoModuleGeneration*)xrtCalloc(1u,
        sizeof(*pGeneration));
    if ( pGeneration == NULL ) goto memory_failed;
    xrtAtomic32Init(&pGeneration->Refs, 1u);
    pGeneration->Generation = Generation;
    pGeneration->Kind = pSource->Kind;
    pGeneration->External = pSource->External;
    pGeneration->PluginEntry = pSource->Plugin != NULL;
    pGeneration->SourcePath = xrtStrDup(pSource->VirtualPath);
    if(pSource->Directory){
        pGeneration->Directory=xrtValueClone(pSource->Directory);
        pGeneration->DirectoryNative=MdoHomeExternalPath(MdoExtensionText(pSource->Directory,"root",MDO_EXTENSION_PATH_BYTES));
        cstr Kind=MdoExtensionText(pSource->Directory,"kind",32),Id=MdoExtensionText(pSource->Directory,"directory_id",96);
        if(pSource->Plugin&&!MdoExtensionsRuntimeCheck(MdoExtensionText(pSource->Directory,"id",MDO_EXTENSION_REF_BYTES),NULL,"global",NULL,false,sError))goto memory_failed;
        pGeneration->DirectoryLease=MdoExtensionsAcquire(Kind,Id,sError);
        if(!pGeneration->Directory||!pGeneration->DirectoryNative||!pGeneration->DirectoryLease||!MdoExtensionsFingerprint(Kind,Id,pGeneration->DirectoryDigest,NULL,sError))goto memory_failed;
        /* Bind the entry snapshot to the pinned directory fingerprint too. */
        size_t FreshSize=0;bytes Fresh=xrtVfsReadAllLimit(MdoHomeApplicationVfs(),pSource->VirtualPath,MDO_MODULE_SOURCE_LIMIT,&FreshSize);
        if(!Fresh||MdoModulesContainsZero(Fresh,FreshSize)){xrtFree(Fresh);goto memory_failed;}
        xrtFree(pBytes);pBytes=Fresh;iBytes=FreshSize;
    }
    if ( pGeneration->SourcePath == NULL ||
         !MdoExtensionHashBytes(pBytes,iBytes,pGeneration->SourceRevision) ||
         !MdoModulesSourceHash(pSource->VirtualPath, pBytes, iBytes,
            pHeader, iHeader,pGeneration->DirectoryDigest, pGeneration->SourceHash) ) goto memory_failed;

    cstr ToolId = MdoModulesShippedTool(pSource, (const char*)pBytes, iBytes);
    if ( ToolId ) {
        snprintf(BuiltinId, sizeof(BuiltinId), "mdo.builtin.%s", ToolId);
        snprintf(BuiltinDescription, sizeof(BuiltinDescription), "Host tool extension: %s", ToolId);
        Builtin.Id = BuiltinId;
        Builtin.Name = ToolId;
        Builtin.Description = BuiltinDescription;
        Builtin.Version = "1.0.0";
        Builtin.Register = MdoModulesRegisterShippedTool;
    } else {
        xsTccConfigInit(&Config);
        Config.ApplicationVfs = MdoHomeApplicationVfs();
        Config.ApplicationRoot = MdoHomeApplicationRoot();
        Config.Flags = 0; /* Trusted native extensions may use the public xs/xrt SDK. */
        pGeneration->Tcc = xsCreateTCCEx(&Config, &pTccError);
        if ( pGeneration->Tcc == NULL ) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_COMPILE, pSource->VirtualPath,
                pGeneration->SourceHash,
                pTccError != NULL ? xrtErrorMessage(pTccError) :
                "restricted TCC state creation failed");
            xrtErrorFree(pTccError);
            xrtFree(pBytes);
            MdoModulesGenerationRelease(pGeneration);
            return NULL;
        }
        xrtErrorFree(pTccError);
        if(g_MdoModuleApplication&&g_MdoModuleApplication->BindNative&&!g_MdoModuleApplication->BindNative(pGeneration->Tcc)){
            xrtFree(pBytes);MdoModulesGenerationRelease(pGeneration);return NULL;
        }
        tcc_set_error_func(pGeneration->Tcc, pGeneration, MdoModulesTccError);
        if ( tcc_set_options(pGeneration->Tcc, MDO_MODULE_COMPILE_OPTIONS) < 0 ||
             tcc_add_quote_include_path(pGeneration->Tcc,
                "/app/generated/module-sdk") < 0 ||
             tcc_add_include_path(pGeneration->Tcc,"/app/generated/module-sdk") < 0 ) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_COMPILE, pSource->VirtualPath,
                pGeneration->SourceHash,
                pGeneration->CompilerLog[0] != '\0' ? pGeneration->CompilerLog :
                "module compiler configuration failed");
            xrtFree(pBytes);
            MdoModulesGenerationRelease(pGeneration);
            return NULL;
        }
        if(pSource->Directory){
            char* Root=xrtFormat("/app/default-home/%s",MdoExtensionText(pSource->Directory,"root",MDO_EXTENSION_PATH_BYTES));
            char* Parent=xrtPathParent(pSource->VirtualPath);
            bool Includes=Root&&Parent&&tcc_add_quote_include_path(pGeneration->Tcc,Parent)>=0&&tcc_add_quote_include_path(pGeneration->Tcc,Root)>=0&&tcc_add_include_path(pGeneration->Tcc,Root)>=0;
            xrtFree(Root);xrtFree(Parent);if(!Includes){xrtFree(pBytes);MdoModulesGenerationRelease(pGeneration);return NULL;}
        }
        tcc_define_symbol(pGeneration->Tcc, "MDO_MODULE_BUILD", "1");
        if(pSource->Plugin){char* Parent=xrtPathParent(pSource->VirtualPath);bool Ok=Parent&&tcc_add_quote_include_path(pGeneration->Tcc,Parent)>=0;xrtFree(Parent);if(!Ok){xrtFree(pBytes);MdoModulesGenerationRelease(pGeneration);return NULL;}
            cstr Physical=MdoExtensionText(pSource->Plugin,"id",96),Version=MdoExtensionText(pSource->Plugin,"version",128);char* Qualified=Physical?xrtFormat("plugin.%s",Physical):NULL;
            xvalue* IdValue=Qualified?xrtValueString(xrtStrView(Qualified)):NULL,*VersionValue=xrtValueString(xrtStrView(Version&&Version[0]?Version:"0"));char* IdLiteral=IdValue?xrtJsonStringify(IdValue,false,NULL):NULL,*VersionLiteral=VersionValue?xrtJsonStringify(VersionValue,false,NULL):NULL;
            bool Literals=IdLiteral&&VersionLiteral;if(Literals){tcc_define_symbol(pGeneration->Tcc,"MDO_PLUGIN_ID",IdLiteral);tcc_define_symbol(pGeneration->Tcc,"MDO_PLUGIN_VERSION",VersionLiteral);}xrtValueRelease(IdValue);xrtValueRelease(VersionValue);xrtFree(Qualified);xrtFree(IdLiteral);xrtFree(VersionLiteral);
            if(!Literals){xrtFree(pBytes);MdoModulesGenerationRelease(pGeneration);return NULL;}}
        if ( tcc_compile_string(pGeneration->Tcc, (const char*)pBytes) < 0 ||
             tcc_relocate(pGeneration->Tcc) < 0 ) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_COMPILE, pSource->VirtualPath,
                pGeneration->SourceHash,
                pGeneration->CompilerLog[0] != '\0' ? pGeneration->CompilerLog :
                "module compilation or relocation failed");
            xrtFree(pBytes);
            MdoModulesGenerationRelease(pGeneration);
            return NULL;
        }
    }
    xrtFree(pBytes);
    if(pSource->Directory){char Current[65];cstr Kind=MdoExtensionText(pSource->Directory,"kind",32),Id=MdoExtensionText(pSource->Directory,"directory_id",96);
        if(!MdoExtensionsFingerprint(Kind,Id,Current,NULL,sError)||strcmp(Current,pGeneration->DirectoryDigest)){
            MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_COMPILE,pSource->VirtualPath,pGeneration->SourceHash,"Extension directory changed during loading");MdoModulesGenerationRelease(pGeneration);return NULL;}}
    pModule = &Builtin;
    if ( !ToolId ) {
        EntryCast.Pointer = tcc_get_symbol(pGeneration->Tcc, MDO_MODULE_ENTRY_SYMBOL);
        Entry = EntryCast.Function;
        pModule = Entry ? Entry() : NULL;
    }
    if ( pModule == NULL ) {
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_ENTRY, pSource->VirtualPath,
            pGeneration->SourceHash,
            "module does not export a valid mdoModuleEntry");
        MdoModulesGenerationRelease(pGeneration);
        return NULL;
    }
    memset(sError, 0, sizeof(sError));
    if ( !MdoModulesCopyDescriptor(pGeneration, pModule, sError,
            sizeof(sError)) ) {
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_VALIDATE, pSource->VirtualPath,
            pGeneration->SourceHash, sError);
        MdoModulesGenerationRelease(pGeneration);
        return NULL;
    }
    *pRegister = pModule->Register;
    if(pSource->Plugin){
        char Expected[128];snprintf(Expected,sizeof(Expected),"plugin.%s",MdoExtensionText(pSource->Plugin,"id",96));
        if(strcmp(Expected,pGeneration->Id)){MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,pSource->VirtualPath,pGeneration->SourceHash,"Plugin native module ID must be plugin.<plugin-id>");MdoModulesGenerationRelease(pGeneration);return NULL;}
        const xvalue* Requires=xrtValueObjectGet(pSource->Plugin,XRT_STR_LITERAL("requires"));
        xvalue* Native=MdoApplicationPluginNativeSources();
        for(size_t I=0;I<xrtValueCount(Requires);I++){
            cstr Id=MdoExtensionText(xrtValueArrayGet(Requires,I),"id",96);bool IsNative=false;
            for(size_t J=0;J<xrtValueCount(Native);J++)if(!strcmp(Id,MdoExtensionText(xrtValueArrayGet(Native,J),"id",96)))IsNative=true;
            if(!IsNative)continue;
            snprintf(Expected,sizeof(Expected),"plugin.%s",Id);
            bool Found=false;
            for(size_t J=0;J<pGeneration->DependencyCount;J++)if(!strcmp(Expected,pGeneration->Dependencies[J]))Found=true;
            if(Found)continue;
            char** Next=pGeneration->DependencyCount<64?xrtRealloc(pGeneration->Dependencies,(pGeneration->DependencyCount+1)*sizeof(char*)):NULL;
            if(!Next){xrtValueRelease(Native);MdoModulesGenerationRelease(pGeneration);return NULL;}pGeneration->Dependencies=Next;
            char* Copy=xrtStrDup(Expected);if(!Copy){xrtValueRelease(Native);MdoModulesGenerationRelease(pGeneration);return NULL;}Next[pGeneration->DependencyCount++]=Copy;
        }xrtValueRelease(Native);
    }
    return pGeneration;

memory_failed:
    (void)MdoModulesDiagnosticAdd(pDiagnostics,
        MDO_MODULE_DIAGNOSTIC_READ, pSource->VirtualPath,
        pGeneration != NULL ? pGeneration->SourceHash : NULL,
        "failed to allocate module source state");
    xrtFree(pBytes);
    MdoModulesGenerationRelease(pGeneration);
    return NULL;
}

static bool MdoModulesSchemaValid(cstr Json)
{
    xvalue* pValue;
    bool bValid;
    size_t iLength = 0u;
    if ( Json == NULL || Json[0] == '\0' ) return false;
    while ( iLength <= MDO_MODULE_SCHEMA_LIMIT && Json[iLength] != '\0' )
        iLength++;
    if ( iLength > MDO_MODULE_SCHEMA_LIMIT ) return false;
    pValue = xrtJsonParse((xstrview){ Json, iLength });
    bValid = pValue != NULL && xrtValueType(pValue) == XVALUE_OBJECT;
    if ( pValue != NULL ) xrtValueRelease(pValue);
    if ( !bValid ) xrtClearError();
    return bValid;
}

static bool MdoModulesToolCopy(MdoModuleGeneration* pGeneration,
    MdoModuleToolBinding* pTarget, const mdo_tool_v1* pTool,
    char* Error, size_t ErrorCapacity)
{
    mdo_tool_effects uMutating;

    memset(pTarget, 0, sizeof(*pTarget));
    if ( pTool == NULL || pTool->Size < sizeof(*pTool) ||
         pTool->AbiVersion != MDO_MODULE_ABI_VERSION ||
         !MdoModulesIdValid(pTool->Id) ||
         pTool->Effects == 0u ||
         (pTool->Effects & ~MDO_TOOL_EFFECT_ALL) != 0u ||
         (pTool->Flags & ~MDO_TOOL_FLAGS_V1) != 0u ||
         pTool->Execute == NULL || !MdoModulesSchemaValid(pTool->ParametersJson) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "invalid tool descriptor, schema, effects, or ABI version");
        return false;
    }
    uMutating = pTool->Effects & ~((mdo_tool_effects)MDO_TOOL_EFFECT_READ);
    if ( uMutating != 0u && pTool->DescribePermissions == NULL &&
         (!MdoModulesOneBit(uMutating) || pTool->PermissionResource == NULL ||
          pTool->PermissionResource[0] == '\0') ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "mutating tool requires permission discovery or one constant resource");
        return false;
    }
    if ( uMutating == 0u && pTool->PermissionResource != NULL &&
         pTool->PermissionResource[0] != '\0' ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "read-only tool must not declare a mutating permission resource");
        return false;
    }
    if ( !MdoModulesStringCopy(&pTarget->Id, pTool->Id,
            MDO_MODULE_ID_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->Name, pTool->Name,
            MDO_MODULE_NAME_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->Description, pTool->Description,
            MDO_MODULE_DESCRIPTION_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->ParametersJson,
            pTool->ParametersJson, MDO_MODULE_SCHEMA_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->PermissionResource,
            pTool->PermissionResource, MDO_MODULE_DESCRIPTION_LIMIT, false) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "tool descriptor exceeds a string or memory limit");
        MdoModulesToolUnit(pTarget);
        return false;
    }
    if ( pTool->SerialGroup != NULL && pTool->SerialGroup[0] != '\0' ) {
        if ( !MdoModulesStringCopy(&pTarget->SerialGroup,
                pTool->SerialGroup, MDO_MODULE_ID_LIMIT, true) ) {
            MdoModulesCopyError(Error, ErrorCapacity,
                "tool serial group exceeds a string or memory limit");
            MdoModulesToolUnit(pTarget);
            return false;
        }
    } else if ( (pTool->Flags & MDO_TOOL_PARALLEL_SAFE) == 0u ) {
        pTarget->SerialGroup = xrtStrDup(pGeneration->Id);
        if ( pTarget->SerialGroup == NULL ) {
            MdoModulesCopyError(Error, ErrorCapacity,
                "failed to copy the default module serial group");
            MdoModulesToolUnit(pTarget);
            return false;
        }
    }
    pTarget->Owner = pGeneration;
    pTarget->Effects = pTool->Effects;
    pTarget->Flags = pTool->Flags;
    pTarget->MaxResultBytes = pTool->MaxResultBytes;
    pTarget->UserData = pTool->UserData;
    pTarget->DescribePermissions = pTool->DescribePermissions;
    pTarget->Execute = pTool->Execute;
    pTarget->Cancel = pTool->Cancel;
    return true;
}

static bool MdoModulesAgentCopy(MdoModuleGeneration* pGeneration,
    MdoModuleAgentBinding* pTarget, const mdo_agent_v1* pAgent,
    char* Error, size_t ErrorCapacity)
{
    mdo_agent_flags uRoles;

    memset(pTarget, 0, sizeof(*pTarget));
    if ( pAgent == NULL || pAgent->Size < offsetof(mdo_agent_v1, ConfigurationJson) ||
         pAgent->AbiVersion != MDO_MODULE_ABI_VERSION ||
         !MdoModulesIdValid(pAgent->Id) ||
         (pAgent->Flags & ~MDO_AGENT_FLAGS_V1) != 0u ||
         (pAgent->AllowedEffects & ~MDO_TOOL_EFFECT_ALL) != 0u ||
         ((pAgent->Acquire != NULL) != (pAgent->Release != NULL)) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "invalid Agent descriptor, effects, lifecycle, or ABI version");
        return false;
    }
    uRoles = pAgent->Flags & (MDO_AGENT_MAIN | MDO_AGENT_SUBAGENT);
    if (!uRoles) {
        MdoModulesCopyError(Error, ErrorCapacity,"Agent requires a primary or subagent mode");
        return false;
    }
    const char* Configuration = pAgent->Size >= offsetof(mdo_agent_v1, Program) ? pAgent->ConfigurationJson : NULL;
    if (Configuration) {
        cstr Root=MdoExtensionText(pGeneration->Directory,"root",MDO_EXTENSION_PATH_BYTES),Alias=MdoExtensionText(pGeneration->Directory,"alias",64);
        xvalue* Parsed=!pGeneration->Profile&&Root&&Alias?
            MdoAgentConfigResolveAt(Alias,Configuration,(uRoles&MDO_AGENT_MAIN)!=0,Root,Error,ErrorCapacity):xrtJsonParse(xrtStrView(Configuration));
        bool Valid=Parsed&&MdoAgentConfigValidate(Parsed,Error,ErrorCapacity);
        char* Resolved=Valid?xrtJsonStringify(Parsed,false,NULL):NULL;xrtValueRelease(Parsed);
        bool Copied=Resolved&&MdoModulesStringCopy(&pTarget->ConfigurationJson,Resolved,MDO_MODULE_PROMPT_LIMIT,false);xrtFree(Resolved);if(!Copied)return false;
    }
    if ( !MdoModulesStringCopy(&pTarget->Id, pAgent->Id,
            MDO_MODULE_ID_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->Name, pAgent->Name,
            MDO_MODULE_NAME_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->Description, pAgent->Description,
            MDO_MODULE_DESCRIPTION_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->Model, pAgent->Model,
            MDO_MODULE_NAME_LIMIT, false) ||
         !MdoModulesStringCopy(&pTarget->ReasoningEffort,
            pAgent->ReasoningEffort, MDO_MODULE_NAME_LIMIT, false) ||
         !MdoModulesStringCopy(&pTarget->SystemPrompt, pAgent->SystemPrompt,
            MDO_MODULE_PROMPT_LIMIT, true) ||
         !MdoModulesStringCopy(&pTarget->PermissionProfile,
            pAgent->PermissionProfile, MDO_MODULE_NAME_LIMIT, false) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "Agent descriptor exceeds a string or memory limit");
        MdoModulesAgentUnit(pTarget);
        return false;
    }
    if ( !MdoModulesCopyStringArray(&pTarget->Tools, pAgent->ToolCount,
            pAgent->Tools, MDO_MODULE_AGENT_TOOL_LIMIT,
            MDO_MODULE_ID_LIMIT, false) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "Agent tool list exceeds a count, string, or memory limit");
        MdoModulesAgentUnit(pTarget);
        return false;
    }
    pTarget->ToolCount = pAgent->ToolCount;
    /* C descriptors and configuration files share the compact built-in IDs. */
    for(size_t i=0;i<pAgent->ToolCount;i++) {
        cstr Canonical=MdoBuiltinToolCanonicalId(pTarget->Tools[i]);
        if(strcmp(Canonical,pTarget->Tools[i])) {
            char* Copy=xrtStrDup(Canonical);
            if(!Copy){MdoModulesAgentUnit(pTarget);return false;}
            xrtFree(pTarget->Tools[i]);pTarget->Tools[i]=Copy;
        }
    }
    {
        size_t i;
        for ( i = 0u; i < pTarget->ToolCount; ++i ) {
            size_t j;
            for ( j = 0u; j < i; ++j ) {
                if ( strcmp(pTarget->Tools[i], pTarget->Tools[j]) == 0 ) {
                    MdoModulesCopyError(Error, ErrorCapacity,
                        "Agent tool list contains a duplicate ID");
                    MdoModulesAgentUnit(pTarget);
                    return false;
                }
            }
        }
    }
    if ( !MdoModulesCopyStringArray(&pTarget->Skills, pAgent->SkillCount,
            pAgent->Skills, MDO_MODULE_AGENT_SKILL_LIMIT,
            MDO_MODULE_ID_LIMIT, true) ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "Agent skill list exceeds a count, string, or memory limit");
        MdoModulesAgentUnit(pTarget);
        return false;
    }
    pTarget->SkillCount = pAgent->SkillCount;
    {
        size_t i;
        for ( i = 0u; i < pTarget->SkillCount; ++i ) {
            size_t j;
            for ( j = 0u; j < i; ++j ) {
                if ( strcmp(pTarget->Skills[i], pTarget->Skills[j]) == 0 ) {
                    MdoModulesCopyError(Error, ErrorCapacity,
                        "Agent skill list contains a duplicate ID");
                    MdoModulesAgentUnit(pTarget);
                    return false;
                }
            }
        }
    }
    if(pAgent->Size>=sizeof(*pAgent) && pAgent->Program){
        if(pAgent->Program->Size<sizeof(mdo_agent_program_v1) || pAgent->Program->AbiVersion!=MDO_MODULE_ABI_VERSION){
            MdoModulesCopyError(Error,ErrorCapacity,"invalid Agent program ABI");MdoModulesAgentUnit(pTarget);return false;
        }
        pTarget->Program=*pAgent->Program;
    }
    pTarget->Owner = pGeneration;
    pTarget->ContextWindowTokens = pAgent->ContextWindowTokens;
    pTarget->MaxInputTokens = pAgent->MaxInputTokens;
    pTarget->MaxOutputTokens = pAgent->MaxOutputTokens;
    pTarget->MaxTurns = pAgent->MaxTurns;
    pTarget->TimeoutMilliseconds = pAgent->TimeoutMilliseconds;
    pTarget->MaxFinalBytes = pAgent->MaxFinalBytes;
    pTarget->AllowedEffects = pAgent->AllowedEffects;
    pTarget->MaxDepth = pAgent->MaxDepth;
    pTarget->Flags = pAgent->Flags;
    pTarget->UserData = pAgent->UserData;
    pTarget->Acquire = pAgent->Acquire;
    pTarget->Release = pAgent->Release;
    return true;
}

static bool MdoModulesAppendTool(MdoModuleGeneration* Generation,
    MdoModuleToolBinding* Tool, char* Error, size_t ErrorCapacity)
{
    for ( size_t I = 0u; I < Generation->ToolCount; ++I ) {
        if ( !strcmp(Generation->Tools[I].Id, Tool->Id) ) {
            MdoModulesCopyError(Error, ErrorCapacity, "module registered a duplicate tool ID");
            MdoModulesToolUnit(Tool);
            return false;
        }
    }
    if ( !MdoModulesGrow((void**)&Generation->Tools, &Generation->ToolCapacity,
            Generation->ToolCount + 1u, sizeof(*Generation->Tools), MDO_MODULE_TOOL_LIMIT) ) {
        MdoModulesCopyError(Error, ErrorCapacity, "module tool count or memory limit was exceeded");
        MdoModulesToolUnit(Tool);
        return false;
    }
    Generation->Tools[Generation->ToolCount++] = *Tool;
    return true;
}

static mdo_result MdoModulesRegistrarAddBuiltinTool(void* Context,
    const char* Id, char* Error, size_t ErrorCapacity)
{
    MdoModuleRegistrarContext* Registrar = Context;
    MdoModuleToolBinding Tool = {0};
    const MdoBuiltinTool* Builtin = Id ? MdoBuiltinToolFind(Id) : NULL;
    if ( !Registrar || !Registrar->Generation || Registrar->Failed ) return MDO_RESULT_ERROR;
    if ( Registrar->Generation->Kind != MDO_MODULE_TOOLS || !Builtin ) {
        MdoModulesCopyError(Error, ErrorCapacity, "bind a known host tool from a tool extension");
        goto failed;
    }
    Tool.Owner = Registrar->Generation;
    Tool.Builtin = true;
    Tool.Effects = (mdo_tool_effects)Builtin->Effects;
    if ( !MdoModulesStringCopy(&Tool.Id, Id, MDO_MODULE_ID_LIMIT, true) ||
         !MdoModulesStringCopy(&Tool.Name, Id, MDO_MODULE_NAME_LIMIT, true) ||
         !MdoModulesStringCopy(&Tool.Description, Builtin->Description, MDO_MODULE_DESCRIPTION_LIMIT, true) ) {
        MdoModulesToolUnit(&Tool);
        MdoModulesCopyError(Error, ErrorCapacity, "cannot retain host tool binding");
        goto failed;
    }
    if ( !MdoModulesAppendTool(Registrar->Generation, &Tool, Error, ErrorCapacity) ) goto failed;
    return MDO_RESULT_OK;
failed:
    Registrar->Failed = true;
    MdoModulesCopyError(Registrar->Message, sizeof(Registrar->Message),
        Error && Error[0] ? Error : "host tool registration failed");
    return MDO_RESULT_ERROR;
}

static mdo_result MdoModulesRegistrarAddTool(void* pContext,
    const mdo_tool_v1* pTool, char* Error, size_t ErrorCapacity)
{
    MdoModuleRegistrarContext* pRegistrar =
        (MdoModuleRegistrarContext*)pContext;
    MdoModuleGeneration* pGeneration;
    MdoModuleToolBinding Tool;

    if ( pRegistrar == NULL || pRegistrar->Generation == NULL ||
         pRegistrar->Failed ) return MDO_RESULT_ERROR;
    pGeneration = pRegistrar->Generation;
    if ( pGeneration->Kind != MDO_MODULE_TOOLS ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "this module directory cannot register tools");
        goto failed;
    }
    if ( !MdoModulesToolCopy(pGeneration, &Tool, pTool,
            Error, ErrorCapacity) ) goto failed;
    if ( !MdoModulesAppendTool(pGeneration, &Tool, Error, ErrorCapacity) ) goto failed;
    return MDO_RESULT_OK;

failed:
    pRegistrar->Failed = true;
    MdoModulesCopyError(pRegistrar->Message, sizeof(pRegistrar->Message),
        Error != NULL && Error[0] != '\0' ? Error :
        "module tool registration failed");
    return MDO_RESULT_ERROR;
}

static mdo_result MdoModulesRegistrarAddToolPolicy(void* Context,
    const mdo_tool_context_policy_v1* Policy,char* Error,size_t Capacity)
{
    MdoModuleRegistrarContext* R=Context;
    if(!R || !R->Generation || R->Failed)return MDO_RESULT_ERROR;
    if(Policy && Policy->Size>=sizeof(*Policy) && Policy->AbiVersion==MDO_MODULE_ABI_VERSION &&
       Policy->ToolId && (unsigned)Policy->Strategy<=MDO_CONTEXT_CUSTOM &&
       Policy->KeepRecent<=256 && Policy->CompactAfterTokens<=1000000 && Policy->Importance<=100){
        for(size_t I=0;I<R->Generation->ToolCount;I++){
            MdoModuleToolBinding* Tool=&R->Generation->Tools[I];
            if(strcmp(Tool->Id,Policy->ToolId))continue;
            if(Tool->Builtin || Tool->History.Size)break;
            Tool->History=*Policy;
            Tool->History.ToolId=Tool->Id;
            return MDO_RESULT_OK;
        }
    }
    R->Failed=true;
    MdoModulesCopyError(R->Message,sizeof(R->Message),"invalid, duplicate or unowned tool context policy");
    MdoModulesCopyError(Error,Capacity,R->Message);
    return MDO_RESULT_ERROR;
}

static mdo_result MdoModulesRegistrarAddAgent(void* pContext,
    const mdo_agent_v1* pAgent, char* Error, size_t ErrorCapacity)
{
    MdoModuleRegistrarContext* pRegistrar =
        (MdoModuleRegistrarContext*)pContext;
    MdoModuleGeneration* pGeneration;
    MdoModuleAgentBinding Agent;
    size_t i;

    if ( pRegistrar == NULL || pRegistrar->Generation == NULL ||
         pRegistrar->Failed ) return MDO_RESULT_ERROR;
    pGeneration = pRegistrar->Generation;
    if ( pGeneration->Kind == MDO_MODULE_TOOLS && !pGeneration->PluginEntry ) {
        MdoModulesCopyError(Error, ErrorCapacity,
            "this module directory cannot register Agents");
        goto failed;
    }
    if ( !MdoModulesAgentCopy(pGeneration, &Agent, pAgent,
            Error, ErrorCapacity) ) goto failed;
    for ( i = 0u; i < pGeneration->AgentCount; ++i ) {
        if ( strcmp(pGeneration->Agents[i].Id, Agent.Id) == 0 ) {
            MdoModulesAgentUnit(&Agent);
            MdoModulesCopyError(Error, ErrorCapacity,
                "module registered a duplicate Agent ID");
            goto failed;
        }
    }
    if ( !MdoModulesGrow((void**)&pGeneration->Agents,
            &pGeneration->AgentCapacity, pGeneration->AgentCount + 1u,
            sizeof(*pGeneration->Agents), MDO_MODULE_AGENT_LIMIT) ) {
        MdoModulesAgentUnit(&Agent);
        MdoModulesCopyError(Error, ErrorCapacity,
            "module Agent count or memory limit was exceeded");
        goto failed;
    }
    pGeneration->Agents[pGeneration->AgentCount++] = Agent;
    return MDO_RESULT_OK;

failed:
    pRegistrar->Failed = true;
    MdoModulesCopyError(pRegistrar->Message, sizeof(pRegistrar->Message),
        Error != NULL && Error[0] != '\0' ? Error :
        "module Agent registration failed");
    return MDO_RESULT_ERROR;
}

#include "application.inc.c"
#include "prompts.inc.c"

static bool MdoModulesRegister(MdoModuleGeneration* pGeneration,
    mdo_module_register_v1 Register, MdoModuleDiagnostics* pDiagnostics)
{
    MdoModuleRegistrarContext Context;
    mdo_registrar_v1 Registrar;
    mdo_result Result;
    char sError[MDO_MODULE_ERROR_LIMIT];

    memset(&Context, 0, sizeof(Context));
    Context.Generation = pGeneration;
    memset(&Registrar, 0, sizeof(Registrar));
    Registrar.Size = sizeof(Registrar);
    Registrar.AbiVersion = MDO_MODULE_ABI_VERSION;
    Registrar.Context = &Context;
    Registrar.AddTool = MdoModulesRegistrarAddTool;
    Registrar.AddAgent = MdoModulesRegistrarAddAgent;
    Registrar.AddService = MdoModulesRegistrarAddService;
    Registrar.AddHook = MdoModulesRegistrarAddHook;
    Registrar.AddLifecycle = MdoModulesRegistrarAddLifecycle;
    Registrar.AddBuiltinTool = MdoModulesRegistrarAddBuiltinTool;
    Registrar.AddPromptContribution = MdoModulesRegistrarAddPrompt;
    Registrar.AddToolContextPolicy = MdoModulesRegistrarAddToolPolicy;
    memset(sError, 0, sizeof(sError));
    Result = Register(&pGeneration->HostServices, &Registrar,
        &pGeneration->ModuleData, sError, sizeof(sError));
    pGeneration->UnregisterReady = Result == MDO_RESULT_OK ||
        pGeneration->ModuleData != NULL;
    const xvalue* Defaults=MdoAgentConfigGet(pGeneration->Directory,"tool_context");
    if(Result==MDO_RESULT_OK && !Context.Failed && Defaults){
        bool Valid=MdoAgentToolOverridesValid(Defaults);
        for(size_t I=0;Valid && I<xrtValueCount(Defaults);I++){
            xstrview Key={0};xrtValueObjectAt(Defaults,I,&Key);
            bool Own=false;
            for(size_t J=0;J<pGeneration->ToolCount;J++)
                if(!pGeneration->Tools[J].Builtin && !strcmp(pGeneration->Tools[J].Id,Key.Data))Own=true;
            if(!Own)Valid=false;
        }
        if(!Valid){
            Context.Failed=true;
            MdoModulesCopyError(Context.Message,sizeof(Context.Message),"tool_context must name owned tools with valid context policies");
        }
    }
    if ( Result != MDO_RESULT_OK || Context.Failed ) {
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_REGISTER, pGeneration->SourcePath,
            pGeneration->SourceHash,
            Context.Failed && Context.Message[0] != '\0' ? Context.Message :
            (sError[0] != '\0' ? sError : "module Register callback failed"));
        return false;
    }
    if ( !pGeneration->PluginEntry && ((pGeneration->Kind == MDO_MODULE_TOOLS &&
          pGeneration->ToolCount == 0u && pGeneration->ServiceCount==0u && pGeneration->HookCount==0u && pGeneration->LifecycleCount==0u) ||
         (pGeneration->Kind != MDO_MODULE_TOOLS &&
          pGeneration->AgentCount == 0u)) ) {
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_VALIDATE, pGeneration->SourcePath,
            pGeneration->SourceHash,
            "module registered no descriptor for its source directory");
        return false;
    }
    return true;
}

static size_t MdoModulesFindModule(const MdoModuleCatalog* pCatalog,
    cstr Id)
{
    size_t i;
    for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
        if ( pCatalog->Modules[i] != NULL &&
             strcmp(pCatalog->Modules[i]->Id, Id) == 0 ) return i;
    }
    return SIZE_MAX;
}

static bool MdoModulesRegistrationOrder(const MdoModuleCatalog* pCatalog,
    size_t* pOrder, MdoModuleDiagnostics* pDiagnostics)
{
    bool pDone[MDO_MODULE_COUNT_LIMIT];
    size_t i;
    size_t iOut = 0u;

    memset(pDone, 0, sizeof(pDone));
    for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
        size_t j;
        MdoModuleGeneration* pModule = pCatalog->Modules[i];
        for ( j = 0u; j < i; ++j ) {
            if ( strcmp(pCatalog->Modules[j]->Id, pModule->Id) == 0 ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE, pModule->SourcePath,
                    pModule->SourceHash, "duplicate module ID");
                return false;
            }
        }
        for ( j = 0u; j < pModule->DependencyCount; ++j ) {
            if ( MdoModulesFindModule(pCatalog,
                    pModule->Dependencies[j]) == SIZE_MAX ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE, pModule->SourcePath,
                    pModule->SourceHash, "module dependency does not exist");
                return false;
            }
        }
    }
    while ( iOut < pCatalog->ModuleCount ) {
        bool bProgress = false;
        for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
            size_t j;
            bool bReady = true;
            if ( pDone[i] ) continue;
            for ( j = 0u; j < pCatalog->Modules[i]->DependencyCount; ++j ) {
                size_t iDependency = MdoModulesFindModule(pCatalog,
                    pCatalog->Modules[i]->Dependencies[j]);
                if ( iDependency == SIZE_MAX || !pDone[iDependency] ) {
                    bReady = false;
                    break;
                }
            }
            if ( !bReady ) continue;
            pDone[i] = true;
            pOrder[iOut++] = i;
            bProgress = true;
        }
        if ( !bProgress ) {
            for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
                if ( !pDone[i] ) {
                    (void)MdoModulesDiagnosticAdd(pDiagnostics,
                        MDO_MODULE_DIAGNOSTIC_VALIDATE,
                        pCatalog->Modules[i]->SourcePath,
                        pCatalog->Modules[i]->SourceHash,
                        "module dependency graph contains a cycle");
                    break;
                }
            }
            return false;
        }
    }
    return true;
}

static MdoModuleToolBinding* MdoModulesFindTool(
    const MdoModuleCatalog* pCatalog, cstr Id)
{
    size_t i;
    for ( i = 0u; i < pCatalog->ToolCount; ++i ) {
        if ( strcmp(pCatalog->Tools[i]->Id, Id) == 0 )
            return pCatalog->Tools[i];
    }
    return NULL;
}

static const xvalue* MdoModuleToolHistoryDefaults(const MdoModuleCatalog* Catalog,cstr Id)
{
    MdoModuleToolBinding* Tool=Catalog && Id?MdoModulesFindTool(Catalog,Id):NULL;
    if(!Tool || Tool->Builtin)return NULL;
    const xvalue* Policies=MdoAgentConfigGet(Tool->Owner->Directory,"tool_context");
    return Policies?xrtValueObjectGet(Policies,xrtStrView(Id)):NULL;
}

static const mdo_tool_context_policy_v1* MdoModuleToolPolicy(const MdoModuleCatalog* Catalog,cstr Id,cstr* Source)
{
    MdoModuleToolBinding* Tool=Catalog && Id?MdoModulesFindTool(Catalog,Id):NULL;
    if(!Tool || !Tool->History.Size)return NULL;
    if(Source)*Source=Tool->Owner->SourceHash;
    return &Tool->History;
}

static bool MdoModulesRuntimeTool(cstr Id, xwork_tool_effects* pEffects)
{
    const MdoBuiltinTool* Builtin = MdoBuiltinToolFind(Id);
    xwork_tool_catalog* pCatalog =
        xworkRuntimeToolCatalogSnapshot(g_MdoModules.Runtime);
    xwork_tool_info Info;
    bool bFound = false;
    size_t i;

    if ( Builtin != NULL ) {
        *pEffects = Builtin->Effects;
        xworkToolCatalogRelease(pCatalog);
        return true;
    }
    if ( pCatalog == NULL ) return false;
    for ( i = 0u; i < xworkToolCatalogCount(pCatalog); ++i ) {
        memset(&Info, 0, sizeof(Info));
        if ( xworkToolCatalogToolAt(pCatalog, i, &Info) &&
             Info.sSource != NULL &&
             strcmp(Info.sSource, MDO_MODULE_SOURCE) != 0 &&
             strcmp(Info.sName, Id) == 0 ) {
            *pEffects = Info.uEffects;
            bFound = true;
            break;
        }
    }
    xworkToolCatalogRelease(pCatalog);
    return bFound;
}

static bool MdoModulesValidateCatalog(MdoModuleCatalog* pCatalog,
    MdoModuleDiagnostics* pDiagnostics)
{
    size_t i;
    size_t iTool = 0u;
    size_t iAgent = 0u;

    for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
        MdoModuleGeneration* pModule = pCatalog->Modules[i];
        for(size_t a=0;a<pModule->ServiceCount;a++)for(size_t b=0;b<i;b++)for(size_t c=0;c<pCatalog->Modules[b]->ServiceCount;c++)
            if(!strcmp(pModule->Services[a].Id,pCatalog->Modules[b]->Services[c].Id)){
                (void)MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,pModule->SourcePath,pModule->SourceHash,"Duplicate application service ID across modules");return false;
            }
        if (pModule->Kind==MDO_MODULE_TOOLS && pModule->ToolCount==0u &&
            !strncmp(pModule->SourcePath,"/app/default-home/tools/",sizeof("/app/default-home/tools/")-1u)) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,pModule->SourcePath,pModule->SourceHash,
                "A managed C tool file must register at least one tool");
            return false;
        }
        if ( pModule->ToolCount > MDO_MODULE_TOOL_LIMIT - iTool ||
             pModule->AgentCount > MDO_MODULE_AGENT_LIMIT - iAgent ) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_VALIDATE, pModule->SourcePath,
                pModule->SourceHash,
                "complete module catalog exceeds a descriptor count limit");
            return false;
        }
        iTool += pModule->ToolCount;
        iAgent += pModule->AgentCount;
    }
    if ( iTool != 0u ) {
        pCatalog->Tools = (MdoModuleToolBinding**)xrtCalloc(iTool,
            sizeof(*pCatalog->Tools));
        if ( pCatalog->Tools == NULL ) return false;
    }
    if ( iAgent != 0u ) {
        pCatalog->Agents = (MdoModuleAgentBinding**)xrtCalloc(iAgent,
            sizeof(*pCatalog->Agents));
        if ( pCatalog->Agents == NULL ) return false;
    }
    for ( i = 0u; i < pCatalog->ModuleCount; ++i ) {
        size_t j;
        MdoModuleGeneration* pModule = pCatalog->Modules[i];
        for ( j = 0u; j < pModule->ToolCount; ++j )
            pCatalog->Tools[pCatalog->ToolCount++] = &pModule->Tools[j];
        for ( j = 0u; j < pModule->AgentCount; ++j )
            pCatalog->Agents[pCatalog->AgentCount++] = &pModule->Agents[j];
    }
    for ( i = 0u; i < pCatalog->ToolCount; ++i ) {
        size_t j;
        if (!pCatalog->Tools[i]->Builtin && (pCatalog->Tools[i]->Owner->PluginEntry || strncmp(pCatalog->Tools[i]->Owner->SourcePath, "/app/default-home/tools/", sizeof("/app/default-home/tools/") - 1u) == 0) &&
            MdoBuiltinToolFind(MdoBuiltinToolCanonicalId(pCatalog->Tools[i]->Id)) != NULL) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics, MDO_MODULE_DIAGNOSTIC_VALIDATE,
                pCatalog->Tools[i]->Owner->SourcePath, pCatalog->Tools[i]->Owner->SourceHash,
                "Custom tools cannot replace built-in tool IDs");
            return false;
        }
        for ( j = 0u; j < i; ++j ) {
            if ( strcmp(pCatalog->Tools[i]->Id,
                    pCatalog->Tools[j]->Id) == 0 ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE,
                    pCatalog->Tools[i]->Owner->SourcePath,
                    pCatalog->Tools[i]->Owner->SourceHash,
                    "duplicate tool ID across modules");
                return false;
            }
        }
    }
    for ( i = 0u; i < pCatalog->AgentCount; ++i ) {
        size_t j;
        MdoModuleAgentBinding* pAgent = pCatalog->Agents[i];
        for ( j = 0u; j < i; ++j ) {
            if ( strcmp(pAgent->Id, pCatalog->Agents[j]->Id) == 0 ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE,
                    pAgent->Owner->SourcePath, pAgent->Owner->SourceHash,
                    "duplicate Agent ID across modules");
                return false;
            }
        }
        for ( j = 0u; j < pAgent->ToolCount; ++j ) {
            MdoModuleToolBinding* pTool = MdoModulesFindTool(pCatalog,
                pAgent->Tools[j]);
            xwork_tool_effects uEffects = 0u;
            if ( pTool != NULL ) uEffects = (xwork_tool_effects)pTool->Effects;
            else if (strchr(pAgent->Tools[j],'*')) continue;
            else if ( !MdoModulesRuntimeTool(pAgent->Tools[j], &uEffects) ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE,
                    pAgent->Owner->SourcePath, pAgent->Owner->SourceHash,
                    "Agent references an unknown tool ID");
                return false;
            }
            if ( (uEffects & ~(xwork_tool_effects)pAgent->AllowedEffects) != 0u ) {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_VALIDATE,
                    pAgent->Owner->SourcePath, pAgent->Owner->SourceHash,
                    "Agent tool exceeds its allowed effect ceiling");
                return false;
            }
        }
    }
    return true;
}

static void MdoModulesXworkError(xwork_error* pError,
    xwork_error_code Code, cstr Message)
{
    if ( pError == NULL ) return;
    xworkErrorInit(pError);
    pError->eCode = Code;
    snprintf(pError->sMessage, sizeof(pError->sMessage), "%s",
        Message != NULL && Message[0] != '\0' ? Message :
        "module tool callback failed");
}

static xwork_result MdoModulesResult(mdo_result Result)
{
    switch ( Result ) {
    case MDO_RESULT_OK: return XWORK_RESULT_OK;
    case MDO_RESULT_CANCELLED: return XWORK_RESULT_CANCELLED;
    case MDO_RESULT_LIMIT: return XWORK_RESULT_LIMIT;
    case MDO_RESULT_TIMEOUT: return XWORK_RESULT_TIMEOUT;
    default: return XWORK_RESULT_ERROR;
    }
}

typedef struct MdoModuleCallScope {mdo_sdk_context_v1 Application;MdoApplicationInvocation Invocation;char Run[32],Project[128],Session[128],Namespace[129],MemberId[65];xvalue* Settings;} MdoModuleCallScope;
static void MdoModulesToolContext(mdo_tool_context_v1* pTarget,
    const MdoModuleToolBinding* pTool, const xwork_tool_context* pSource,MdoModuleCallScope* Scope)
{
    memset(pTarget, 0, sizeof(*pTarget));
    pTarget->Size = sizeof(*pTarget);
    pTarget->AbiVersion = MDO_MODULE_ABI_VERSION;
    pTarget->ToolId = pTool->Id;
    pTarget->ToolCallId = pSource->sToolCallId;
    pTarget->WorkspaceRoot = pSource->sWorkspaceRoot;
    pTarget->AgentTurn = pSource->uAgentTurn;
    pTarget->AgentId = pSource->uAgentId;
    pTarget->RunId = pSource->uRunId;
    pTarget->CatalogGeneration = pSource->uCatalogGeneration;
    pTarget->Deadline = pSource->uDeadline;
    pTarget->CancelToken = pSource->pCancel;
    memset(Scope,0,sizeof(*Scope));Scope->Application=pTool->Owner->Application;
    Scope->Invocation.Cancel=pSource->pCancel;Scope->Application.Opaque=&Scope->Invocation;
    Scope->Application.InvocationId=pSource->sToolCallId;Scope->Application.Workspace=pSource->sWorkspaceRoot;
    Scope->Application.Deadline=pSource->uDeadline;snprintf(Scope->Run,sizeof(Scope->Run),"%llu",(unsigned long long)pSource->uRunId);
    Scope->Application.RunId=Scope->Run;pTarget->Application=&Scope->Application;
    Scope->Application.Origin=MDO_ORIGIN_AGENT;
    if(g_MdoModules.Lock){xrtMutexLock(g_MdoModules.Lock);for(MdoModuleAgentScope* S=g_MdoModules.Scopes;S;S=S->Next)if((S->Agent&&S->Agent==pSource->pAgent)||(S->AgentId&&S->AgentId==pSource->uAgentId)){snprintf(Scope->Project,sizeof(Scope->Project),"%s",S->Project);snprintf(Scope->Session,sizeof(Scope->Session),"%s",S->Session);snprintf(Scope->Namespace,sizeof(Scope->Namespace),"%s",S->Namespace);snprintf(Scope->MemberId,sizeof(Scope->MemberId),"%s",S->MemberId);break;}xrtMutexUnlock(g_MdoModules.Lock);}
    Scope->Application.ProjectId=Scope->Project;Scope->Application.SessionId=Scope->Session;
    Scope->Application.Namespace=Scope->Namespace;Scope->Application.MemberId=Scope->MemberId;
}

static bool MdoModulesPermissionAdd(void* pContext,
    mdo_resource_kind Kind, mdo_resource_access Access, const char* Resource)
{
    return xworkPermissionResourceWriterAdd(
        (xwork_permission_resource_writer*)pContext,
        (xwork_resource_kind)Kind, (xwork_resource_access)Access, Resource);
}

#include "tool_context.inc.c"

static bool MdoModulesStaticPermission(MdoModuleToolBinding* pTool,
    xwork_permission_resource_writer* pWriter)
{
    mdo_tool_effects uEffect = pTool->Effects &
        ~((mdo_tool_effects)MDO_TOOL_EFFECT_READ);
    xwork_resource_kind Kind = XWORK_RESOURCE_NONE;
    xwork_resource_access Access = 0u;

    switch ( uEffect ) {
    case MDO_TOOL_EFFECT_WORKSPACE_WRITE:
        Kind = XWORK_RESOURCE_PATH; Access = XWORK_RESOURCE_ACCESS_WRITE; break;
    case MDO_TOOL_EFFECT_PROCESS:
        Kind = XWORK_RESOURCE_COMMAND; Access = XWORK_RESOURCE_ACCESS_EXECUTE; break;
    case MDO_TOOL_EFFECT_NETWORK:
        Kind = XWORK_RESOURCE_NETWORK; Access = XWORK_RESOURCE_ACCESS_CONNECT; break;
    case MDO_TOOL_EFFECT_EXTERNAL_SERVICE:
        Kind = XWORK_RESOURCE_EXTERNAL_SERVICE; Access = XWORK_RESOURCE_ACCESS_USE; break;
    case MDO_TOOL_EFFECT_SECRETS:
        Kind = XWORK_RESOURCE_SECRET; Access = XWORK_RESOURCE_ACCESS_USE; break;
    case MDO_TOOL_EFFECT_SCHEDULE:
        Kind = XWORK_RESOURCE_SCHEDULE; Access = XWORK_RESOURCE_ACCESS_CONTROL; break;
    case MDO_TOOL_EFFECT_AGENT_DELEGATION:
        Kind = XWORK_RESOURCE_AGENT; Access = XWORK_RESOURCE_ACCESS_CONTROL; break;
    default: return false;
    }
    return xworkPermissionResourceWriterAdd(pWriter, Kind, Access,
        pTool->PermissionResource);
}

static xwork_result MdoModulesDescribePermissions(void* pUserData,
    const xwork_tool_context* pContext, const char* ArgumentsJson,
    xwork_permission_resource_writer* pWriter, xwork_error* pError)
{
    MdoModuleToolBinding* pTool = (MdoModuleToolBinding*)pUserData;
    mdo_tool_context_v1 Context;
    MdoModuleCallScope Scope;
    mdo_permission_writer_v1 Writer;
    mdo_result Result;
    char sError[MDO_MODULE_ERROR_LIMIT];

    if ( pTool == NULL || pContext == NULL || pWriter == NULL ) {
        MdoModulesXworkError(pError, XWORK_ERROR_INVALID_ARGUMENT,
            "module permission callback received an invalid context");
        return XWORK_RESULT_ERROR;
    }
    if ( pTool->DescribePermissions == NULL ) {
        if ( MdoModulesStaticPermission(pTool, pWriter) )
            return XWORK_RESULT_OK;
        MdoModulesXworkError(pError, XWORK_ERROR_TOOL,
            "constant module permission resource is invalid");
        return XWORK_RESULT_ERROR;
    }
    MdoModulesToolContext(&Context, pTool, pContext,&Scope);
    cstr Reference=MdoExtensionText(pTool->Owner->Directory,"id",MDO_EXTENSION_REF_BYTES);char DependencyError[512]={0};
    if(Reference&&!MdoExtensionsRuntimeCheck(Reference,pContext->sWorkspaceRoot,Scope.Project,pContext->pAgent,true,DependencyError)){
        MdoModulesXworkError(pError,XWORK_ERROR_CONTEXT,DependencyError);return XWORK_RESULT_ERROR;
    }
    Scope.Settings=MdoModuleAgentSettings(pContext->pAgent,pContext->uAgentId,pContext->uRunId,Reference,DependencyError);
    if(!Scope.Settings){MdoModulesXworkError(pError,XWORK_ERROR_CONTEXT,DependencyError);return XWORK_RESULT_ERROR;}
    Context.ExtensionSettings=Scope.Settings;Scope.Application.ExtensionSettings=Scope.Settings;
    memset(&Writer, 0, sizeof(Writer));
    Writer.Size = sizeof(Writer);
    Writer.AbiVersion = MDO_MODULE_ABI_VERSION;
    Writer.Context = pWriter;
    Writer.Add = MdoModulesPermissionAdd;
    memset(sError, 0, sizeof(sError));
    Result = pTool->DescribePermissions(pTool->UserData, &Context,
        ArgumentsJson, &Writer, sError, sizeof(sError));
    if ( Result != MDO_RESULT_OK )
        MdoModulesXworkError(pError,
            Result == MDO_RESULT_LIMIT ? XWORK_ERROR_LIMIT :
            (Result == MDO_RESULT_CANCELLED ? XWORK_ERROR_CANCELLED :
            (Result == MDO_RESULT_TIMEOUT ? XWORK_ERROR_TIMEOUT :
            XWORK_ERROR_TOOL)), sError);
    xrtValueRelease(Scope.Settings);
    return MdoModulesResult(Result);
}

static xwork_result MdoModulesExecute(void* pUserData,
    const xwork_tool_context* pContext, const char* ArgumentsJson,
    xwork_tool_result_writer* pWriter, xwork_error* pError)
{
    MdoModuleToolBinding* pTool = (MdoModuleToolBinding*)pUserData;
    mdo_tool_context_v1 Context;
    MdoModuleCallScope Scope;
    mdo_result_writer_v1 Writer;
    mdo_result Result;
    char sError[MDO_MODULE_ERROR_LIMIT];

    if ( pTool == NULL || pContext == NULL || pWriter == NULL ||
         pTool->Execute == NULL ) {
        MdoModulesXworkError(pError, XWORK_ERROR_INVALID_ARGUMENT,
            "module execute callback received an invalid context");
        return XWORK_RESULT_ERROR;
    }
    MdoModulesToolContext(&Context, pTool, pContext,&Scope);
    cstr Reference=MdoExtensionText(pTool->Owner->Directory,"id",MDO_EXTENSION_REF_BYTES);char DependencyError[512]={0};
    if(Reference&&!MdoExtensionsRuntimeCheck(Reference,pContext->sWorkspaceRoot,Scope.Project,pContext->pAgent,true,DependencyError)){
        MdoModulesXworkError(pError,XWORK_ERROR_CONTEXT,DependencyError);return XWORK_RESULT_ERROR;
    }
    Scope.Settings=MdoModuleAgentSettings(pContext->pAgent,pContext->uAgentId,pContext->uRunId,Reference,DependencyError);
    if(!Scope.Settings){MdoModulesXworkError(pError,XWORK_ERROR_CONTEXT,DependencyError);return XWORK_RESULT_ERROR;}
    Context.ExtensionSettings=Scope.Settings;Scope.Application.ExtensionSettings=Scope.Settings;
    memset(&Writer, 0, sizeof(Writer));
    Writer.Size = sizeof(Writer);
    Writer.AbiVersion = MDO_MODULE_ABI_VERSION;
    MdoCapture Capture={0};
    Capture.Target=pWriter;
    if(pTool->History.Size)Capture.Fields=xrtValueObject();
    mdo_context_writer_v1 History=MdoCaptureWriter(&Capture);
    Writer.History=Capture.Fields?&History:NULL;
    Writer.Context = &Capture;
    Writer.Write = MdoModulesResultWrite;
    Writer.WriteText = MdoModulesResultWriteText;
    Writer.SetImage = MdoModulesResultSetImage;
    Writer.SetSuccess = MdoModulesResultSetSuccess;
    memset(sError, 0, sizeof(sError));
    Result = pTool->Execute(pTool->UserData, &Context, ArgumentsJson,
        &Writer, sError, sizeof(sError));
    if(Result==MDO_RESULT_OK && Capture.Fields)MdoCaptureFinish(&Capture,pTool,&Context,ArgumentsJson);
    xrtValueRelease(Capture.Fields);xrtFree(Capture.Text);
    if ( Result != MDO_RESULT_OK )
        MdoModulesXworkError(pError,
            Result == MDO_RESULT_LIMIT ? XWORK_ERROR_LIMIT :
            (Result == MDO_RESULT_CANCELLED ? XWORK_ERROR_CANCELLED :
            (Result == MDO_RESULT_TIMEOUT ? XWORK_ERROR_TIMEOUT :
            XWORK_ERROR_TOOL)), sError);
    xrtValueRelease(Scope.Settings);
    return MdoModulesResult(Result);
}

static xwork_tool_definition* MdoModulesDefinitions(
    const MdoModuleCatalog* pCatalog, size_t* Count)
{
    xwork_tool_definition* pDefinitions;
    size_t i;

    *Count = 0u;
    for ( i = 0u; i < pCatalog->ToolCount; ++i ) if ( !pCatalog->Tools[i]->Builtin ) ++*Count;
    if ( *Count == 0u ) return NULL;
    pDefinitions = (xwork_tool_definition*)xrtCalloc(*Count,
        sizeof(*pDefinitions));
    if ( pDefinitions == NULL ) return NULL;
    size_t At = 0u;
    for ( i = 0u; i < pCatalog->ToolCount; ++i ) {
        MdoModuleToolBinding* pTool = pCatalog->Tools[i];
        if ( pTool->Builtin ) continue;
        xwork_tool_definition* Definition = &pDefinitions[At++];
        Definition->sName = pTool->Id;
        Definition->sDescription = pTool->Description;
        Definition->sParametersJson = pTool->ParametersJson;
        Definition->bStrict = (pTool->Flags & MDO_TOOL_STRICT) != 0u;
        Definition->uEffects = (xwork_tool_effects)pTool->Effects;
        Definition->pUserData = pTool;
        Definition->sSource = MDO_MODULE_SOURCE;
        Definition->OnDescribePermissions =
            pTool->DescribePermissions != NULL ||
            pTool->PermissionResource != NULL
            ? MdoModulesDescribePermissions : NULL;
        Definition->OnExecuteV2 = MdoModulesExecute;
        Definition->iMaxResultBytes = pTool->MaxResultBytes;
        Definition->OnOwnerRetain = MdoModulesToolOwnerRetain;
        Definition->OnOwnerRelease = MdoModulesToolOwnerRelease;
        Definition->bParallelSafe =
            (pTool->Flags & MDO_TOOL_PARALLEL_SAFE) != 0u;
        Definition->sSerialGroup = pTool->SerialGroup;
    }
    return pDefinitions;
}

static MdoModuleGeneration* MdoModulesReadAgentProfile(const MdoModuleSource* Source,
    uint64 Generation,MdoModuleDiagnostics* Diagnostics)
{
    char Error[MDO_MODULE_ERROR_LIMIT]={0},After[65]={0};char* Text=NULL;MdoAgentFile File;bool Parsed=false;
    memset(&File,0,sizeof(File));MdoModuleRegistrarContext Registrar;
    cstr Id=MdoExtensionText(Source->Directory,"alias",64),Root=MdoExtensionText(Source->Directory,"root",MDO_EXTENSION_PATH_BYTES);
    cstr Kind=MdoExtensionText(Source->Directory,"kind",32),DirectoryId=MdoExtensionText(Source->Directory,"directory_id",96);
    MdoModuleGeneration* Module=xrtCalloc(1,sizeof(*Module));if(!Module)goto failed;
    xrtAtomic32Init(&Module->Refs,1);Module->Generation=Generation;Module->Kind=Source->Kind;Module->Profile=true;Module->External=true;
    Module->Directory=xrtValueClone(Source->Directory);Module->DirectoryNative=Root?MdoHomeExternalPath(Root):NULL;
    Module->DirectoryLease=MdoExtensionsAcquire(Kind,DirectoryId,Error);
    if(!Id||!Root||!Module->Directory||!Module->DirectoryNative||!Module->DirectoryLease||!MdoExtensionsFingerprint(Kind,DirectoryId,Module->DirectoryDigest,NULL,Error))goto failed;
    Text=MdoExtensionRead(Source->RelativePath,true,MDO_EXTENSION_TEXT_LIMIT,NULL);
    if(!Text||!MdoAgentFileParseAt(Id,Text,Source->Kind==MDO_MODULE_AGENTS,Root,&File,Error,sizeof(Error)))goto failed;
    Parsed=true;Module->UseCode=File.UseCode;Module->Id=xrtFormat("profile.%s",File.Id);
    Module->Name=xrtStrDup(File.Name);Module->Description=xrtStrDup(File.Description);Module->Version=xrtStrDup("1");Module->SourcePath=xrtStrDup(Source->VirtualPath);
    if(!Module->Id||!Module->Name||!Module->Description||!Module->Version||!Module->SourcePath||
       !MdoModulesSourceHash(Source->VirtualPath,Text,strlen(Text),"",0,Module->DirectoryDigest,Module->SourceHash)||!MdoExtensionHash(Text,Module->SourceRevision))goto failed;
    memset(&Registrar,0,sizeof(Registrar));Registrar.Generation=Module;
    if(MdoModulesRegistrarAddAgent(&Registrar,&File.Agent,Error,sizeof(Error))!=MDO_RESULT_OK||
       !MdoExtensionsFingerprint(Kind,DirectoryId,After,NULL,Error)||strcmp(After,Module->DirectoryDigest))goto failed;
    MdoAgentFileUnit(&File);xrtFree(Text);return Module;
failed:
    if(Parsed)MdoAgentFileUnit(&File);
    xrtFree(Text);
    MdoModulesGenerationRelease(Module);
    MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,Source->VirtualPath,NULL,Error[0]?Error:"Agent directory changed or its definition cannot be read");return NULL;
}

static bool MdoModulesApplyProfiles(MdoModuleCatalog* Catalog,MdoModuleDiagnostics* Diagnostics)
{
    size_t i,j,k;
    for (i=0u;i<Catalog->ModuleCount;++i) {
        MdoModuleGeneration* Profile=Catalog->Modules[i]; MdoModuleAgentBinding* Config;
        MdoModuleAgentBinding* Native=NULL; MdoModuleGeneration* Owner=NULL;
        if (!Profile->Profile || Profile->AgentCount!=1u) continue;
        Config=&Profile->Agents[0];
        for (j=0u;j<Catalog->ModuleCount;++j) {
            if (Catalog->Modules[j]->Profile) continue;
            for (k=0u;k<Catalog->Modules[j]->AgentCount;++k)
                if (!strcmp(Catalog->Modules[j]->Agents[k].Id,Config->Id) &&
                    Profile->Directory&&Catalog->Modules[j]->Directory&&
                    !strcmp(MdoExtensionText(Profile->Directory,"root",MDO_EXTENSION_PATH_BYTES),MdoExtensionText(Catalog->Modules[j]->Directory,"root",MDO_EXTENSION_PATH_BYTES))) {
                    if (Native) goto invalid;
                    Native=&Catalog->Modules[j]->Agents[k]; Owner=Catalog->Modules[j];
                }
        }
        if (!Native) { if (Profile->UseCode) goto invalid; continue; }
        if (!(Native->Flags & Config->Flags & (MDO_AGENT_MAIN|MDO_AGENT_SUBAGENT))) goto invalid;
        /* Both descriptors are owned by this unpublished candidate. Move the
         * ordinary profile onto its C owner so callbacks keep their TCC lifetime.
         * C mode owns the base prompt/lifecycle/budgets; the UI owns tool scope. */
        if (Profile->UseCode) {
            xvalue* Options=Config->ConfigurationJson?xrtJsonParse(xrtStrView(Config->ConfigurationJson)):NULL;
            const xvalue* Runtime=MdoAgentConfigGet(Options,"runtime");
            cstr Body=MdoAgentConfigText(Options,"prompt"),PromptMode=MdoAgentConfigText(Options,"prompt_mode");
            char* Prompt=MdoAgentConfigText(Options,"schema") && Body && Body[0]?
                (PromptMode && !strcmp(PromptMode,"replace")?xrtStrDup(Body):xrtFormat("%s\n\n%s",Native->SystemPrompt,Body)):xrtStrDup(Native->SystemPrompt);
            if(!Prompt){xrtValueRelease(Options);return false;}
            xrtFree(Config->SystemPrompt);Config->SystemPrompt=Prompt;
            const char* FlagKeys[]={"read_only","allow_background","allow_delegation","require_verification_after_write"};
            const mdo_agent_flags FlagBits[]={MDO_AGENT_READ_ONLY,MDO_AGENT_ALLOW_BACKGROUND,MDO_AGENT_ALLOW_DELEGATION,MDO_AGENT_REQUIRE_VERIFICATION_AFTER_WRITE};
            for(size_t F=0;F<4;F++)if(!MdoAgentConfigGet(Options,FlagKeys[F]))Config->Flags=(Config->Flags&~FlagBits[F])|(Native->Flags&FlagBits[F]);
            if(!MdoAgentConfigGet(Options,"model")&&Native->Model){xrtFree(Config->Model);Config->Model=Native->Model;Native->Model=NULL;}
            if(!MdoAgentConfigGet(Options,"reasoning_effort")&&!MdoAgentConfigGet(Options,"thoughtLevel")&&Native->ReasoningEffort){xrtFree(Config->ReasoningEffort);Config->ReasoningEffort=Native->ReasoningEffort;Native->ReasoningEffort=NULL;}
            Config->UserData=Native->UserData;Config->Acquire=Native->Acquire;Config->Release=Native->Release;Config->Program=Native->Program;
#define MDO_NATIVE_LIMIT(key,field) do {if(!MdoAgentConfigGet(Runtime,key))Config->field=Native->field;}while(0)
            MDO_NATIVE_LIMIT("context_tokens",ContextWindowTokens);MDO_NATIVE_LIMIT("input_tokens",MaxInputTokens);
            MDO_NATIVE_LIMIT("output_tokens",MaxOutputTokens);MDO_NATIVE_LIMIT("max_turns",MaxTurns);
            MDO_NATIVE_LIMIT("timeout_ms",TimeoutMilliseconds);MDO_NATIVE_LIMIT("max_final_bytes",MaxFinalBytes);
            MDO_NATIVE_LIMIT("max_depth",MaxDepth);
#undef MDO_NATIVE_LIMIT
            Config->AllowedEffects &= Native->AllowedEffects;
            if(!MdoAgentConfigGet(Options,"permission_profile")&&!Config->PermissionProfile && Native->PermissionProfile){Config->PermissionProfile=Native->PermissionProfile;Native->PermissionProfile=NULL;}
            cstr ToolMode=MdoAgentConfigText(Options,"tools");
            if(!MdoAgentConfigGet(Options,"tools") || (ToolMode && !strcmp(ToolMode,"inherit"))){
                MdoModulesStringArrayUnit(Config->Tools,Config->ToolCount);Config->Tools=Native->Tools;Config->ToolCount=Native->ToolCount;Native->Tools=NULL;Native->ToolCount=0;
                Config->Flags=(Config->Flags&~MDO_AGENT_EXPLICIT_TOOLS)|(Native->Flags&MDO_AGENT_EXPLICIT_TOOLS);
            }
            if(!MdoAgentConfigGet(Options,"skills")){
                MdoModulesStringArrayUnit(Config->Skills,Config->SkillCount);Config->Skills=Native->Skills;Config->SkillCount=Native->SkillCount;Native->Skills=NULL;Native->SkillCount=0;
            }
            if(Native->ConfigurationJson){
                xvalue* Base=xrtJsonParse(xrtStrView(Native->ConfigurationJson));
                bool Merged=Base && Options && MdoAgentConfigMerge(Base,Options,0);
                char* Json=Merged?xrtJsonStringify(Base,false,NULL):NULL;xrtValueRelease(Base);
                if(!Json){xrtValueRelease(Options);return false;}xrtFree(Config->ConfigurationJson);Config->ConfigurationJson=Json;
            }
            xrtValueRelease(Options);
        }
        MdoModulesAgentUnit(Native); *Native=*Config; Native->Owner=Owner;
        memset(Config,0,sizeof(*Config)); Profile->AgentCount=0u;
        continue;
invalid:
        (void)MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,Profile->SourcePath,Profile->SourceHash,
            "C mode requires exactly one native role in the same extension directory with the same alias and compatible mode");
        return false;
    }
    /* Discovery filters the whole physical directory, including both profile
     * and C entry. Disabled profiles cannot leave an executable counterpart. */
    return true;
}

static MdoModuleCatalog* MdoModulesBuildCandidateBody(uint64 Generation,
    MdoModuleDiagnostics* pDiagnostics,bool* Recoverable)
{
    *Recoverable=true;
    MdoModuleSource* pSources = NULL;
    size_t iSourceCount = 0u;
    bytes pHeader = NULL;
    size_t iHeader = 0u;
    MdoModuleCatalog* pCatalog = NULL;
    mdo_module_register_v1* pRegisters = NULL;
    size_t pOrder[MDO_MODULE_COUNT_LIMIT];
    size_t i;

    pHeader = xrtVfsReadAllLimit(MdoHomeApplicationVfs(),
        "/app/generated/module-sdk/mdo/module.h",
        MDO_MODULE_HEADER_LIMIT, &iHeader);
    if ( pHeader == NULL ) {
        const xerror* pError = xrtGetError();
        (void)MdoModulesDiagnosticAdd(pDiagnostics,
            MDO_MODULE_DIAGNOSTIC_READ,
            "/app/generated/module-sdk/mdo/module.h", NULL,
            pError != NULL ? xrtErrorMessage(pError) :
            "packed module SDK header cannot be read");
        return NULL;
    }
    if ( !MdoModulesDiscover(&pSources, &iSourceCount, pDiagnostics) ) {
        xrtFree(pHeader);
        return NULL;
    }
    pCatalog = MdoModulesCatalogCreate(Generation, iSourceCount);
    if ( pCatalog == NULL ) goto memory_failed;
    if ( iSourceCount != 0u ) {
        pRegisters = (mdo_module_register_v1*)xrtCalloc(iSourceCount,
            sizeof(*pRegisters));
        if ( pRegisters == NULL ) goto memory_failed;
    }
    for ( i = 0u; i < iSourceCount; ++i ) {
        if(pSources[i].Plugin){MdoModuleCatalog* Old=MdoModuleCatalogSnapshot();
            for(size_t J=0;Old&&J<Old->ModuleCount;J++){
                MdoModuleGeneration* G=Old->Modules[J];if(strcmp(G->SourcePath,pSources[i].VirtualPath))continue;
                size_t Bytes=0;bytes Source=xrtVfsReadAllLimit(MdoHomeApplicationVfs(),pSources[i].VirtualPath,MDO_MODULE_SOURCE_LIMIT,&Bytes);char Hash[65];
                bool Same=Source&&MdoExtensionHashBytes(Source,Bytes,Hash)&&!strcmp(Hash,G->SourceRevision)&&!xrtAtomic32Load(&G->Stopped,XMEMORY_ACQUIRE);xrtFree(Source);
                if(Same&&pSources[i].Directory){char Why[512],Digest[65];Same=MdoExtensionsFingerprint(MdoExtensionText(pSources[i].Directory,"kind",32),MdoExtensionText(pSources[i].Directory,"directory_id",96),Digest,NULL,Why)&&!strcmp(Digest,G->DirectoryDigest);}
                if(!Same){MdoModulesDiagnosticAdd(pDiagnostics,MDO_MODULE_DIAGNOSTIC_VALIDATE,pSources[i].VirtualPath,G->SourceHash,"Active native plugin directory changed; restart the host before loading its replacement");MdoModuleCatalogRelease(Old);goto failed;}
                if(Same&&MdoModulesGenerationRef(G))pCatalog->Modules[i]=G;
                break;
            }MdoModuleCatalogRelease(Old);if(pCatalog->Modules[i])continue;}
        pCatalog->Modules[i] = pSources[i].Declarative
            ? MdoModulesReadAgentProfile(&pSources[i], Generation, pDiagnostics)
            : MdoModulesCompile(&pSources[i], Generation,
                pHeader, iHeader, &pRegisters[i], pDiagnostics);
        if ( pCatalog->Modules[i] == NULL ) goto failed;
    }
    if ( !MdoModulesRegistrationOrder(pCatalog, pOrder, pDiagnostics) )
        goto failed;
    /* Plugin entry callbacks precede base callbacks. If a plugin entry fails
     * on initial boot, retire this candidate and build the base once, without
     * replaying plugin Register. Reloads retain the existing live catalog. */
    for(size_t Phase=0;Phase<2;Phase++){
        if(Phase)*Recoverable=false;
        for(i=0;i<iSourceCount;i++){
            size_t iModule=pOrder[i];if((pSources[iModule].Plugin!=NULL)!=(Phase==0))continue;
            if(!pSources[iModule].Declarative&&pRegisters[iModule]&&
               !MdoModulesRegister(pCatalog->Modules[iModule],pRegisters[iModule],pDiagnostics))goto failed;
        }
    }
    bool Valid=MdoModulesApplyProfiles(pCatalog,pDiagnostics)&&MdoModulesValidateCatalog(pCatalog,pDiagnostics);
    /* A registration collision must not make the management UI disappear.
     * Pure entry plugins can be retired without recompiling or replaying any
     * base Register callbacks. Core overrides use the explicit recovery path. */
    if(!Valid&&!g_MdoModules.Catalog&&MdoApplicationPluginEntriesOnly()&&MdoApplicationPluginsRecover()){
        for(size_t J=pCatalog->ModuleCount;J>0;J--)if(pCatalog->Modules[J-1]->PluginEntry){
            MdoModulesGenerationRelease(pCatalog->Modules[J-1]);
            memmove(pCatalog->Modules+J-1,pCatalog->Modules+J,(pCatalog->ModuleCount-J)*sizeof(*pCatalog->Modules));pCatalog->ModuleCount--;
        }
        xrtFree(pCatalog->Tools);pCatalog->Tools=NULL;pCatalog->ToolCount=0;
        xrtFree(pCatalog->Agents);pCatalog->Agents=NULL;pCatalog->AgentCount=0;
        Valid=MdoModulesValidateCatalog(pCatalog,pDiagnostics);
    }
    if(Valid)Valid=MdoModulesCollectPrompts(pCatalog);
    if ( !Valid ) {
        if ( pDiagnostics->Count == 0u )
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_VALIDATE, NULL, NULL,
                "failed to allocate or validate the complete module catalog");
        goto failed;
    }
    xrtFree(pRegisters);
    MdoModulesSourcesUnit(pSources, iSourceCount);
    xrtFree(pHeader);
    return pCatalog;

memory_failed:
    (void)MdoModulesDiagnosticAdd(pDiagnostics,
        MDO_MODULE_DIAGNOSTIC_READ, NULL, NULL,
        "failed to allocate the module catalog candidate");
failed:
    xrtFree(pRegisters);
    MdoModulesSourcesUnit(pSources, iSourceCount);
    xrtFree(pHeader);
    MdoModuleCatalogRelease(pCatalog);
    return NULL;
}

static MdoModuleCatalog* MdoModulesBuildCandidate(uint64 Generation,MdoModuleDiagnostics* Diagnostics,bool* Recoverable){
    for(unsigned Attempt=0;Attempt<2;Attempt++){
        MdoApplicationPluginViewBegin();
        MdoModuleCatalog* Result=MdoModulesBuildCandidateBody(Generation,Diagnostics,Recoverable);
        MdoApplicationPluginViewEnd();if(!Result)return NULL;
        /* A retiring frontend may publish its replacement when the last view
         * reader leaves. Never publish a candidate built from that old view. */
        char Hash[65];bool Same=MdoModulesPromptSourcesHash(Hash)&&!strcmp(Hash,Result->PromptSourcesHash);
        if(Same)return Result;
        MdoModuleCatalogRelease(Result);
    }
    MdoModulesDiagnosticAdd(Diagnostics,MDO_MODULE_DIAGNOSTIC_PUBLISH,NULL,NULL,"Plugin instructions changed during catalog preparation; retry the update");return NULL;
}

static void MdoModulesPublishDiagnosticsLocked(
    MdoModuleDiagnostics* pDiagnostics,
    MdoModuleDiagnostics** ppPrevious)
{
    *ppPrevious = g_MdoModules.Diagnostics;
    g_MdoModules.Diagnostics = pDiagnostics;
}

bool MdoModuleManagerReload(void)
{
    MdoModuleDiagnostics* pDiagnostics;
    MdoModuleDiagnostics* pOldDiagnostics = NULL;
    MdoModuleCatalog* pCandidate = NULL;
    MdoModuleCatalog* pOldCatalog = NULL;
    xwork_tool_definition* pDefinitions = NULL;
    xwork_error WorkError;
    char sFailure[MDO_MODULE_ERROR_LIMIT];
    bool bOk = false;

    pDiagnostics = MdoModulesDiagnosticsCreate();
    if ( pDiagnostics == NULL ) {
        MdoModulesSetError("failed to allocate module diagnostics");
        return false;
    }
    memset(sFailure, 0, sizeof(sFailure));
    if ( g_MdoModules.Lock == NULL ||
         !xrtMutexLock(g_MdoModules.Lock) ) {
        MdoModuleDiagnosticsRelease(pDiagnostics);
        MdoModulesSetError("module manager is unavailable");
        return false;
    }
    if ( !g_MdoModules.Initialized || g_MdoModules.Runtime == NULL ) {
        (void)xrtMutexUnlock(g_MdoModules.Lock);
        MdoModuleDiagnosticsRelease(pDiagnostics);
        MdoModulesSetError("module manager is not initialized");
        return false;
    }
    if(!g_MdoModules.ReloadLock||!xrtMutexTryLock(g_MdoModules.ReloadLock)){
        xrtMutexUnlock(g_MdoModules.Lock);MdoModuleDiagnosticsRelease(pDiagnostics);
        MdoModulesSetError("module reload is already in progress");return false;
    }
    uint64 CandidateGeneration=g_MdoModules.NextGeneration;
    xrtMutexUnlock(g_MdoModules.Lock);
    bool Recoverable=false;
    pCandidate = MdoModulesBuildCandidate(CandidateGeneration,pDiagnostics,&Recoverable);
    if(!pCandidate&&Recoverable&&!g_MdoModules.Catalog&&MdoApplicationPluginsRecover())
        pCandidate=MdoModulesBuildCandidate(CandidateGeneration,pDiagnostics,&Recoverable);
    xrtMutexLock(g_MdoModules.Lock);
    if ( pCandidate != NULL ) {
        size_t DefinitionCount = 0u;
        pDefinitions = MdoModulesDefinitions(pCandidate, &DefinitionCount);
        if ( DefinitionCount != 0u && pDefinitions == NULL ) {
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_PUBLISH, NULL, NULL,
                "failed to allocate xwork tool definitions");
        } else {
            xworkErrorInit(&WorkError);
            if ( xworkRuntimeReplaceToolsBySource(g_MdoModules.Runtime,
                    MDO_MODULE_SOURCE, pDefinitions,
                    DefinitionCount, NULL, &WorkError) ) {
                pOldCatalog = g_MdoModules.Catalog;
                g_MdoModules.Catalog = pCandidate;
                pCandidate = NULL;
                g_MdoModules.NextGeneration++;
                MdoModulesPublishDiagnosticsLocked(pDiagnostics,
                    &pOldDiagnostics);
                pDiagnostics = NULL;
                bOk = true;
            } else {
                (void)MdoModulesDiagnosticAdd(pDiagnostics,
                    MDO_MODULE_DIAGNOSTIC_PUBLISH, NULL, NULL,
                    WorkError.sMessage[0] != '\0' ? WorkError.sMessage :
                    "xwork rejected the module tool catalog");
            }
        }
    }
    if ( !bOk ) {
        if ( pDiagnostics->Count == 0u )
            (void)MdoModulesDiagnosticAdd(pDiagnostics,
                MDO_MODULE_DIAGNOSTIC_PUBLISH, NULL, NULL,
                "module reload failed without a detailed diagnostic");
        if ( pDiagnostics->Count != 0u )
            MdoModulesCopyError(sFailure, sizeof(sFailure),
                pDiagnostics->Entries[0].Message);
        MdoModulesPublishDiagnosticsLocked(pDiagnostics, &pOldDiagnostics);
        pDiagnostics = NULL;
    }
    (void)xrtMutexUnlock(g_MdoModules.Lock);
    xrtFree(pDefinitions);
    for(size_t I=0;pOldCatalog&&I<pOldCatalog->ModuleCount;I++){
        MdoModuleGeneration* Old=pOldCatalog->Modules[I];bool Kept=false;
        for(size_t J=0;g_MdoModules.Catalog&&J<g_MdoModules.Catalog->ModuleCount;J++)if(g_MdoModules.Catalog->Modules[J]==Old)Kept=true;
        if(!Kept)MdoModulesGenerationStop(Old);
    }
    MdoModuleCatalogRelease(pCandidate);
    MdoModuleCatalogRelease(pOldCatalog);
    MdoModuleDiagnosticsRelease(pOldDiagnostics);
    MdoModuleDiagnosticsRelease(pDiagnostics);
    xrtMutexUnlock(g_MdoModules.ReloadLock);
    if ( !bOk ) MdoModulesSetError(sFailure[0] != '\0' ? sFailure :
        "module reload failed");
    return bOk;
}

bool MdoModuleManagerInit(xwork_runtime* pRuntime)
{
    if ( pRuntime == NULL ) {
        MdoModulesSetError("module manager requires an xwork runtime");
        return false;
    }
    if ( g_MdoModules.Initialized ) {
        if ( g_MdoModules.Runtime == pRuntime ) return true;
        MdoModulesSetError("module manager is already bound to another runtime");
        return false;
    }
    memset(&g_MdoModules, 0, sizeof(g_MdoModules));
    g_MdoModules.Lock = xrtMutexCreate();
    g_MdoModules.ReloadLock = xrtMutexCreate();
    g_MdoModules.Runtime = xworkRuntimeRef(pRuntime);
    g_MdoModules.Diagnostics = MdoModulesDiagnosticsCreate();
    g_MdoModules.NextGeneration = 1u;
    if ( g_MdoModules.Lock == NULL || g_MdoModules.ReloadLock==NULL || g_MdoModules.Runtime == NULL ||
         g_MdoModules.Diagnostics == NULL ) {
        MdoModuleManagerUnit();
        MdoModulesSetError("failed to allocate module manager state");
        return false;
    }
    g_MdoModules.Initialized = true;
    if ( !MdoModuleManagerReload() ) {
        MdoModuleManagerUnit();
        return false;
    }
    return true;
}

void MdoModuleManagerUnit(void)
{
    xmutex* pLock = g_MdoModules.Lock;
    xmutex* Reload=g_MdoModules.ReloadLock;
    xwork_runtime* pRuntime = NULL;
    MdoModuleCatalog* pCatalog = NULL;
    MdoModuleDiagnostics* pDiagnostics = NULL;

    if(Reload)xrtMutexLock(Reload);
    if ( pLock != NULL ) (void)xrtMutexLock(pLock);
    pRuntime = g_MdoModules.Runtime;
    pCatalog = g_MdoModules.Catalog;
    pDiagnostics = g_MdoModules.Diagnostics;
    g_MdoModules.Runtime = NULL;
    g_MdoModules.Catalog = NULL;
    g_MdoModules.Diagnostics = NULL;
    g_MdoModules.Initialized = false;
    if ( pLock != NULL ) (void)xrtMutexUnlock(pLock);
    if ( pRuntime != NULL ) {
        xwork_error Error;
        xworkErrorInit(&Error);
        (void)xworkRuntimeReplaceToolsBySource(pRuntime,
            MDO_MODULE_SOURCE, NULL, 0u, NULL, &Error);
    }
    MdoModuleCatalogRelease(pCatalog);
    MdoModuleDiagnosticsRelease(pDiagnostics);
    xworkRuntimeRelease(pRuntime);
    while(g_MdoModules.Scopes){MdoModuleAgentScope* Scope=g_MdoModules.Scopes;g_MdoModules.Scopes=Scope->Next;xrtValueRelease(Scope->Settings);xrtFree(Scope);}
    if ( pLock != NULL ) (void)xrtMutexDestroy(pLock);
    if(Reload){xrtMutexUnlock(Reload);xrtMutexDestroy(Reload);}
    memset(&g_MdoModules, 0, sizeof(g_MdoModules));
}

uint64 MdoModuleManagerGeneration(void)
{
    uint64 Generation = 0u;
    if ( g_MdoModules.Lock != NULL && xrtMutexLock(g_MdoModules.Lock) ) {
        if ( g_MdoModules.Catalog != NULL )
            Generation = g_MdoModules.Catalog->Generation;
        (void)xrtMutexUnlock(g_MdoModules.Lock);
    }
    return Generation;
}

MdoModuleCatalog* MdoModuleCatalogSnapshot(void)
{
    MdoModuleCatalog* pCatalog = NULL;
    if ( g_MdoModules.Lock != NULL && xrtMutexLock(g_MdoModules.Lock) ) {
        pCatalog = MdoModuleCatalogRef(g_MdoModules.Catalog);
        (void)xrtMutexUnlock(g_MdoModules.Lock);
    }
    return pCatalog;
}

MdoModuleDiagnostics* MdoModuleDiagnosticsSnapshot(void)
{
    MdoModuleDiagnostics* pDiagnostics = NULL;
    if ( g_MdoModules.Lock != NULL && xrtMutexLock(g_MdoModules.Lock) ) {
        pDiagnostics = MdoModuleDiagnosticsRef(g_MdoModules.Diagnostics);
        (void)xrtMutexUnlock(g_MdoModules.Lock);
    }
    return pDiagnostics;
}

size_t MdoModuleCatalogModuleCount(const MdoModuleCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->ModuleCount : 0u;
}

size_t MdoModuleCatalogToolCount(const MdoModuleCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->ToolCount : 0u;
}

size_t MdoModuleCatalogAgentCount(const MdoModuleCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->AgentCount : 0u;
}

bool MdoModuleCatalogModuleAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleInfo* pInfo)
{
    MdoModuleGeneration* pModule;
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pCatalog->ModuleCount )
        return false;
    pModule = pCatalog->Modules[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Generation = pCatalog->Generation;
    pInfo->Kind = pModule->Kind;
    pInfo->External = pModule->External;
    pInfo->Id = pModule->Id;
    pInfo->Name = pModule->Name;
    pInfo->Description = pModule->Description;
    pInfo->Version = pModule->Version;
    pInfo->SourcePath = pModule->SourcePath;
    pInfo->SourceHash = pModule->SourceHash;
    pInfo->SourceRevision = pModule->SourceRevision;
    pInfo->Capabilities = pModule->Capabilities;
    pInfo->ToolCount = pModule->ToolCount;
    pInfo->AgentCount = pModule->AgentCount;
    return true;
}

bool MdoModuleCatalogToolAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleToolInfo* pInfo)
{
    MdoModuleToolBinding* pTool;
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pCatalog->ToolCount )
        return false;
    pTool = pCatalog->Tools[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Generation = pCatalog->Generation;
    pInfo->ModuleId = pTool->Owner->Id;
    pInfo->ExtensionId = MdoExtensionText(pTool->Owner->Directory,"id",MDO_EXTENSION_REF_BYTES);
    pInfo->Id = pTool->Id;
    pInfo->Name = pTool->Name;
    pInfo->Description = pTool->Description;
    pInfo->ParametersJson = pTool->ParametersJson;
    pInfo->Effects = pTool->Effects;
    pInfo->Flags = pTool->Flags;
    pInfo->SerialGroup = pTool->SerialGroup;
    pInfo->PermissionResource = pTool->PermissionResource;
    pInfo->MaxResultBytes = pTool->MaxResultBytes;
    pInfo->Source = MdoExtensionText(pTool->Owner->Directory,"source",16);
    return true;
}

bool MdoModuleCatalogAgentAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleAgentInfo* pInfo)
{
    MdoModuleAgentBinding* pAgent;
    if ( pCatalog == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pCatalog->AgentCount )
        return false;
    pAgent = pCatalog->Agents[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Generation = pCatalog->Generation;
    pInfo->ModuleId = pAgent->Owner->Id;
    pInfo->ExtensionId = MdoExtensionText(pAgent->Owner->Directory,"id",MDO_EXTENSION_REF_BYTES);
    pInfo->Id = pAgent->Id;
    pInfo->Name = pAgent->Name;
    pInfo->Description = pAgent->Description;
    pInfo->Model = pAgent->Model;
    pInfo->ReasoningEffort = pAgent->ReasoningEffort;
    pInfo->SystemPrompt = pAgent->SystemPrompt;
    pInfo->PermissionProfile = pAgent->PermissionProfile;
    pInfo->Tools = (const char* const*)pAgent->Tools;
    pInfo->ToolCount = pAgent->ToolCount;
    pInfo->Skills = (const char* const*)pAgent->Skills;
    pInfo->SkillCount = pAgent->SkillCount;
    pInfo->AllowedEffects = pAgent->AllowedEffects;
    pInfo->Flags = pAgent->Flags;
    pInfo->ContextWindowTokens = pAgent->ContextWindowTokens;
    pInfo->MaxInputTokens = pAgent->MaxInputTokens;
    pInfo->MaxOutputTokens = pAgent->MaxOutputTokens;
    pInfo->MaxTurns = pAgent->MaxTurns;
    pInfo->TimeoutMilliseconds = pAgent->TimeoutMilliseconds;
    pInfo->MaxFinalBytes = pAgent->MaxFinalBytes;
    pInfo->MaxDepth = pAgent->MaxDepth;
    pInfo->ConfigurationJson = pAgent->ConfigurationJson;
    pInfo->HasProgram = pAgent->Program.OnEvent != NULL || pAgent->Program.Run != NULL;
    pInfo->HasDriver = pAgent->Program.Run != NULL;
    return true;
}

static MdoModuleAgentBinding* MdoModulesFindAgent(
    const MdoModuleCatalog* pCatalog, cstr AgentId)
{
    size_t i;
    if ( pCatalog == NULL || AgentId == NULL || AgentId[0] == '\0' )
        return NULL;
    for ( i = 0u; i < pCatalog->AgentCount; ++i )
        if ( strcmp(pCatalog->Agents[i]->Id, AgentId) == 0 )
            return pCatalog->Agents[i];
    return NULL;
}

bool MdoModuleCatalogAgentFind(const MdoModuleCatalog* pCatalog,
    const char* AgentId, MdoModuleAgentInfo* pInfo)
{
    MdoModuleAgentBinding* pAgent = MdoModulesFindAgent(pCatalog, AgentId);
    size_t i;
    if ( pAgent == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) ) return false;
    for ( i = 0u; i < pCatalog->AgentCount; ++i )
        if ( pCatalog->Agents[i] == pAgent )
            return MdoModuleCatalogAgentAt(pCatalog, i, pInfo);
    return false;
}

bool MdoModuleCatalogAgentAcquire(const MdoModuleCatalog* pCatalog,
    const char* AgentId, char* ErrorMessage, size_t ErrorCapacity)
{
    MdoModuleAgentBinding* pAgent = MdoModulesFindAgent(pCatalog, AgentId);
    char LocalError[MDO_MODULE_ERROR_LIMIT];
    mdo_result Result;
    if ( ErrorMessage != NULL && ErrorCapacity != 0u ) ErrorMessage[0] = '\0';
    if ( pAgent == NULL ) {
        MdoModulesCopyError(ErrorMessage, ErrorCapacity, "Agent was not found");
        MdoModulesSetError("Agent was not found");
        return false;
    }
    if ( pAgent->Acquire == NULL ) return true;
    memset(LocalError, 0, sizeof(LocalError));
    Result = pAgent->Acquire(pAgent->UserData, &pAgent->Owner->HostServices,
        LocalError, sizeof(LocalError));
    if ( Result == MDO_RESULT_OK ) return true;
    MdoModulesCopyError(ErrorMessage, ErrorCapacity,
        LocalError[0] != '\0' ? LocalError : "Agent lifecycle acquire failed");
    MdoModulesSetError(LocalError[0] != '\0' ? LocalError :
        "Agent lifecycle acquire failed");
    return false;
}

void MdoModuleCatalogAgentRelease(const MdoModuleCatalog* pCatalog,
    const char* AgentId)
{
    MdoModuleAgentBinding* pAgent = MdoModulesFindAgent(pCatalog, AgentId);
    if ( pAgent != NULL && pAgent->Release != NULL )
        pAgent->Release(pAgent->UserData);
}

size_t MdoModuleDiagnosticsCount(const MdoModuleDiagnostics* pDiagnostics)
{
    return pDiagnostics != NULL ? pDiagnostics->Count : 0u;
}

bool MdoModuleDiagnosticsAt(const MdoModuleDiagnostics* pDiagnostics,
    size_t iIndex, MdoModuleDiagnosticInfo* pInfo)
{
    const MdoModuleDiagnosticEntry* pEntry;
    if ( pDiagnostics == NULL || pInfo == NULL ||
         pInfo->Size < sizeof(*pInfo) || iIndex >= pDiagnostics->Count )
        return false;
    pEntry = &pDiagnostics->Entries[iIndex];
    memset(pInfo, 0, sizeof(*pInfo));
    pInfo->Size = sizeof(*pInfo);
    pInfo->Stage = pEntry->Stage;
    pInfo->SourcePath = pEntry->SourcePath;
    pInfo->SourceHash = pEntry->SourceHash;
    pInfo->Message = pEntry->Message;
    return true;
}

static bool MdoModulesAgentApplication(MdoModuleAgentBinding* Binding,mdo_agent_context_v1* Frame,
    mdo_sdk_context_v1* Application,MdoApplicationInvocation* Invocation,const MdoModuleCatalog* Catalog)
{
    *Application=Binding->Owner->Application;memset(Invocation,0,sizeof(*Invocation));
    Invocation->Cancel=(xcancel*)Frame->CancelToken;Invocation->Catalog=(void*)Catalog;Application->Opaque=Invocation;
    Application->InvocationId=Frame->AgentId;Application->Workspace=Frame->WorkspaceRoot;
    Application->ProjectId=Frame->ProjectId;Application->SessionId=Frame->SessionId;
    Application->Namespace=Frame->Namespace;Application->MemberId=Frame->MemberId;
    Application->Deadline=Frame->Deadline;Frame->Application=Application;
    Application->Origin=MDO_ORIGIN_AGENT;
    xwork_agent_extension_context* Native=(xwork_agent_extension_context*)Frame->Native;char Why[512]={0};
    cstr Ref=MdoExtensionText(Binding->Owner->Directory,"id",MDO_EXTENSION_REF_BYTES);
    Application->ExtensionSettings=MdoModuleAgentSettings(Native?Native->pAgent:NULL,0,0,Ref,Why);
    Frame->ExtensionSettings=Application->ExtensionSettings;
    return Application->ExtensionSettings!=NULL;
}
bool MdoModuleCatalogAgentEvent(const MdoModuleCatalog* Catalog,cstr Id,mdo_agent_phase Phase,
    mdo_agent_context_v1* Frame,xwork_error* Error)
{
    MdoModuleAgentBinding* Binding=MdoModulesFindAgent(Catalog,Id);
    if(!Binding)return false;
    bool Notification=Phase>=MDO_AGENT_RUN_STARTED;
    if(!MdoModuleCatalogLifecycle(Catalog,Phase,Frame,Notification,Error))return false;
    if(!Binding->Program.OnEvent)return true;
    mdo_sdk_context_v1 Application;MdoApplicationInvocation Invocation;
    if(!MdoModulesAgentApplication(Binding,Frame,&Application,&Invocation,Catalog)){
        if(Notification||Phase==MDO_AGENT_INSTANCE_RELEASE){Application.ExtensionSettings=xrtValueObject();Frame->ExtensionSettings=Application.ExtensionSettings;}
        if(!Application.ExtensionSettings){Frame->Application=NULL;MdoModulesXworkError(Error,XWORK_ERROR_CONTEXT,"extension_settings_required: Complete this extension's configuration before running");return false;}
    }
    char Message[1024]={0};mdo_result Result;uint32 Attempt=0;
    do{Result=Binding->Program.OnEvent(Binding->UserData,Phase,Frame,Message,sizeof(Message));
        if(Notification||Phase==MDO_AGENT_INSTANCE_RELEASE||
            !MdoModulesCallbackRecover(Frame,Result,++Attempt,Error,Message))break;
    }while(true);
    xrtValueRelease((xvalue*)Application.ExtensionSettings);Application.ExtensionSettings=NULL;Frame->ExtensionSettings=NULL;
    Frame->Application=NULL;
    if(Result==MDO_RESULT_OK){xworkErrorInit(Error);return true;}
    if(MdoModulesCallbackStopped(Result,Error))return false;
    if(Notification){MdoModulesLifecycleWarning(&Application,Id,Phase,Message[0]?Message:"Agent lifecycle observer failed");return true;}
    xworkErrorInit(Error);if(Error){Error->eCode=Result==MDO_RESULT_CANCELLED?XWORK_ERROR_CANCELLED:Result==MDO_RESULT_TIMEOUT?XWORK_ERROR_TIMEOUT:Result==MDO_RESULT_LIMIT?XWORK_ERROR_LIMIT:XWORK_ERROR_CONTEXT;snprintf(Error->sMessage,sizeof(Error->sMessage),"%s",Message[0]?Message:"Agent event callback failed");}
    return false;
}
xwork_result MdoModuleCatalogAgentDrive(const MdoModuleCatalog* Catalog,cstr Id,
    mdo_agent_context_v1* Frame,xwork_error* Error)
{
    MdoModuleAgentBinding* Binding=MdoModulesFindAgent(Catalog,Id);
    if(!Binding || !Binding->Program.Run)return XWORK_RESULT_ERROR;
    mdo_sdk_context_v1 Application;MdoApplicationInvocation Invocation;
    if(!MdoModulesAgentApplication(Binding,Frame,&Application,&Invocation,Catalog)){
        Frame->Application=NULL;MdoModulesXworkError(Error,XWORK_ERROR_CONTEXT,"extension_settings_required: Complete this extension's configuration before running");return XWORK_RESULT_ERROR;
    }
    char Message[1024]={0};mdo_result Result;uint32 Attempt=0;
    do{Result=Binding->Program.Run(Binding->UserData,Frame,Message,sizeof(Message));
        if(!MdoModulesCallbackRecover(Frame,Result,++Attempt,Error,Message))break;
    }while(true);
    xrtValueRelease((xvalue*)Application.ExtensionSettings);Application.ExtensionSettings=NULL;Frame->ExtensionSettings=NULL;
    Frame->Application=NULL;
    if(MdoModulesCallbackStopped(Result,Error))return Error->eCode==XWORK_ERROR_CANCELLED?XWORK_RESULT_CANCELLED:XWORK_RESULT_TIMEOUT;
    if(Result==MDO_RESULT_OK)xworkErrorInit(Error);
    if(Result!=MDO_RESULT_OK && Error){xworkErrorInit(Error);Error->eCode=Result==MDO_RESULT_CANCELLED?XWORK_ERROR_CANCELLED:Result==MDO_RESULT_TIMEOUT?XWORK_ERROR_TIMEOUT:Result==MDO_RESULT_LIMIT?XWORK_ERROR_LIMIT:XWORK_ERROR_CONTEXT;snprintf(Error->sMessage,sizeof(Error->sMessage),"%s",Message[0]?Message:"Agent driver failed");}
    return MdoModulesResult(Result);
}

#ifndef MDO_MODULES_H
#define MDO_MODULES_H

#include <xsbase.h>
#include <xwork.h>

#include "../../generated/module-sdk/mdo/module.h"
#include "../../generated/module-sdk/mdo/tool_context.h"

typedef struct MdoModuleCatalog MdoModuleCatalog;
const xvalue* MdoModuleToolHistoryDefaults(const MdoModuleCatalog*,cstr);
const mdo_tool_context_policy_v1* MdoModuleToolPolicy(const MdoModuleCatalog*,cstr,cstr*);
xvalue* MdoModuleAgentSettings(xwork_agent* Agent,uint64 AgentId,uint64 RunId,const char* ExtensionId,char Error[512]);
void MdoModuleAgentSettingsBegin(xwork_agent* Agent);
struct mdo_application_v1;
void MdoModuleManagerAttachApplication(const struct mdo_application_v1* Api);
bool MdoModuleAgentBindContext(xwork_agent*,const char* Project,const char* Session);
char* MdoModuleAgentProject(xwork_agent*,uint64 AgentId);
void MdoModuleAgentSetMemberContext(xwork_agent*,void* Owner,uint64 AgentId,const char* Namespace,const char* MemberId);
void MdoModuleAgentUnbindContext(xwork_agent*);
bool MdoModuleAgentIdentityBegin(void* Owner,uint64 AgentId,const char* Project,const char* Session);
void MdoModuleAgentIdentityEnd(void* Owner,uint64 AgentId);
typedef struct MdoModuleDiagnostics MdoModuleDiagnostics;

typedef enum MdoModuleKind {
    MDO_MODULE_TOOLS = 1,
    MDO_MODULE_AGENTS,
    MDO_MODULE_SUBAGENTS
} MdoModuleKind;

typedef enum MdoModuleDiagnosticStage {
    MDO_MODULE_DIAGNOSTIC_DISCOVERY = 1,
    MDO_MODULE_DIAGNOSTIC_READ,
    MDO_MODULE_DIAGNOSTIC_COMPILE,
    MDO_MODULE_DIAGNOSTIC_ENTRY,
    MDO_MODULE_DIAGNOSTIC_REGISTER,
    MDO_MODULE_DIAGNOSTIC_VALIDATE,
    MDO_MODULE_DIAGNOSTIC_PUBLISH
} MdoModuleDiagnosticStage;

typedef struct MdoModuleInfo {
    uint32 Size;
    uint64 Generation;
    MdoModuleKind Kind;
    bool External;
    const char* Id;
    const char* Name;
    const char* Description;
    const char* Version;
    const char* SourcePath;
    const char* SourceHash;
    const char* SourceRevision; /* SHA-256 of source only, for file editor revisions. */
    mdo_capabilities Capabilities;
    size_t ToolCount;
    size_t AgentCount;
} MdoModuleInfo;

typedef struct MdoModuleToolInfo {
    uint32 Size;
    uint64 Generation;
    const char* ModuleId;
    const char* ExtensionId;
    const char* Id;
    const char* Name;
    const char* Description;
    const char* ParametersJson;
    mdo_tool_effects Effects;
    mdo_tool_flags Flags;
    const char* SerialGroup;
    const char* PermissionResource;
    size_t MaxResultBytes;
    const char* Source;
} MdoModuleToolInfo;

typedef struct MdoModuleAgentInfo {
    uint32 Size;
    uint64 Generation;
    const char* ModuleId;
    const char* ExtensionId;
    const char* Id;
    const char* Name;
    const char* Description;
    const char* Model;
    const char* ReasoningEffort;
    const char* SystemPrompt;
    const char* PermissionProfile;
    const char* const* Tools;
    size_t ToolCount;
    const char* const* Skills;
    size_t SkillCount;
    mdo_tool_effects AllowedEffects;
    mdo_agent_flags Flags;
    uint64 ContextWindowTokens;
    uint64 MaxInputTokens;
    uint32 MaxOutputTokens;
    uint32 MaxTurns;
    uint32 TimeoutMilliseconds;
    size_t MaxFinalBytes;
    uint32 MaxDepth;
    const char* ConfigurationJson;
    bool HasProgram;
    bool HasDriver;
} MdoModuleAgentInfo;

typedef struct MdoModuleDiagnosticInfo {
    uint32 Size;
    MdoModuleDiagnosticStage Stage;
    const char* SourcePath;
    const char* SourceHash;
    const char* Message;
} MdoModuleDiagnosticInfo;

bool MdoModuleManagerInit(xwork_runtime* pRuntime);
void MdoModuleManagerUnit(void);
void MdoModuleManagerStop(void);
bool MdoModuleManagerReload(void);
bool MdoModuleManagerRefreshPrompts(void);
uint64 MdoModuleManagerGeneration(void);

MdoModuleCatalog* MdoModuleCatalogSnapshot(void);
MdoModuleCatalog* MdoModuleCatalogRef(MdoModuleCatalog* pCatalog);
void MdoModuleCatalogRelease(MdoModuleCatalog* pCatalog);
/* Borrowed immutable rows, retained by the catalog; no callbacks or file I/O. */
const xvalue* MdoModuleCatalogPromptContributions(const MdoModuleCatalog*);
uint64 MdoModuleCatalogGeneration(const MdoModuleCatalog*);
size_t MdoModuleCatalogModuleCount(const MdoModuleCatalog* pCatalog);
size_t MdoModuleCatalogToolCount(const MdoModuleCatalog* pCatalog);
size_t MdoModuleCatalogAgentCount(const MdoModuleCatalog* pCatalog);
bool MdoModuleCatalogModuleAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleInfo* pInfo);
bool MdoModuleCatalogToolAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleToolInfo* pInfo);
bool MdoModuleCatalogAgentAt(const MdoModuleCatalog* pCatalog,
    size_t iIndex, MdoModuleAgentInfo* pInfo);
bool MdoModuleCatalogAgentFind(const MdoModuleCatalog* pCatalog,
    const char* AgentId, MdoModuleAgentInfo* pInfo);

/* A successful Acquire must be paired with exactly one Release while the
 * catalog snapshot remains retained.  This pins both the descriptor storage
 * and its TCC code generation across a concurrent module reload. */
bool MdoModuleCatalogAgentAcquire(const MdoModuleCatalog* pCatalog,
    const char* AgentId, char* ErrorMessage, size_t ErrorCapacity);
void MdoModuleCatalogAgentRelease(const MdoModuleCatalog* pCatalog,
    const char* AgentId);
bool MdoModuleCatalogAgentEvent(const MdoModuleCatalog*, const char*,
    mdo_agent_phase, mdo_agent_context_v1*, xwork_error*);
xwork_result MdoModuleCatalogAgentDrive(const MdoModuleCatalog*,const char*,
    mdo_agent_context_v1*,xwork_error*);

MdoModuleDiagnostics* MdoModuleDiagnosticsSnapshot(void);
MdoModuleDiagnostics* MdoModuleDiagnosticsRef(
    MdoModuleDiagnostics* pDiagnostics);
void MdoModuleDiagnosticsRelease(MdoModuleDiagnostics* pDiagnostics);
size_t MdoModuleDiagnosticsCount(const MdoModuleDiagnostics* pDiagnostics);
bool MdoModuleDiagnosticsAt(const MdoModuleDiagnostics* pDiagnostics,
    size_t iIndex, MdoModuleDiagnosticInfo* pInfo);

bool MdoModuleCatalogLifecycle(const MdoModuleCatalog*,mdo_agent_phase,mdo_agent_context_v1*,bool,xwork_error*);

#endif

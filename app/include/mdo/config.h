#ifndef MDO_CONFIG_H
#define MDO_CONFIG_H

#include <xsbase.h>
#include "secrets.h"

#define MDO_CONFIG_SCHEMA_VERSION 1u

typedef enum MdoConfigDomain {
    MDO_CONFIG_SETTINGS = 0,
    MDO_CONFIG_MODELS,
    MDO_CONFIG_PERMISSIONS,
    MDO_CONFIG_DOMAIN_COUNT
} MdoConfigDomain;

typedef struct MdoConfigSnapshot {
    uint32 Size;
    uint32 SchemaVersion;
    uint64 Revision;
    bool UserPatch[MDO_CONFIG_DOMAIN_COUNT];
    bool RuntimeOverride;
    size_t EffectiveBytes;
} MdoConfigSnapshot;

typedef struct MdoConfigPreview {
    uint32 Size;
    bool Valid;
    bool Changes;
    size_t PatchBytes;
    char Message[256];
} MdoConfigPreview;

#define MDO_MODEL_REQUEST_TIMEOUT_DEFAULT_SECONDS 600u

typedef struct MdoConfigProcessOutput {
    uint32 PreviewKiB, TurnKiB, CaptureMiB, StoreMiB, RetentionDays;
    bool AutoSave, FoldWarnings;
} MdoConfigProcessOutput;

typedef struct MdoConfigAgentSettings {
    uint32 Size;
    uint64 Revision;
    bool MemoryEnabled;
    bool SchedulesEnabled;
    bool AsyncCompaction;
    uint32 MaxParallelTools;
    uint32 MaxParallelSubagents;
    char ReasoningEffort[32];
    char PermissionProfile[64];
    char ReplyLanguage[129];     /* Empty follows the latest user message. */
    uint32 MaxTurns;             /* Per run, zero means unlimited. */
    uint32 ModelRequestTimeoutSeconds;
    uint32 MaxTaskModelCalls;    /* Shared by the root and descendants. 0 is unlimited. */
    uint32 MaxTaskTokens;        /* 0 disables the shared token ceiling. */
    MdoConfigProcessOutput ProcessOutput;
    char LineEnding[8];
} MdoConfigAgentSettings;

typedef struct MdoConfigPowerSettings {
    uint32 Size;
    uint64 Revision;
    bool PreventSleep;
} MdoConfigPowerSettings;

typedef enum MdoSearchProvider {
    MDO_SEARCH_MDO = 0,
    MDO_SEARCH_BOCHA,
    MDO_SEARCH_GLM,
    MDO_SEARCH_ZAI,
    MDO_SEARCH_DEEPSEEK,
    MDO_SEARCH_PROVIDER_COUNT
} MdoSearchProvider;

typedef struct MdoConfigSearchSettings {
    MdoSearchProvider Provider;
    char GlmEngine[16];
    char SecretRefs[MDO_SEARCH_PROVIDER_COUNT][MDO_SECRET_VAULT_REFERENCE_CAPACITY];
} MdoConfigSearchSettings;

typedef struct MdoConfigWebSettings {
    uint32 Size;
    uint64 Revision;
    bool Enabled;
    bool AllowHttp;
    bool AllowPrivateNetworks;
    uint32 TimeoutMilliseconds;
    uint32 IdleTimeoutMilliseconds;
    size_t MaxResponseBytes;
    size_t MaxTextBytes;
    size_t MaxDocuments;
    MdoConfigSearchSettings Search;
} MdoConfigWebSettings;

typedef struct MdoConfigTransportSettings {
    uint32 Size;
    uint64 Revision;
    /* Empty uses the platform trust store. Otherwise this is a portable
     * path inside the external Home, never an absolute filesystem path. */
    char CaPemPath[512];
    char ProxyKind[16];
    char ProxyHost[256];
    uint16 ProxyPort;
    char ProxyUser[256];
    char ProxyBypass[1024];
    /* Reference only. The resolved password must never enter config JSON. */
    char ProxySecretRef[2049];
} MdoConfigTransportSettings;

bool MdoConfigInit(void);
void MdoConfigUnit(void);
bool MdoConfigGetSnapshot(MdoConfigSnapshot* pSnapshot);
bool MdoConfigGetAgentSettings(MdoConfigAgentSettings* pSettings);
bool MdoConfigGetPowerSettings(MdoConfigPowerSettings* pSettings);
/* Caller owns the returned UTF-8 text and releases it with xrtFree.
 * An empty string is a valid result; NULL indicates a configuration error. */
char* MdoConfigAgentInstructions(void);
bool MdoConfigGetWebSettings(MdoConfigWebSettings* pSettings);
cstr MdoConfigSearchProviderName(MdoSearchProvider Provider);
bool MdoConfigSearchProviderParse(xstrview Name, MdoSearchProvider* Provider);
bool MdoConfigSearchGlmEngineValid(xstrview Engine);
bool MdoConfigGetTransportSettings(MdoConfigTransportSettings* pSettings);
/* Optional provider/model proxy descriptor. Only models may use "provider".
 * Does not resolve or expose a proxy password. */
bool MdoConfigModelProxyValid(const xvalue* Proxy, bool AllowProvider);

/* Returned strings are owned by the caller and released with xrtFree. */
str MdoConfigEffectiveJson(size_t* pSize);
str MdoConfigExport(MdoConfigDomain Domain, bool Effective, size_t* pSize);

/* Import replaces one complete user patch document.  Preview and Import use
 * the same parser, normalizer, secret policy and effective validator. */
bool MdoConfigPreviewImport(MdoConfigDomain Domain, xstrview Document,
    MdoConfigPreview* pPreview);
bool MdoConfigImport(MdoConfigDomain Domain, xstrview Document);

/* Restore removes one user patch and returns that domain to built-in defaults
 * before temporary runtime overrides are applied. */
bool MdoConfigPreviewRestore(MdoConfigDomain Domain,
    MdoConfigPreview* pPreview);
bool MdoConfigRestore(MdoConfigDomain Domain);

#endif

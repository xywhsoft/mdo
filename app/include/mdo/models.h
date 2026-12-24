#ifndef MDO_MODELS_H
#define MDO_MODELS_H

#include <xsbase.h>
#include <xllm.h>
#include "model_http_sdk.h"

typedef struct MdoModelCatalog MdoModelCatalog;
typedef struct MdoModelManagedEndpoint {char Endpoint[128],Key[96],Alias[128];} MdoModelManagedEndpoint;
/* Optional native lifecycle owner. Standalone catalogs do not depend on the
 * local-model installer, process manager or application bootstrap. */
typedef struct MdoModelLocalAuthority {
 xvalue* (*Catalog)(void);
 bool (*Owned)(cstr);
 bool (*Resolve)(cstr,MdoModelManagedEndpoint*,char Error[512]);
 bool (*Begin)(cstr,xcancel*,uint64,MdoModelManagedEndpoint*,xcancel**,void**,char Error[512]);
 void (*End)(void*);
} MdoModelLocalAuthority;
void MdoModelManagerSetLocalAuthority(const MdoModelLocalAuthority*);

typedef enum MdoModelProtocol {
    MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS = 1,
    MDO_MODEL_PROTOCOL_OPENAI_RESPONSES,
    MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES
} MdoModelProtocol;

typedef uint32 MdoModelProtocolFlags;
#define MDO_MODEL_PROTOCOL_FLAG_CHAT_COMPLETIONS (1u << 0)
#define MDO_MODEL_PROTOCOL_FLAG_RESPONSES        (1u << 1)
#define MDO_MODEL_PROTOCOL_FLAG_ANTHROPIC        (1u << 2)

typedef uint32 MdoModelAttachmentFlags;
#define MDO_MODEL_ATTACHMENT_IMAGE (1u << 0)
#define MDO_MODEL_ATTACHMENT_AUDIO (1u << 1)
#define MDO_MODEL_ATTACHMENT_FILE  (1u << 2)

typedef struct MdoProviderInfo {
    uint32 Size;
    uint64 Generation;
    bool Builtin;
    bool Editable;
    bool Removable;
    bool VerifyPeer;
    bool HasCredentialReference;
    const char* Id;
    const char* Name;
    uint32 TimeoutMilliseconds;
    MdoModelProtocolFlags Protocols;
    const char* ChatCompletionsEndpoint;
    const char* ResponsesEndpoint;
    const char* AnthropicMessagesEndpoint;
} MdoProviderInfo;

typedef struct MdoModelInfo {
    uint32 Size;
    uint64 Generation;
    bool Builtin;
    bool Free;
    bool Editable;
    bool Removable;
    bool RequiresLogin;
    const char* Id;
    const char* Name;
    const char* ProviderId;
    const char* WireModel;
    MdoModelProtocolFlags Protocols;
    MdoModelProtocol DefaultProtocol;
    xllm_capability_flags Capabilities;
    xllm_window_mode WindowMode;
    uint64 ContextWindowTokens;
    uint64 MaxInputTokens;
    uint32 MaxOutputTokens;
    uint32 OutputReserveTokens;
    uint32 SummaryTokens;
    const char* const* ReasoningEfforts;
    size_t ReasoningEffortCount;
    const char* DefaultReasoningEffort;
    MdoModelAttachmentFlags Attachments;
} MdoModelInfo;

/* Product-only progress; never inserted into the provider's messages. A zero
 * delay means the scheduled next attempt is starting, not that it succeeded. */
typedef struct MdoModelRetryObserver {
    bool (*Notify)(void*, const xllm_error*, const char* WaitKind,
        uint32 NextAttempt, uint32 DelayMs);
    void* UserData;
    bool WaitForRecovery; /* Long-running Agent; probes keep their bounded result. */
    bool (*ReplaceRequest)(void*); /* Leave recovery so the caller can select a new route. */
    bool DeferRejected; /* durable interactive turn, no hard deadline */
    bool Delegate; /* surface blocked child tasks to their parent */
    bool RetryFromTimer; /* don't repeat the original burst of retries */
    bool WaitForTransport; /* service jobs can reconnect without waiting on interactive config */
    /* One reservation per transport attempt, including retries of a draft. */
    bool (*BeginAttempt)(void*, xllm_request*, bool Retry, xllm_error*);
    void (*EndAttempt)(void*, const xllm_response*, const xllm_error*);
    bool* RejectedWithoutDelivery; /* set only at a safe transport handoff */
} MdoModelRetryObserver;

typedef struct MdoModelClientOptions {
    uint32 Size;
    const char* ModelId;          /* NULL or empty selects the catalog default. */
    MdoModelProtocol Protocol;    /* zero selects the model default. */
    const char* ReasoningEffort;  /* NULL or empty selects the model default. */
    uint32 MaxOutputTokens;       /* zero selects the model request budget. */
    bool RestartableStream;       /* Agent drafts can be replaced on recovery. */
    const MdoModelRetryObserver* RetryObserver;
    const char* ProjectId;
    const char* SessionId;
    uint64 ChildAgent;
} MdoModelClientOptions;

bool MdoModelRequestId(char Id[33]);
bool MdoModelDiscoveryUsesKey(const xvalue*, cstr Protocol);
bool MdoModelDiscoveryHeaders(xhttprequest*, const xvalue*, cstr Protocol, cstr Key);
xllm_result MdoModelPinnedComplete(const MdoModelCatalog*,xllm_client*,const MdoModelClientOptions*,
    const xllm_request*,const xllm_stream_callbacks*,xllm_response**,xllm_error*);

/* Agent recovery reopens a configured client after a failed attempt so edited
 * credentials/endpoints can take effect without replaying its tool history.
 * First is borrowed; replacement clients remain owned by this call. */
xllm_result MdoModelConfiguredComplete(const MdoModelCatalog* Pinned, xllm_client* First,const MdoModelClientOptions*,
    const xllm_request*,const xllm_stream_callbacks*,xllm_response**,xllm_error*);

/* Apply captured model defaults only where a request has no explicit value.
 * Agent, Application SDK and verification use this same allocation-free seam. */
bool MdoModelApplyRequestDefaults(const MdoModelCatalog*, const char*, xllm_request*);

typedef struct MdoModelClientInfo {
    uint32 Size;
    uint64 ModelGeneration;
    MdoModelProtocol Protocol;
    const char* ModelId;
    const char* ProviderId;
    const char* WireModel;
    const char* ReasoningEffort;
    uint32 MaxOutputTokens;
} MdoModelClientInfo;

/* Account-owned authentication and cancellation for one online model call. */
typedef struct MdoModelOnlineAccess {
    const char* Token;
    xcancel* Cancel;
    void* Handle;
    uint64 MemberId;
} MdoModelOnlineAccess;

typedef struct MdoModelAccountFacts {
    uint64 LoginRevision;
    uint64 Balance;
    uint64 Membership;
    uint64 AvailableTokens;
    uint64 QuotaReset;
} MdoModelAccountFacts;

typedef enum MdoModelLoginState {
    MDO_MODEL_LOGIN_READY,
    MDO_MODEL_LOGIN_PENDING,
    MDO_MODEL_LOGIN_REQUIRED,
    MDO_MODEL_LOGIN_UNAVAILABLE
} MdoModelLoginState;
typedef struct MdoModelOnlineAuthority {
    const char* Origin;
    /* Deadline bounds credential renewal as well as the HTTP request. */
    bool (*Acquire)(xcancel*,uint64 Deadline,MdoModelOnlineAccess*);
    void (*Release)(MdoModelOnlineAccess*,int);
    MdoModelLoginState (*State)(void);
    /* Pin identity/cancellation even while no usable bearer is available.
     * Optional for custom authorities; Release owns this tokenless lease too. */
    bool (*Pin)(xcancel*,MdoModelOnlineAccess*);
    /* Changes only when recoverable account conditions (not poll timestamps)
     * change. Nonsecret, allocation-free readiness hint; not an access grant. */
    void (*RecoveryFacts)(const char* ModelId, MdoModelAccountFacts*);
} MdoModelOnlineAuthority;
void MdoModelManagerSetOnlineAuthority(const MdoModelOnlineAuthority* Authority);
bool MdoModelManagerSetOnlineCatalog(const xvalue* Catalog);
MdoModelLoginState MdoModelCatalogLoginState(const MdoModelCatalog*);
const char* MdoModelLoginStateName(MdoModelLoginState);
bool MdoModelCatalogCheckLogin(const MdoModelCatalog*,const char*,xllm_error*);
bool MdoModelIsOnline(const MdoModelCatalog*,const char* ModelId);
bool MdoModelRecoveryStamp(cstr Model, MdoModelProtocol Protocol, uint8 Stamp[XRT_SHA256_SIZE]);
uint64 MdoModelRouteRevision(cstr Model, MdoModelProtocol Protocol);
cstr MdoModelRecoveryAction(cstr Kind);
xllm_result MdoModelOnlineComplete(const MdoModelCatalog*,const MdoModelClientOptions*,
    const xllm_request*,const xllm_stream_callbacks*,xllm_response**,xllm_error*);
/* Clients created by the product perform one transport attempt. This boundary
 * retries transient failures before content delivery and returns one final
 * structured error. Cancellation and request deadlines remain authoritative. */
xllm_result MdoModelComplete(xllm_client*, const xllm_request*,
    const xllm_stream_callbacks*, xllm_response**, xllm_error*);
/* Only for consumers that replace their draft after RESPONSE_START. Tools
 * must be dispatched after this function successfully returns a response. */
xllm_result MdoModelCompleteRestartable(xllm_client*, const xllm_request*,
    const xllm_stream_callbacks*, xllm_response**, xllm_error*);
xllm_result MdoModelCompleteRestartableObserved(xllm_client*, const xllm_request*,
    const xllm_stream_callbacks*, xllm_response**, xllm_error*, const MdoModelRetryObserver*);
const char* MdoModelErrorKind(const xllm_error*);
const char* MdoModelErrorMessage(const xllm_error*);
/* Local profile validation keeps a stable kind without parsing diagnostic
 * prose. The diagnostic is private; HTTP/provider failures never use this tag. */
void MdoModelProfileErrorInit(xllm_error*, const char* Kind,
    const char* Diagnostic);

bool MdoModelManagerInit(void);
void MdoModelManagerUnit(void);
bool MdoModelManagerReload(void);
uint64 MdoModelManagerGeneration(void);

MdoModelCatalog* MdoModelCatalogSnapshot(void);
/* One caller-owned, unpublished profile for onboarding. Key is copied into
 * memory only and securely erased with the catalog; no manager/vault writes. */
MdoModelCatalog* MdoModelCatalogDraft(const xvalue* Provider,
    const xvalue* Model, const char* Key);
MdoModelCatalog* MdoModelCatalogRef(MdoModelCatalog* pCatalog);
void MdoModelCatalogRelease(MdoModelCatalog* pCatalog);
size_t MdoModelCatalogProviderCount(const MdoModelCatalog* pCatalog);
size_t MdoModelCatalogModelCount(const MdoModelCatalog* pCatalog);
bool MdoModelCatalogProviderAt(const MdoModelCatalog* pCatalog,
    size_t Index, MdoProviderInfo* pInfo);
bool MdoModelCatalogProviderFind(const MdoModelCatalog* pCatalog,
    const char* ProviderId, MdoProviderInfo* pInfo);
bool MdoModelCatalogModelAt(const MdoModelCatalog* pCatalog,
    size_t Index, MdoModelInfo* pInfo);
bool MdoModelCatalogModelFind(const MdoModelCatalog* pCatalog,
    const char* ModelId, MdoModelInfo* pInfo);
bool MdoModelCatalogDefault(const MdoModelCatalog* pCatalog,
    MdoModelInfo* pInfo);

/* Builds a non-secret xllm profile for a selected wire protocol. All string
 * pointers remain borrowed from the retained catalog snapshot. */
bool MdoModelCatalogProfile(const MdoModelCatalog* pCatalog,
    const char* ModelId, MdoModelProtocol Protocol,
    xllm_model_profile* pProfile, xllm_error* pError);

uint32 MdoModelCatalogOutputBudget(const MdoModelCatalog*,const char*,const char*);

void MdoModelClientOptionsInit(MdoModelClientOptions* pOptions);
xllm_client* MdoModelClientCreate(const MdoModelCatalog* pCatalog,
    const MdoModelClientOptions* pOptions, MdoModelClientInfo* pInfo,
    xllm_error* pError);

const char* MdoModelProtocolName(MdoModelProtocol Protocol);
/* Caller owns the combined system/custom trust store. */
xx509store* MdoModelsLoadCaStore(cstr Path, xllm_error* Error);
struct MdoConfigTransportSettings;
/* Apply one optional proxy policy to the current global transport settings.
 * Caller first resolves a model's explicit "provider" selection. */
bool MdoModelProxySettings(const xvalue* Proxy,
    struct MdoConfigTransportSettings* Settings, xllm_error* Error);
bool MdoModelUsesSystemProxy(const MdoModelCatalog* Catalog, const char* ModelId);
xllm_provider MdoModelProtocolProvider(MdoModelProtocol Protocol);

#endif

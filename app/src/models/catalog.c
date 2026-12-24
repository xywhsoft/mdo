#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../include/mdo/config.h"
#include "../../include/mdo/model_headers.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/models.h"
#include "../../include/mdo/model_sampling.h"
#include "../../include/mdo/model_policy.h"
#include "../../include/mdo/secrets.h"
#include "../../include/mdo/version.h"

static void MdoModelsInstallWireHooks(xllm_client* Client);

#define MDO_MODELS_ERROR_DOMAIN "mdo.models"
#define MDO_MODELS_MAX_CONFIG_BYTES (1024u * 1024u)
#define MDO_MODELS_MAX_PROVIDERS 128u
#define MDO_MODELS_MAX_MODELS 512u
#define MDO_MODELS_MAX_REASONING_EFFORTS 7u

/* Built-in credentials are provisioned locally by the builder, never stored
 * in tracked source. Runtime environment/Home overrides take precedence. */

typedef struct MdoProviderEntry {
    char* Id;
    char* Name;
    char* Endpoints[3];
    char* CredentialReference;
    char* DraftCredential;
    xvalue* Http;
    xvalue* Proxy;
    uint32 TimeoutMilliseconds; /* Zero inherits the Agent request timeout. */
    MdoModelProtocolFlags Protocols;
    bool Builtin;
    bool Editable;
    bool Removable;
    bool VerifyPeer;
} MdoProviderEntry;

static uint32 MdoModelsProviderTimeout(const MdoProviderEntry* Provider)
{
    if (Provider->TimeoutMilliseconds) return Provider->TimeoutMilliseconds;
    MdoConfigAgentSettings Settings = { .Size = sizeof(Settings) };
    return (MdoConfigGetAgentSettings(&Settings) ? Settings.ModelRequestTimeoutSeconds :
        MDO_MODEL_REQUEST_TIMEOUT_DEFAULT_SECONDS) * 1000u;
}

typedef struct MdoModelEntry {
    char* Id;
    char* Name;
    char* ProviderId;
    char* WireModel;
    char** ReasoningEfforts;
    size_t ReasoningEffortCount;
    char* DefaultReasoningEffort;
    bool HasTemperature;
    double Temperature;
    xvalue* Proxy;
    xvalue* Policy;
    xvalue* Headers;
    MdoModelProtocolFlags Protocols;
    MdoModelProtocol DefaultProtocol;
    xllm_capability_flags Capabilities;
    xllm_window_mode WindowMode;
    uint64 ContextWindowTokens;
    uint64 MaxInputTokens;
    uint32 MaxOutputTokens;
    uint32 OutputReserveTokens;
    uint32 SummaryTokens;
    MdoModelAttachmentFlags Attachments;
    bool Builtin;
    bool Free;
    bool Editable;
    bool Removable;
    bool RequiresLogin;
} MdoModelEntry;

struct MdoModelCatalog {
    xatomic32 Refs;
    uint64 Generation;
    MdoProviderEntry* Providers;
    size_t ProviderCount;
    MdoModelEntry* Models;
    size_t ModelCount;
    size_t DefaultModelIndex;
    bool LoginCatalogReady;
};

typedef struct MdoModelCooldown {
    uint64 Member, Until;
    uint8 Key[XRT_SHA256_SIZE];
} MdoModelCooldown;

typedef struct MdoModelState {
    xmutex* Lock;
    xmutex* ReloadLock;
    xmutex* OnlineLock;
    MdoModelCatalog* Catalog;
    uint64 NextGeneration;
    bool Initialized;
    xvalue* OnlineCatalog;
    MdoModelCooldown Cooldowns[64];
} MdoModelState;

typedef struct MdoCapabilityName {
    const char* Name;
    xllm_capability_flags Flag;
} MdoCapabilityName;

static MdoModelState g_MdoModels;
static MdoModelOnlineAuthority g_MdoModelsOnline;
static MdoModelLocalAuthority g_MdoModelsLocal;
void MdoModelManagerSetLocalAuthority(const MdoModelLocalAuthority* A){if(A)g_MdoModelsLocal=*A;else memset(&g_MdoModelsLocal,0,sizeof(g_MdoModelsLocal));}
static bool MdoModelsLocalOwned(cstr Id){return g_MdoModelsLocal.Owned&&g_MdoModelsLocal.Owned(Id);}

static const MdoCapabilityName g_MdoCapabilities[] = {
    { "text-input", XLLM_CAP_TEXT_IN },
    { "tool-result-input", XLLM_CAP_TOOL_RESULT_IN },
    { "text-output", XLLM_CAP_TEXT_OUT },
    { "json-output", XLLM_CAP_JSON_OUT },
    { "tool-call-output", XLLM_CAP_TOOL_CALL_OUT },
    { "reasoning-output", XLLM_CAP_REASONING_OUT },
    { "streaming", XLLM_CAP_STREAM },
    { "reasoning-control", XLLM_CAP_REASONING_CONTROL },
    { "reasoning-replay", XLLM_CAP_REASONING_REPLAY },
    { "parallel-tool-calls", XLLM_CAP_PARALLEL_TOOL_CALL },
    { "max-completion-tokens", XLLM_CAP_MAX_COMPLETION_TOKENS },
    { "developer-role", XLLM_CAP_DEVELOPER_ROLE },
    { "media-input", XLLM_CAP_IMAGE_IN }
};

static void MdoModelsSetError(xerrkind Kind, cstr Message)
{
    xerror* pError = xrtErrorCreate(Kind, MDO_MODELS_ERROR_DOMAIN, 1,
        Message != NULL ? Message : "model catalog operation failed");
    if ( pError != NULL ) xrtSetErrorTake(pError);
}

static xstrview MdoModelsKey(cstr Text)
{
    return xrtStrView(Text);
}

static bool MdoModelsViewEqual(xstrview View, cstr Text)
{
    size_t Length = strlen(Text);
    return View.Size == Length && memcmp(View.Data, Text, Length) == 0;
}

static bool MdoModelsString(const xvalue* pValue, xstrview* pView)
{
    return pValue != NULL && xrtValueType(pValue) == XVALUE_STRING &&
        xrtValueGetString(pValue, pView);
}

static bool MdoModelsUnsigned(const xvalue* pValue, uint64* pResult)
{
    int64 Signed;
    if ( pValue == NULL ) return false;
    if ( xrtValueType(pValue) == XVALUE_UINT )
        return xrtValueGetUInt(pValue, pResult);
    if ( xrtValueType(pValue) != XVALUE_INT ||
         !xrtValueGetInt(pValue, &Signed) || Signed < 0 ) return false;
    *pResult = (uint64)Signed;
    return true;
}

static bool MdoModelsBool(const xvalue* pObject, cstr Name, bool* pValue)
{
    const xvalue* pItem = xrtValueObjectGet(pObject, MdoModelsKey(Name));
    return pItem != NULL && xrtValueType(pItem) == XVALUE_BOOL &&
        xrtValueGetBool(pItem, pValue);
}

static bool MdoModelsCopyString(const xvalue* pObject, cstr Name,
    char** ppValue, bool Required)
{
    xstrview View;
    const xvalue* pValue = xrtValueObjectGet(pObject, MdoModelsKey(Name));
    *ppValue = NULL;
    if ( pValue == NULL ) return !Required;
    if ( !MdoModelsString(pValue, &View) || View.Size == 0u ) return false;
    *ppValue = xrtStrDupN(View.Data, View.Size);
    return *ppValue != NULL;
}

const char* MdoModelProtocolName(MdoModelProtocol Protocol)
{
    switch ( Protocol ) {
    case MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS:
        return "openai-chat-completions";
    case MDO_MODEL_PROTOCOL_OPENAI_RESPONSES:
        return "openai-responses";
    case MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES:
        return "anthropic-messages";
    default:
        return NULL;
    }
}

xllm_provider MdoModelProtocolProvider(MdoModelProtocol Protocol)
{
    switch ( Protocol ) {
    case MDO_MODEL_PROTOCOL_OPENAI_RESPONSES:
        return XLLM_PROVIDER_OPENAI_RESPONSES;
    case MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES:
        return XLLM_PROVIDER_ANTHROPIC;
    case MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS:
    default:
        return XLLM_PROVIDER_OPENAI_COMPAT;
    }
}

static bool MdoModelsProtocol(xstrview View, MdoModelProtocol* pProtocol,
    MdoModelProtocolFlags* pFlag, size_t* pEndpointIndex)
{
    if ( MdoModelsViewEqual(View, "openai-chat-completions") ) {
        if ( pProtocol != NULL )
            *pProtocol = MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
        if ( pFlag != NULL ) *pFlag = MDO_MODEL_PROTOCOL_FLAG_CHAT_COMPLETIONS;
        if ( pEndpointIndex != NULL ) *pEndpointIndex = 0u;
        return true;
    }
    if ( MdoModelsViewEqual(View, "openai-responses") ) {
        if ( pProtocol != NULL )
            *pProtocol = MDO_MODEL_PROTOCOL_OPENAI_RESPONSES;
        if ( pFlag != NULL ) *pFlag = MDO_MODEL_PROTOCOL_FLAG_RESPONSES;
        if ( pEndpointIndex != NULL ) *pEndpointIndex = 1u;
        return true;
    }
    if ( MdoModelsViewEqual(View, "anthropic-messages") ) {
        if ( pProtocol != NULL )
            *pProtocol = MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES;
        if ( pFlag != NULL ) *pFlag = MDO_MODEL_PROTOCOL_FLAG_ANTHROPIC;
        if ( pEndpointIndex != NULL ) *pEndpointIndex = 2u;
        return true;
    }
    return false;
}

static MdoModelProtocolFlags MdoModelsProtocolFlag(MdoModelProtocol Protocol)
{
    switch ( Protocol ) {
    case MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS:
        return MDO_MODEL_PROTOCOL_FLAG_CHAT_COMPLETIONS;
    case MDO_MODEL_PROTOCOL_OPENAI_RESPONSES:
        return MDO_MODEL_PROTOCOL_FLAG_RESPONSES;
    case MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES:
        return MDO_MODEL_PROTOCOL_FLAG_ANTHROPIC;
    default:
        return 0u;
    }
}

static void MdoModelsProviderUnit(MdoProviderEntry* pProvider)
{
    size_t i;
    if ( pProvider == NULL ) return;
    xrtFree(pProvider->Id);
    xrtFree(pProvider->Name);
    for ( i = 0u; i < 3u; ++i ) xrtFree(pProvider->Endpoints[i]);
    xrtFree(pProvider->CredentialReference);
    MdoSecretRelease(&pProvider->DraftCredential);
    xrtValueRelease(pProvider->Proxy);
    xrtValueRelease(pProvider->Http);
    memset(pProvider, 0, sizeof(*pProvider));
}

static void MdoModelsModelUnit(MdoModelEntry* pModel)
{
    size_t i;
    if ( pModel == NULL ) return;
    xrtFree(pModel->Id);
    xrtFree(pModel->Name);
    xrtFree(pModel->ProviderId);
    xrtFree(pModel->WireModel);
    for ( i = 0u; i < pModel->ReasoningEffortCount; ++i )
        xrtFree(pModel->ReasoningEfforts[i]);
    xrtFree(pModel->ReasoningEfforts);
    xrtFree(pModel->DefaultReasoningEffort);
    xrtValueRelease(pModel->Proxy);
    xrtValueRelease(pModel->Headers);
    xrtValueRelease(pModel->Policy);
    memset(pModel, 0, sizeof(*pModel));
}

static MdoModelCatalog* MdoModelsCatalogCreate(uint64 Generation)
{
    MdoModelCatalog* pCatalog = (MdoModelCatalog*)xrtCalloc(1u,
        sizeof(*pCatalog));
    if ( pCatalog == NULL ) return NULL;
    xrtAtomic32Init(&pCatalog->Refs, 1u);
    pCatalog->Generation = Generation;
    pCatalog->DefaultModelIndex = SIZE_MAX;
    return pCatalog;
}

MdoModelCatalog* MdoModelCatalogRef(MdoModelCatalog* pCatalog)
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

void MdoModelCatalogRelease(MdoModelCatalog* pCatalog)
{
    uint32 Previous;
    size_t i;
    if ( pCatalog == NULL ) return;
    Previous = xrtAtomic32FetchSub(&pCatalog->Refs, 1u, XMEMORY_ACQ_REL);
    if ( Previous > 1u ) return;
    if ( Previous == 0u ) abort();
    for ( i = 0u; i < pCatalog->ProviderCount; ++i )
        MdoModelsProviderUnit(&pCatalog->Providers[i]);
    for ( i = 0u; i < pCatalog->ModelCount; ++i )
        MdoModelsModelUnit(&pCatalog->Models[i]);
    xrtFree(pCatalog->Providers);
    xrtFree(pCatalog->Models);
    xrtFree(pCatalog);
}

static MdoProviderEntry* MdoModelsFindProvider(const MdoModelCatalog* pCatalog,
    cstr ProviderId)
{
    size_t i;
    for ( i = 0u; i < pCatalog->ProviderCount; ++i )
        if ( strcmp(pCatalog->Providers[i].Id, ProviderId) == 0 )
            return &pCatalog->Providers[i];
    return NULL;
}

static MdoModelEntry* MdoModelsFindModel(MdoModelCatalog* pCatalog,
    cstr ModelId)
{
    size_t i;
    for ( i = 0u; i < pCatalog->ModelCount; ++i )
        if ( strcmp(pCatalog->Models[i].Id, ModelId) == 0 )
            return &pCatalog->Models[i];
    return NULL;
}

static bool MdoModelsRetiredOnlineId(cstr Id)
{ return !strcmp(Id,"ornith-1.5-35b") || !strcmp(Id,"ling-3.0-tiny") || !strcmp(Id,"ling-gpu"); }

static const MdoModelEntry* MdoModelsLookup(const MdoModelCatalog* Catalog, cstr Id)
{
    size_t i;
    for ( i = 0u; i < Catalog->ModelCount; ++i )
        if ( strcmp(Catalog->Models[i].Id, Id) == 0 ) return &Catalog->Models[i];
    /* Old saved Ornith sessions resolve only to an authenticated online entry. */
    if (MdoModelsRetiredOnlineId(Id))
        for (i=0u;i<Catalog->ModelCount;++i)
            if (Catalog->Models[i].RequiresLogin && !strcmp(Catalog->Models[i].Id,"mdo-online.ornith-1.5-35b"))return &Catalog->Models[i];
    return NULL;
}

bool MdoModelApplyRequestDefaults(const MdoModelCatalog* Catalog,cstr Id,xllm_request* Request)
{
    if(!Catalog||!Request)return false;
    const MdoModelEntry* Model=Id&&*Id?MdoModelsLookup(Catalog,Id):
        Catalog->DefaultModelIndex<Catalog->ModelCount?&Catalog->Models[Catalog->DefaultModelIndex]:NULL;
    if(!Model)return false;
    if(!Request->bHasTemperature&&Model->HasTemperature){Request->bHasTemperature=true;Request->fTemperature=Model->Temperature;}
    return true;
}

static bool MdoModelsParseProvider(const xvalue* pValue,
    MdoProviderEntry* pProvider)
{
    static const char* const EndpointNames[] = {
        "chat_completions", "responses", "anthropic_messages"
    };
    const xvalue* pEndpoints;
    const xvalue* pCredential;
    uint64 Timeout;
    size_t i;
    if ( !MdoModelsCopyString(pValue, "id", &pProvider->Id, true) ||
         !MdoModelsCopyString(pValue, "name", &pProvider->Name, true) ||
         !MdoModelsBool(pValue, "builtin", &pProvider->Builtin) ||
         !MdoModelsBool(pValue, "editable", &pProvider->Editable) ||
         !MdoModelsBool(pValue, "removable", &pProvider->Removable) ||
         !MdoModelsBool(pValue, "verify_peer", &pProvider->VerifyPeer) ||
         !MdoModelsUnsigned(xrtValueObjectGet(pValue,
            MdoModelsKey("timeout_ms")), &Timeout) ||
         Timeout == 0u || Timeout > UINT32_MAX ) return false;
    if (!MdoHeaderConfigValid(pValue,false)) return false;
    const char* HttpFields[]={"auth_mode","auth_header","headers"};
    for (i=0; i<3; ++i) {
        xvalue* Field=xrtValueObjectGet(pValue,MdoModelsKey(HttpFields[i]));
        if (!Field) continue;
        if (pProvider->Builtin) return false;
        if (!pProvider->Http) pProvider->Http=xrtValueObject();
        xvalue* Copy=xrtValueDeepClone(Field);
        if (!pProvider->Http || !Copy || !xrtValueObjectSetTake(pProvider->Http,MdoModelsKey(HttpFields[i]),&Copy)) {
            xrtValueRelease(Copy); return false;
        }
    }
    pProvider->TimeoutMilliseconds = (uint32)Timeout;
    pEndpoints = xrtValueObjectGet(pValue, MdoModelsKey("endpoints"));
    if ( xrtValueType(pEndpoints) != XVALUE_OBJECT ) return false;
    for ( i = 0u; i < 3u; ++i ) {
        const xvalue* pEndpoint = xrtValueObjectGet(pEndpoints,
            MdoModelsKey(EndpointNames[i]));
        xstrview View;
        if ( pEndpoint == NULL ) continue;
        if ( !MdoModelsString(pEndpoint, &View) || View.Size == 0u )
            return false;
        pProvider->Endpoints[i] = xrtStrDupN(View.Data, View.Size);
        if ( pProvider->Endpoints[i] == NULL ) return false;
        pProvider->Protocols |= (MdoModelProtocolFlags)(1u << i);
    }
    pCredential = xrtValueObjectGet(pValue, MdoModelsKey("credential"));
    if ( pCredential != NULL &&
         !MdoModelsCopyString(pCredential, "secret_ref",
            &pProvider->CredentialReference, true) ) return false;
    const xvalue* Proxy = xrtValueObjectGet(pValue, MdoModelsKey("proxy"));
    if (Proxy) {
        if (!MdoConfigModelProxyValid(Proxy, false)) return false;
        pProvider->Proxy = xrtValueDeepClone(Proxy);
        if (!pProvider->Proxy) return false;
    }
    return pProvider->Protocols != 0u;
}

static bool MdoModelsParseCapabilities(const xvalue* pArray,
    xllm_capability_flags* pCapabilities)
{
    xllm_capability_flags Flags = 0u;
    size_t i;
    size_t j;
    if ( xrtValueType(pArray) != XVALUE_ARRAY ) return false;
    for ( i = 0u; i < xrtValueCount(pArray); ++i ) {
        xstrview View;
        bool Found = false;
        if ( !MdoModelsString(xrtValueArrayGet(pArray, i), &View) )
            return false;
        for ( j = 0u; j < sizeof(g_MdoCapabilities) /
                sizeof(g_MdoCapabilities[0]); ++j ) {
            if ( !MdoModelsViewEqual(View, g_MdoCapabilities[j].Name) )
                continue;
            if ( (Flags & g_MdoCapabilities[j].Flag) != 0u ) return false;
            Flags |= g_MdoCapabilities[j].Flag;
            Found = true;
            break;
        }
        if ( !Found ) return false;
    }
    *pCapabilities = Flags;
    return true;
}

static bool MdoModelsParseProtocols(const xvalue* pArray,
    MdoModelProtocolFlags* pProtocols)
{
    MdoModelProtocolFlags Flags = 0u;
    size_t i;
    if ( xrtValueType(pArray) != XVALUE_ARRAY ) return false;
    for ( i = 0u; i < xrtValueCount(pArray); ++i ) {
        xstrview View;
        MdoModelProtocolFlags Flag;
        if ( !MdoModelsString(xrtValueArrayGet(pArray, i), &View) ||
             !MdoModelsProtocol(View, NULL, &Flag, NULL) ||
             (Flags & Flag) != 0u ) return false;
        Flags |= Flag;
    }
    *pProtocols = Flags;
    return Flags != 0u;
}

static bool MdoModelsParseReasoningEfforts(const xvalue* pArray,
    MdoModelEntry* pModel)
{
    size_t i;
    if ( xrtValueType(pArray) != XVALUE_ARRAY ||
         xrtValueCount(pArray) == 0u ||
         xrtValueCount(pArray) > MDO_MODELS_MAX_REASONING_EFFORTS )
        return false;
    pModel->ReasoningEffortCount = xrtValueCount(pArray);
    pModel->ReasoningEfforts = (char**)xrtCalloc(
        pModel->ReasoningEffortCount, sizeof(*pModel->ReasoningEfforts));
    if ( pModel->ReasoningEfforts == NULL ) return false;
    for ( i = 0u; i < pModel->ReasoningEffortCount; ++i ) {
        xstrview View;
        if ( !MdoModelsString(xrtValueArrayGet(pArray, i), &View) )
            return false;
        pModel->ReasoningEfforts[i] = xrtStrDupN(View.Data, View.Size);
        if ( pModel->ReasoningEfforts[i] == NULL ) return false;
    }
    return true;
}

static bool MdoModelsParseAttachments(const xvalue* pArray,
    MdoModelAttachmentFlags* pAttachments)
{
    MdoModelAttachmentFlags Flags = 0u;
    size_t i;
    if ( xrtValueType(pArray) != XVALUE_ARRAY ) return false;
    for ( i = 0u; i < xrtValueCount(pArray); ++i ) {
        xstrview View;
        MdoModelAttachmentFlags Flag;
        if ( !MdoModelsString(xrtValueArrayGet(pArray, i), &View) )
            return false;
        if ( MdoModelsViewEqual(View, "image") )
            Flag = MDO_MODEL_ATTACHMENT_IMAGE;
        else if ( MdoModelsViewEqual(View, "audio") )
            Flag = MDO_MODEL_ATTACHMENT_AUDIO;
        else if ( MdoModelsViewEqual(View, "file") )
            Flag = MDO_MODEL_ATTACHMENT_FILE;
        else return false;
        if ( (Flags & Flag) != 0u ) return false;
        Flags |= Flag;
    }
    *pAttachments = Flags;
    return true;
}

static bool MdoModelsParseModel(const xvalue* pValue,
    MdoModelCatalog* pCatalog, MdoModelEntry* pModel)
{
    const xvalue* pWindow;
    xstrview View;
    uint64 Context;
    uint64 MaxInput;
    uint64 MaxOutput;
    uint64 Reserve;
    uint64 Summary;
    if ( !MdoModelsCopyString(pValue, "id", &pModel->Id, true) ||
         !MdoModelsCopyString(pValue, "name", &pModel->Name, true) ||
         !MdoModelsCopyString(pValue, "provider", &pModel->ProviderId, true) ||
         !MdoModelsCopyString(pValue, "wire_model", &pModel->WireModel, true) ||
         !MdoModelsBool(pValue, "builtin", &pModel->Builtin) ||
         !MdoModelsBool(pValue, "free", &pModel->Free) ||
         !MdoModelsBool(pValue, "editable", &pModel->Editable) ||
         !MdoModelsBool(pValue, "removable", &pModel->Removable) ||
         MdoModelsFindProvider(pCatalog, pModel->ProviderId) == NULL ||
         !MdoModelsParseProtocols(xrtValueObjectGet(pValue,
            MdoModelsKey("protocols")), &pModel->Protocols) ||
         !MdoModelsString(xrtValueObjectGet(pValue,
            MdoModelsKey("default_protocol")), &View) ||
         !MdoModelsProtocol(View, &pModel->DefaultProtocol, NULL, NULL) ||
         (pModel->Protocols & MdoModelsProtocolFlag(
            pModel->DefaultProtocol)) == 0u ||
         !MdoModelsParseCapabilities(xrtValueObjectGet(pValue,
            MdoModelsKey("capabilities")), &pModel->Capabilities) ) return false;
    pWindow = xrtValueObjectGet(pValue, MdoModelsKey("window"));
    if ( xrtValueType(pWindow) != XVALUE_OBJECT ||
         !MdoModelsString(xrtValueObjectGet(pWindow,
            MdoModelsKey("mode")), &View) ) return false;
    if ( MdoModelsViewEqual(View, "shared-context") )
        pModel->WindowMode = XLLM_WINDOW_SHARED_CONTEXT;
    else if ( MdoModelsViewEqual(View, "split-input-output") )
        pModel->WindowMode = XLLM_WINDOW_SPLIT_INPUT_OUTPUT;
    else return false;
    if ( !MdoModelsUnsigned(xrtValueObjectGet(pWindow,
            MdoModelsKey("context_tokens")), &Context) ||
         !MdoModelsUnsigned(xrtValueObjectGet(pWindow,
            MdoModelsKey("max_input_tokens")), &MaxInput) ||
         !MdoModelsUnsigned(xrtValueObjectGet(pWindow,
            MdoModelsKey("max_output_tokens")), &MaxOutput) ||
         !MdoModelsUnsigned(xrtValueObjectGet(pWindow,
            MdoModelsKey("output_reserve_tokens")), &Reserve) ||
         !MdoModelsUnsigned(xrtValueObjectGet(pWindow,
            MdoModelsKey("summary_tokens")), &Summary) ||
         MaxOutput > UINT32_MAX || Reserve > UINT32_MAX ||
         Summary > UINT32_MAX ) return false;
    pModel->ContextWindowTokens = Context;
    pModel->MaxInputTokens = MaxInput;
    pModel->MaxOutputTokens = MdoModelPolicyLimit(pValue);
    pModel->Policy=xrtValueDeepClone(pValue);
    if(!pModel->Policy)return false;
    pModel->OutputReserveTokens = (uint32)Reserve;
    pModel->SummaryTokens = (uint32)Summary;
    if ( !MdoModelsParseReasoningEfforts(xrtValueObjectGet(pValue,
            MdoModelsKey("reasoning_efforts")), pModel) ||
         !MdoModelsCopyString(pValue, "default_reasoning_effort",
            &pModel->DefaultReasoningEffort, true) ||
         !MdoModelsParseAttachments(xrtValueObjectGet(pValue,
            MdoModelsKey("attachments")), &pModel->Attachments) ) return false;
    if((pModel->Capabilities&XLLM_CAP_IMAGE_IN)||(pModel->Attachments&MDO_MODEL_ATTACHMENT_IMAGE)){
        pModel->Capabilities|=XLLM_CAP_IMAGE_IN;pModel->Attachments|=MDO_MODEL_ATTACHMENT_IMAGE;
    }
    const xvalue* Temperature=xrtValueObjectGet(pValue,MdoModelsKey("temperature"));
    pModel->HasTemperature=Temperature!=NULL;
    if(Temperature&&!MdoModelTemperatureRead(Temperature,&pModel->Temperature))return false;
    if (!MdoHeaderConfigValid(pValue,true)) return false;
    const xvalue* Headers=xrtValueObjectGet(pValue,MdoModelsKey("headers"));
    if (Headers) {
        if (pModel->Builtin || MdoModelsFindProvider(pCatalog,pModel->ProviderId)->Builtin) return false;
        pModel->Headers=xrtValueDeepClone(Headers);
        if (!pModel->Headers) return false;
    }
    const xvalue* Proxy = xrtValueObjectGet(pValue, MdoModelsKey("proxy"));
    if (Proxy) {
        if (!MdoConfigModelProxyValid(Proxy, true)) return false;
        pModel->Proxy = xrtValueDeepClone(Proxy);
        if (!pModel->Proxy) return false;
    }
    return true;
}

MdoModelCatalog* MdoModelCatalogDraft(const xvalue* Provider, const xvalue* Model, cstr Key)
{
    MdoModelCatalog* Catalog = MdoModelsCatalogCreate(0u);
    if (!Catalog) return NULL;
    Catalog->Providers = xrtCalloc(1u, sizeof(*Catalog->Providers));
    if (!Catalog->Providers) goto fail;
    Catalog->ProviderCount = 1u;
    Catalog->Models = xrtCalloc(1u, sizeof(*Catalog->Models));
    if (!Catalog->Models) goto fail;
    Catalog->ModelCount = 1u;
    if (!MdoModelsParseProvider(Provider, Catalog->Providers) || Catalog->Providers[0].Builtin ||
        !MdoModelsParseModel(Model, Catalog, Catalog->Models) || Catalog->Models[0].Builtin) goto fail;
    if (Key) {
        if (strlen(Key) > 4096u) goto fail;
        Catalog->Providers[0].DraftCredential = xrtStrDup(Key);
        if (!Catalog->Providers[0].DraftCredential) goto fail;
    }
    Catalog->DefaultModelIndex = 0u;
    return Catalog;
fail:
    MdoModelCatalogRelease(Catalog); return NULL;
}

#include "online_catalog.inc.c"
#include "local_catalog.inc.c"
static MdoModelCatalog* MdoModelsBuildCandidate(uint64 Generation)
{
    xjsonreadconfig JsonConfig;
    MdoModelCatalog* pCatalog = NULL;
    xvalue* pRoot = NULL;
    const xvalue* pModels;
    const xvalue* pProviders;
    const xvalue* pItems;
    xstrview DefaultId;
    str Json = NULL;
    size_t JsonBytes = 0u;
    size_t i;

    Json = MdoConfigEffectiveJson(&JsonBytes);
    if ( Json == NULL ) return NULL;
    xrtJsonReadConfigInit(&JsonConfig);
    JsonConfig.MaxInputBytes = MDO_MODELS_MAX_CONFIG_BYTES;
    JsonConfig.MaxDepth = 64u;
    JsonConfig.MaxValues = 16384u;
    JsonConfig.MaxContainerItems = 8192u;
    pRoot = xrtJsonRead(xrtStrViewN(Json, JsonBytes), &JsonConfig);
    xrtFree(Json);
    if ( pRoot == NULL ) return NULL;
    pModels = xrtValueObjectGet(pRoot, MdoModelsKey("models"));
    if ( xrtValueType(pModels) != XVALUE_OBJECT ) goto fail;
    pProviders = xrtValueObjectGet(pModels, MdoModelsKey("providers"));
    pItems = xrtValueObjectGet(pModels, MdoModelsKey("items"));
    if ( xrtValueType(pProviders) != XVALUE_ARRAY ||
         xrtValueCount(pProviders) > MDO_MODELS_MAX_PROVIDERS ||
         xrtValueType(pItems) != XVALUE_ARRAY ||
         xrtValueCount(pItems) > MDO_MODELS_MAX_MODELS ||
         !MdoModelsString(xrtValueObjectGet(pModels,
            MdoModelsKey("default_model")), &DefaultId) ) goto fail;
    pCatalog = MdoModelsCatalogCreate(Generation);
    if ( pCatalog == NULL ) goto fail;
    pCatalog->ProviderCount = xrtValueCount(pProviders);
    pCatalog->Providers = (MdoProviderEntry*)xrtCalloc(
        pCatalog->ProviderCount, sizeof(*pCatalog->Providers));
    if ( pCatalog->ProviderCount && pCatalog->Providers == NULL ) goto fail;
    for ( i = 0u; i < pCatalog->ProviderCount; ++i ) {
        if ( !MdoModelsParseProvider(xrtValueArrayGet(pProviders, i),
                &pCatalog->Providers[i]) ||
             MdoModelsFindProvider(pCatalog, pCatalog->Providers[i].Id) !=
                &pCatalog->Providers[i] ) goto fail;
    }
    pCatalog->Models = (MdoModelEntry*)xrtCalloc(xrtValueCount(pItems),
        sizeof(*pCatalog->Models));
    if ( xrtValueCount(pItems) && pCatalog->Models == NULL ) goto fail;
    for ( i = 0u; i < xrtValueCount(pItems); ++i ) {
        bool Enabled = true;
        const xvalue* Item = xrtValueArrayGet(pItems, i);
        if (xrtValueObjectHas(Item, MdoModelsKey("enabled")) &&
            (!xrtValueGetBool(xrtValueObjectGet(Item, MdoModelsKey("enabled")), &Enabled) || !Enabled)) continue;
        size_t Index = pCatalog->ModelCount++;
        MdoModelEntry* pModel = &pCatalog->Models[Index];
        if ( !MdoModelsParseModel(xrtValueArrayGet(pItems, i), pCatalog,
                pModel) || MdoModelsFindModel(pCatalog, pModel->Id) != pModel )
            goto fail;
        if ( strlen(pModel->Id) == DefaultId.Size &&
             memcmp(pModel->Id, DefaultId.Data, DefaultId.Size) == 0 )
            pCatalog->DefaultModelIndex = Index;
    }
    if (DefaultId.Size && pCatalog->DefaultModelIndex == SIZE_MAX) goto fail;
    xrtMutexLock(g_MdoModels.Lock);
    xvalue* Online=g_MdoModels.OnlineCatalog?xrtValueClone(g_MdoModels.OnlineCatalog):NULL;
    xrtMutexUnlock(g_MdoModels.Lock);
    bool Merged=MdoModelsMergeOnline(pCatalog,Online);xrtValueRelease(Online);if(!Merged)goto fail;
    if(!MdoModelsMergeLocal(pCatalog))goto fail;
    if(pCatalog->DefaultModelIndex==SIZE_MAX && pCatalog->ModelCount)pCatalog->DefaultModelIndex=0u;
    xrtValueRelease(pRoot);
    return pCatalog;

fail:
    MdoModelCatalogRelease(pCatalog);
    xrtValueRelease(pRoot);
    if ( xrtGetError() == NULL )
        MdoModelsSetError(XERR_ARGUMENT, "effective model configuration is invalid");
    return NULL;
}

bool MdoModelManagerReload(void)
{
    MdoModelCatalog* pCandidate;
    MdoModelCatalog* pOld;
    uint64 Generation;
    if ( g_MdoModels.ReloadLock == NULL ||
         !xrtMutexLock(g_MdoModels.ReloadLock) ) {
        MdoModelsSetError(XERR_STATE, "model manager is not initialized");
        return false;
    }
    if ( !xrtMutexLock(g_MdoModels.Lock) ) {
        (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
        MdoModelsSetError(XERR_STATE, "model manager is not initialized");
        return false;
    }
    if ( !g_MdoModels.Initialized ) {
        (void)xrtMutexUnlock(g_MdoModels.Lock);
        (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
        MdoModelsSetError(XERR_STATE, "model manager is not initialized");
        return false;
    }
    Generation = g_MdoModels.NextGeneration + 1u;
    (void)xrtMutexUnlock(g_MdoModels.Lock);
    pCandidate = MdoModelsBuildCandidate(Generation);
    if ( pCandidate == NULL ) {
        (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
        return false;
    }
    if ( !xrtMutexLock(g_MdoModels.Lock) ) {
        MdoModelCatalogRelease(pCandidate);
        (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
        MdoModelsSetError(XERR_STATE, "model manager stopped during reload");
        return false;
    }
    if ( !g_MdoModels.Initialized ) {
        (void)xrtMutexUnlock(g_MdoModels.Lock);
        MdoModelCatalogRelease(pCandidate);
        (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
        MdoModelsSetError(XERR_STATE, "model manager stopped during reload");
        return false;
    }
    pOld = g_MdoModels.Catalog;
    g_MdoModels.Catalog = MdoModelCatalogRef(pCandidate);
    g_MdoModels.NextGeneration = Generation;
    (void)xrtMutexUnlock(g_MdoModels.Lock);
    MdoModelCatalogRelease(pOld);
    MdoModelCatalogRelease(pCandidate);
    (void)xrtMutexUnlock(g_MdoModels.ReloadLock);
    return true;
}

bool MdoModelManagerInit(void)
{
    if ( g_MdoModels.Initialized ) return true;
    memset(&g_MdoModels, 0, sizeof(g_MdoModels));
    g_MdoModels.Lock = xrtMutexCreate();
    g_MdoModels.ReloadLock = xrtMutexCreate();
    g_MdoModels.OnlineLock=xrtMutexCreate();
    g_MdoModels.Catalog = MdoModelsCatalogCreate(0u);
    if ( g_MdoModels.Lock == NULL || g_MdoModels.ReloadLock == NULL || g_MdoModels.OnlineLock==NULL ||
         g_MdoModels.Catalog == NULL ) {
        MdoModelManagerUnit();
        MdoModelsSetError(XERR_MEMORY, "cannot allocate model manager state");
        return false;
    }
    g_MdoModels.Initialized = true;
    if ( !MdoModelManagerReload() ) {
        MdoModelManagerUnit();
        return false;
    }
    return true;
}

void MdoModelManagerUnit(void)
{
    MdoModelCatalog* pCatalog = g_MdoModels.Catalog;
    xmutex* pLock = g_MdoModels.Lock;
    xmutex* pReloadLock = g_MdoModels.ReloadLock;
    xmutex* pOnlineLock=g_MdoModels.OnlineLock;
    xrtValueRelease(g_MdoModels.OnlineCatalog);
    memset(&g_MdoModels, 0, sizeof(g_MdoModels));
    MdoModelCatalogRelease(pCatalog);
    if ( pLock != NULL ) xrtMutexDestroy(pLock);
    if ( pReloadLock != NULL ) xrtMutexDestroy(pReloadLock);
    if(pOnlineLock)xrtMutexDestroy(pOnlineLock);
}

uint64 MdoModelManagerGeneration(void)
{
    uint64 Generation = 0u;
    if ( g_MdoModels.Lock != NULL && xrtMutexLock(g_MdoModels.Lock) ) {
        Generation = g_MdoModels.NextGeneration;
        (void)xrtMutexUnlock(g_MdoModels.Lock);
    }
    return Generation;
}

MdoModelCatalog* MdoModelCatalogSnapshot(void)
{
    MdoModelCatalog* pCatalog = NULL;
    if ( g_MdoModels.Lock != NULL && xrtMutexLock(g_MdoModels.Lock) ) {
        pCatalog = MdoModelCatalogRef(g_MdoModels.Catalog);
        (void)xrtMutexUnlock(g_MdoModels.Lock);
    }
    return pCatalog;
}

size_t MdoModelCatalogProviderCount(const MdoModelCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->ProviderCount : 0u;
}

size_t MdoModelCatalogModelCount(const MdoModelCatalog* pCatalog)
{
    return pCatalog != NULL ? pCatalog->ModelCount : 0u;
}

static bool MdoModelsProviderInfo(const MdoModelCatalog* pCatalog,
    const MdoProviderEntry* pProvider, MdoProviderInfo* pInfo)
{
    if ( pInfo == NULL || pInfo->Size < sizeof(*pInfo) ) return false;
    pInfo->Generation = pCatalog->Generation;
    pInfo->Builtin = pProvider->Builtin;
    pInfo->Editable = pProvider->Editable;
    pInfo->Removable = pProvider->Removable;
    pInfo->VerifyPeer = pProvider->VerifyPeer;
    pInfo->HasCredentialReference = pProvider->CredentialReference != NULL;
    pInfo->Id = pProvider->Id;
    pInfo->Name = pProvider->Name;
    pInfo->TimeoutMilliseconds = MdoModelsProviderTimeout(pProvider);
    pInfo->Protocols = pProvider->Protocols;
    pInfo->ChatCompletionsEndpoint = pProvider->Endpoints[0];
    pInfo->ResponsesEndpoint = pProvider->Endpoints[1];
    pInfo->AnthropicMessagesEndpoint = pProvider->Endpoints[2];
    return true;
}

bool MdoModelCatalogProviderAt(const MdoModelCatalog* pCatalog,
    size_t Index, MdoProviderInfo* pInfo)
{
    return pCatalog != NULL && Index < pCatalog->ProviderCount &&
        MdoModelsProviderInfo(pCatalog, &pCatalog->Providers[Index], pInfo);
}

bool MdoModelCatalogProviderFind(const MdoModelCatalog* pCatalog,
    const char* ProviderId, MdoProviderInfo* pInfo)
{
    size_t i;
    if ( pCatalog == NULL || ProviderId == NULL ) return false;
    for ( i = 0u; i < pCatalog->ProviderCount; ++i )
        if ( strcmp(pCatalog->Providers[i].Id, ProviderId) == 0 )
            return MdoModelsProviderInfo(pCatalog, &pCatalog->Providers[i],
                pInfo);
    return false;
}

static bool MdoModelsModelInfo(const MdoModelCatalog* pCatalog,
    const MdoModelEntry* pModel, MdoModelInfo* pInfo)
{
    if ( pInfo == NULL || pInfo->Size < sizeof(*pInfo) ) return false;
    pInfo->Generation = pCatalog->Generation;
    pInfo->Builtin = pModel->Builtin;
    pInfo->Free = pModel->Free;
    pInfo->RequiresLogin = pModel->RequiresLogin || MdoModelIsOnline(pCatalog,pModel->Id);
    pInfo->Editable = pModel->Editable;
    pInfo->Removable = pModel->Removable;
    pInfo->Id = pModel->Id;
    pInfo->Name = pModel->Name;
    pInfo->ProviderId = pModel->ProviderId;
    pInfo->WireModel = pModel->WireModel;
    pInfo->Protocols = pModel->Protocols;
    pInfo->DefaultProtocol = pModel->DefaultProtocol;
    pInfo->Capabilities = pModel->Capabilities;
    pInfo->WindowMode = pModel->WindowMode;
    pInfo->ContextWindowTokens = pModel->ContextWindowTokens;
    pInfo->MaxInputTokens = pModel->MaxInputTokens;
    pInfo->MaxOutputTokens = pModel->MaxOutputTokens;
    pInfo->OutputReserveTokens = pModel->OutputReserveTokens;
    pInfo->SummaryTokens = pModel->SummaryTokens;
    pInfo->ReasoningEfforts = (const char* const*)pModel->ReasoningEfforts;
    pInfo->ReasoningEffortCount = pModel->ReasoningEffortCount;
    pInfo->DefaultReasoningEffort = pModel->DefaultReasoningEffort;
    pInfo->Attachments = pModel->Attachments;
    return true;
}

bool MdoModelCatalogModelAt(const MdoModelCatalog* pCatalog,
    size_t Index, MdoModelInfo* pInfo)
{
    return pCatalog != NULL && Index < pCatalog->ModelCount &&
        MdoModelsModelInfo(pCatalog, &pCatalog->Models[Index], pInfo);
}

bool MdoModelCatalogModelFind(const MdoModelCatalog* pCatalog,
    const char* ModelId, MdoModelInfo* pInfo)
{
    const MdoModelEntry* Model;
    if ( pCatalog == NULL || ModelId == NULL ) return false;
    Model = MdoModelsLookup(pCatalog, ModelId);
    return Model != NULL && MdoModelsModelInfo(pCatalog, Model, pInfo);
}

bool MdoModelCatalogDefault(const MdoModelCatalog* pCatalog,
    MdoModelInfo* pInfo)
{
    return pCatalog != NULL &&
        pCatalog->DefaultModelIndex < pCatalog->ModelCount &&
        MdoModelsModelInfo(pCatalog,
            &pCatalog->Models[pCatalog->DefaultModelIndex], pInfo);
}

static void MdoModelsProfileError(xllm_error* pError, cstr Message)
{
    if ( pError == NULL ) return;
    xllmErrorInit(pError);
    pError->eCode = XLLM_ERROR_INVALID_ARGUMENT;
    snprintf(pError->sMessage, sizeof(pError->sMessage), "%s", Message);
}

xx509store* MdoModelsLoadCaStore(cstr Path, xllm_error* Error)
{
    xfile File = NULL;
    xfileinfo Info;
    xx509store* Validation = NULL;
    xx509store* Store = NULL;
    char* Pem = NULL;
    size_t Added = 0u;
    bool Ok = false;

    File = MdoHomeOpenRead(Path);
    if ( File == NULL ) {
        xrtClearError();
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable",
            "custom CA file is unavailable in the portable Home");
        return NULL;
    }
    memset(&Info, 0, sizeof(Info));
    if ( !xrtFileStat(File, &Info) ||
         (Info.Available & XFILE_INFO_SIZE) == 0u ||
         Info.Size == 0u || Info.Size > 1024u * 1024u ) {
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable",
            "custom CA file must be a nonempty PEM file below 1 MiB");
        goto done;
    }
    Pem = (char*)xrtMalloc((size_t)Info.Size + 1u);
    if ( Pem == NULL ) {
        MdoModelsProfileError(Error, "cannot allocate custom CA file");
        if ( Error != NULL ) Error->eCode = XLLM_ERROR_OUT_OF_MEMORY;
        goto done;
    }
    if ( !xrtReadFull(File, Pem, (size_t)Info.Size, NULL) ) {
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable", "cannot read custom CA file");
        goto done;
    }
    Pem[Info.Size] = '\0';
    if ( memchr(Pem, '\0', (size_t)Info.Size) != NULL ) {
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable",
            "custom CA file contains no valid PEM certificates");
        goto done;
    }
    Validation = xrtX509StoreCreate();
    if ( Validation == NULL ) {
        MdoModelsProfileError(Error, "cannot validate custom CA file");
        if ( Error != NULL ) Error->eCode = XLLM_ERROR_OUT_OF_MEMORY;
        goto done;
    }
    if ( !xrtX509StoreAddPem(Validation, Pem, (size_t)Info.Size, &Added) ||
         Added == 0u ) {
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable",
            "custom CA file contains no valid PEM certificates");
        goto done;
    }
    /* The custom anchors extend system trust. A PEM already present in the
     * system store is still valid even when the second import adds zero. */
    Store = xrtX509StoreSystem();
    if ( Store == NULL ) {
        xrtClearError();
        Store = xrtX509StoreCreate();
    }
    if ( Store == NULL ||
         !xrtX509StoreAddPem(Store, Pem, (size_t)Info.Size, NULL) ) {
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable",
            "cannot combine system and custom CA certificates");
        goto done;
    }
    Ok = true;

done:
    xrtX509StoreFree(Validation);
    if ( !xrtClose(File) ) {
        Ok = false;
        MdoModelProfileErrorInit(Error, "profile_ca_unavailable", "cannot close custom CA file");
    }
    xrtFree(Pem);
    if ( !Ok ) { xrtClearError(); xrtX509StoreFree(Store); Store = NULL; }
    return Store;
}

bool MdoModelCatalogProfile(const MdoModelCatalog* pCatalog,
    const char* ModelId, MdoModelProtocol Protocol,
    xllm_model_profile* pProfile, xllm_error* pError)
{
    const MdoModelEntry* pModel = NULL;
    MdoModelProtocolFlags Flag;
    if ( pCatalog == NULL || pProfile == NULL ) {
        MdoModelsProfileError(pError, "catalog and profile output are required");
        return false;
    }
    if(!MdoModelCatalogCheckLogin(pCatalog,ModelId,pError))return false;
    if ( ModelId == NULL || ModelId[0] == '\0' ) {
        if ( pCatalog->DefaultModelIndex < pCatalog->ModelCount )
            pModel = &pCatalog->Models[pCatalog->DefaultModelIndex];
    } else {
        pModel = MdoModelsLookup(pCatalog, ModelId);
    }
    if ( pModel == NULL ) {
        MdoModelProfileErrorInit(pError, "profile_model_missing", "model was not found");
        return false;
    }
    if ( Protocol == 0 ) Protocol = pModel->DefaultProtocol;
    Flag = MdoModelsProtocolFlag(Protocol);
    if ( Flag == 0u || (pModel->Protocols & Flag) == 0u ) {
        MdoModelProfileErrorInit(pError, "profile_protocol_unsupported", "model does not support the selected protocol");
        return false;
    }
    xllmModelProfileInit(pProfile);
    pProfile->sId = pModel->Id;
    pProfile->sModel = pModel->WireModel;
    pProfile->eProvider = MdoModelProtocolProvider(Protocol);
    /* GLM shares Chat's endpoint but requires assistant reasoning replay and
     * thinking/tool-stream fields. The gateway preserves that wire contract. */
    if ( Protocol == MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS &&
         !strcmp(pModel->ProviderId, "mdo-online") &&
         !strncmp(pModel->WireModel, "glm-", 4u) )
        pProfile->eProvider = XLLM_PROVIDER_GLM;
    pProfile->uCapabilities = pModel->Capabilities;
    pProfile->eWindowMode = pModel->WindowMode;
    pProfile->uContextWindowTokens = pModel->ContextWindowTokens;
    pProfile->uMaxInputTokens = pModel->MaxInputTokens;
    pProfile->uMaxOutputTokens = pModel->MaxOutputTokens;
    pProfile->uRecommendedOutputReserveTokens =
        pModel->OutputReserveTokens;
    pProfile->uRecommendedSummaryTokens = pModel->SummaryTokens;
    return xllmModelProfileValidate(pProfile, pError);
}

void MdoModelClientOptionsInit(MdoModelClientOptions* pOptions)
{
    if ( pOptions == NULL ) return;
    memset(pOptions, 0, sizeof(*pOptions));
    pOptions->Size = sizeof(*pOptions);
}

static bool MdoModelsReasoningSupported(const MdoModelEntry* pModel,
    cstr Effort)
{
    size_t i;
    if ( pModel->ReasoningEffortCount == 0u )
        return Effort == NULL || Effort[0] == '\0';
    for ( i = 0u; i < pModel->ReasoningEffortCount; ++i )
        if ( strcmp(pModel->ReasoningEfforts[i], Effort) == 0 ) return true;
    return false;
}

static bool MdoModelsEndpointIndex(MdoModelProtocol Protocol, size_t* pIndex)
{
    switch ( Protocol ) {
    case MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS:
        *pIndex = 0u;
        return true;
    case MDO_MODEL_PROTOCOL_OPENAI_RESPONSES:
        *pIndex = 1u;
        return true;
    case MDO_MODEL_PROTOCOL_ANTHROPIC_MESSAGES:
        *pIndex = 2u;
        return true;
    default:
        return false;
    }
}

static char* MdoModelsResolveEndpoint(cstr Endpoint, xllm_error* pError)
{
    char* Result=NULL;size_t Length;
    if(!Endpoint || !strncmp(Endpoint,"builtin:",8u)){
        MdoModelProfileErrorInit(pError,"profile_endpoint_invalid","Configure a provider endpoint or sign in to use online models");return NULL;
    }
    Result=xrtStrDup(Endpoint);
    if(!Result){MdoModelsProfileError(pError,"cannot allocate model endpoint");if(pError)pError->eCode=XLLM_ERROR_OUT_OF_MEMORY;return NULL;}
    Length = strlen(Result);
    if ( Length == 0u || Length > 2048u || strchr(Result, '\r') != NULL ||
         strchr(Result, '\n') != NULL ) {
        xrtFree(Result);
        MdoModelProfileErrorInit(pError, "profile_endpoint_invalid", "model endpoint is invalid");
        return NULL;
    }
    return Result;
}

static char* MdoModelsResolveCredential(const MdoProviderEntry* pProvider,
    xllm_error* pError)
{
    char* Secret = NULL;
    const xerror* pRuntimeError;
    cstr Message;
    if (pProvider->DraftCredential) return xrtStrDup(pProvider->DraftCredential);
    if ( pProvider->CredentialReference == NULL ) {
        Secret = xrtStrDup("");
        if ( Secret == NULL ) {
            MdoModelsProfileError(pError, "cannot allocate model credential");
            if ( pError != NULL ) pError->eCode = XLLM_ERROR_OUT_OF_MEMORY;
        }
        return Secret;
    }
    if ( MdoSecretResolve(xrtStrView(pProvider->CredentialReference),
            64u * 1024u, &Secret) ) return Secret;
    pRuntimeError = xrtGetError();
    Message = pRuntimeError != NULL ? xrtErrorMessage(pRuntimeError) : NULL;
    MdoModelProfileErrorInit(pError, "profile_credential_unavailable", Message != NULL ? Message :
        "model credential is unavailable");
    if ( pError != NULL ) pError->eCode = XLLM_ERROR_AUTH;
    xrtClearError();
    return NULL;
}

#include "proxy.inc.c"
#include "headers.inc.c"

static xllm_client* MdoModelClientCreateAuth(const MdoModelCatalog* pCatalog,
    const MdoModelClientOptions* pOptions, MdoModelClientInfo* pInfo,
    xllm_error* pError,const char* Access,const MdoModelManagedEndpoint* Bound,
    uint32* StreamWaitMs)
{
    MdoModelClientOptions Defaults;
    const MdoModelEntry* pModel = NULL;
    const MdoProviderEntry* pProvider;
    MdoModelProtocol Protocol;
    MdoModelProtocolFlags ProtocolFlag;
    const char* ReasoningEffort;
    uint32 MaxOutputTokens;
    size_t EndpointIndex;
    char* Endpoint = NULL;
    char* Secret = NULL;
    char* ProxyPassword = NULL;
    char* UserAgent = NULL;
    XS_SystemProxyInfo SystemProxy = {0};
    xx509store* CaStore = NULL;
    MdoConfigTransportSettings Transport;
    xllm_model_profile Profile;
    xllm_client_config Config;
    xllm_client* pClient = NULL;
    size_t i;

    if ( pError != NULL ) xllmErrorInit(pError);
    if ( pOptions == NULL ) {
        MdoModelClientOptionsInit(&Defaults);
        pOptions = &Defaults;
    }
    if ( pCatalog == NULL || pOptions->Size < sizeof(*pOptions) ||
         (pInfo != NULL && pInfo->Size < sizeof(*pInfo)) ) {
        MdoModelsProfileError(pError, "invalid model client request");
        return NULL;
    }
    if ( pInfo != NULL ) {
        uint32 Size = pInfo->Size;
        memset(pInfo, 0, sizeof(*pInfo));
        pInfo->Size = Size;
    }
    if(!MdoModelCatalogCheckLogin(pCatalog,pOptions->ModelId,pError))return NULL;
    if ( pOptions->ModelId == NULL || pOptions->ModelId[0] == '\0' ) {
        if ( pCatalog->DefaultModelIndex < pCatalog->ModelCount )
            pModel = &pCatalog->Models[pCatalog->DefaultModelIndex];
    } else {
        pModel = MdoModelsLookup(pCatalog, pOptions->ModelId);
    }
    if ( pModel == NULL ) {
        MdoModelProfileErrorInit(pError, "profile_model_missing", "model was not found");
        return NULL;
    }
    pProvider = NULL;
    for ( i = 0u; i < pCatalog->ProviderCount; ++i )
        if ( strcmp(pCatalog->Providers[i].Id, pModel->ProviderId) == 0 ) {
            pProvider = &pCatalog->Providers[i];
            break;
        }
    if ( pProvider == NULL ) {
        MdoModelsProfileError(pError, "model provider was not found");
        return NULL;
    }
    Protocol = pOptions->Protocol != 0 ? pOptions->Protocol :
        pModel->DefaultProtocol;
    ProtocolFlag = MdoModelsProtocolFlag(Protocol);
    if ( ProtocolFlag == 0u ||
         (pModel->Protocols & ProtocolFlag) == 0u ||
         (pProvider->Protocols & ProtocolFlag) == 0u ||
         !MdoModelsEndpointIndex(Protocol, &EndpointIndex) ) {
        MdoModelProfileErrorInit(pError, "profile_protocol_unsupported",
            "model or provider does not support the selected protocol");
        return NULL;
    }
    ReasoningEffort = pOptions->ReasoningEffort != NULL &&
        pOptions->ReasoningEffort[0] != '\0' ? pOptions->ReasoningEffort :
        pModel->DefaultReasoningEffort;
    if ( !MdoModelsReasoningSupported(pModel, ReasoningEffort) ) {
        MdoModelProfileErrorInit(pError, "profile_reasoning_unsupported",
            "model does not support the selected reasoning effort");
        return NULL;
    }
    MaxOutputTokens = pOptions->MaxOutputTokens != 0u ?
        pOptions->MaxOutputTokens : (pModel->Policy?MdoModelPolicyBudget(pModel->Policy,ReasoningEffort):MdoModelsLocalOwned(pModel->Id)?pModel->OutputReserveTokens:pModel->MaxOutputTokens);
    if ( MaxOutputTokens == 0u ||
         MaxOutputTokens > pModel->MaxOutputTokens ) {
        MdoModelProfileErrorInit(pError, "profile_output_limit",
            "model output override exceeds the profile limit");
        return NULL;
    }
    if ( !MdoModelCatalogProfile(pCatalog, pModel->Id, Protocol,
            &Profile, pError) ) return NULL;
    bool Online=MdoModelIsOnline(pCatalog,pModel->Id);
    MdoModelManagedEndpoint Local={0};bool Managed=MdoModelsLocalOwned(pModel->Id);
    if (Managed) {
        char Why[512]={0};
        if (Bound) Local = *Bound;
        else if (!g_MdoModelsLocal.Resolve(pModel->Id,&Local,Why)) {
            MdoModelProfileErrorInit(pError,"profile_local_model_stopped",Why);
            goto done;
        }
        Profile.sModel=Local.Alias;
    }
    if(Online&&!Access){MdoModelsProfileError(pError,"Sign in to use online models");if(pError)pError->eCode=XLLM_ERROR_AUTH;goto done;}
    static const char* const Paths[]={"/api/v1/ai/chat/completions","/api/v1/ai/responses","/api/v1/ai/messages"};
    Endpoint=Managed?xrtStrDup(Local.Endpoint):Online?MdoModelsOnlineJoin(g_MdoModelsOnline.Origin,Paths[EndpointIndex]):MdoModelsResolveEndpoint(pProvider->Endpoints[EndpointIndex],pError);
    if ( Endpoint == NULL ) goto done;
    if (!Online && !Managed && (pProvider->Http || pModel->Headers)) {
        MdoHeaderContext HeaderContext={.Protocol=MdoModelProtocolName(Protocol)};
        UserAgent=MdoHeadersUA(pProvider->Http,pModel->Headers,&HeaderContext);
        if (!UserAgent) { MdoModelsProfileError(pError,"invalid User-Agent template"); goto done; }
        Secret=xrtStrDup(""); /* The per-request builder owns authentication. */
    } else Secret=Managed?xrtStrDup(Local.Key):Online?xrtStrDup(Access):MdoModelsResolveCredential(pProvider,pError);
    if ( Secret == NULL ) goto done;
    memset(&Transport, 0, sizeof(Transport));
    Transport.Size = sizeof(Transport);
    if(Managed)snprintf(Transport.ProxyKind,sizeof(Transport.ProxyKind),"none");else if (!MdoModelProxySettings(MdoModelsSelectedProxy(pProvider, pModel), &Transport, pError)) goto done;
    if ( Transport.CaPemPath[0] != '\0' ) {
        CaStore = MdoModelsLoadCaStore(Transport.CaPemPath, pError);
        if ( CaStore == NULL ) goto done;
    }
    bool System = strcmp(Transport.ProxyKind, "system") == 0;
    if ( System ) {
        SystemProxy.Size = sizeof(SystemProxy);
        SystemProxy.Version = XS_SYSTEM_PROXY_VERSION;
        if ( !xsSystemProxyResolve(Endpoint, 5000u, &SystemProxy) ) {
            MdoModelProfileErrorInit(pError, "profile_system_proxy_unavailable",
                SystemProxy.Reason[0] ? SystemProxy.Reason : "system proxy resolution failed");
            goto done;
        }
    }
    if ( !System && strcmp(Transport.ProxyKind, "none") != 0 &&
         Transport.ProxySecretRef[0] != '\0' &&
         !MdoSecretResolve(xrtStrView(Transport.ProxySecretRef), 4096u,
            &ProxyPassword) ) {
        MdoModelProfileErrorInit(pError, "profile_proxy_unavailable",
            "model proxy password reference is unavailable");
        if ( pError != NULL ) pError->eCode = XLLM_ERROR_AUTH;
        xrtClearError();
        goto done;
    }
    xllmClientConfigInit(&Config);
    Config.sBaseUrl = Endpoint;
    Config.sApiKey = Secret;
    Config.sModel = Managed?Local.Alias:pModel->WireModel;
    /* Discovery can only provide an ID, not reasoning capabilities. Its
     * neutral "none" selection means no control when the profile lacks it;
     * passing a nonempty effort would request an undeclared capability. */
    Config.sReasoningEffort = ReasoningEffort && (!strcmp(ReasoningEffort, "default") ||
        (!(Profile.uCapabilities & XLLM_CAP_REASONING_CONTROL) && !strcmp(ReasoningEffort, "none"))) ? NULL : ReasoningEffort;
    Config.sUserAgent = UserAgent ? UserAgent : "mdo/" MDO_VERSION_TEXT;
    Config.uMaxOutputTokens = MaxOutputTokens;
    Config.uTimeoutMs = MdoModelsProviderTimeout(pProvider);
    /* Only per-attempt built-in streaming clients have a progress watchdog.
     * An explicit task deadline remains on the request itself. */
    if (StreamWaitMs && (Online || Managed)) {
        *StreamWaitMs = Config.uTimeoutMs;
        Config.uTimeoutMs = 0;
    }
    Config.bVerifyPeer = pProvider->VerifyPeer;
    /* One transport attempt: product completion owns classification, backoff
     * and the recovery budget for both online and configured providers. */
    Config.uMaxAttempts = 1u;
    if(Online){Config.bVerifyPeer=!strncmp(g_MdoModelsOnline.Origin,"https://",8);}
    Config.pX509Store = CaStore;
    if ( System && SystemProxy.Kind != XS_SYSTEM_PROXY_DIRECT ) {
        Config.eProxyKind = SystemProxy.Kind == XS_SYSTEM_PROXY_SOCKS5
            ? XLLM_PROXY_SOCKS5 : XLLM_PROXY_HTTP_CONNECT;
        Config.sProxyHost = SystemProxy.Host;
        Config.uProxyPort = SystemProxy.Port;
        Config.sProxyUser = SystemProxy.User;
        Config.sProxyPass = SystemProxy.Password;
        /* The native resolver has already applied destination-specific bypass. */
    } else if ( !System && strcmp(Transport.ProxyKind, "none") != 0 ) {
        Config.eProxyKind = strcmp(Transport.ProxyKind, "socks5") == 0
            ? XLLM_PROXY_SOCKS5 : XLLM_PROXY_HTTP_CONNECT;
        Config.sProxyHost = Transport.ProxyHost;
        Config.uProxyPort = Transport.ProxyPort;
        Config.sProxyUser = Transport.ProxyUser;
        Config.sProxyPass = ProxyPassword;
        Config.sProxyBypass = Transport.ProxyBypass;
    }
    Config.eProvider = Profile.eProvider;
    /* The public catalog remains a list of declared capabilities. Apply
     * protocol-specific history policy only to the actual wire client. */
    Profile.uCapabilities |= XLLM_CAP_SCOPED_HISTORY;
    if (Protocol == MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS) {
        cstr Leaf=strrchr(Config.sModel,'/');
        Leaf=Leaf?Leaf+1:Config.sModel;
        char Family[17]={0};
        for(size_t i=0;i<sizeof(Family)-1u && Leaf[i];++i)
            Family[i]=Leaf[i]>='A'&&Leaf[i]<='Z'?(char)(Leaf[i]+('a'-'A')):Leaf[i];
        if(Profile.eProvider==XLLM_PROVIDER_GLM || !strncmp(Family,"deepseek-",9) ||
           !strncmp(Family,"kimi-k2",7) || !strncmp(Family,"kimi-k3",7) ||
           !strncmp(Family,"glm-5",5) || !strncmp(Family,"glm-4.7",7))
            Profile.uCapabilities |= XLLM_CAP_REASONING_REPLAY;
    } else Profile.uCapabilities &= ~XLLM_CAP_REASONING_REPLAY;
    Config.pModelProfile = &Profile;
    pClient = xllmClientCreate(&Config, pError);
    MdoModelsInstallWireHooks(pClient);
    if ( pClient != NULL && pInfo != NULL ) {
        pInfo->ModelGeneration = pCatalog->Generation;
        pInfo->Protocol = Protocol;
        pInfo->ModelId = pModel->Id;
        pInfo->ProviderId = pProvider->Id;
        pInfo->WireModel = pModel->WireModel;
        pInfo->ReasoningEffort = ReasoningEffort;
        pInfo->MaxOutputTokens = MaxOutputTokens;
    }

done:
    xrtSecureZero(&Local,sizeof(Local));
    xrtSecureZero(&SystemProxy, sizeof(SystemProxy));
    xrtX509StoreFree(CaStore);
    xrtFree(UserAgent);
    MdoSecretRelease(&ProxyPassword);
    MdoSecretRelease(&Secret);
    xrtFree(Endpoint);
    return pClient;
}
#include "completion.inc.c"
#include "online_access.inc.c"

uint32 MdoModelCatalogOutputBudget(const MdoModelCatalog* Catalog,cstr Id,cstr Effort){
    if(!Catalog)return 0;
    const MdoModelEntry* M=Id&&*Id?MdoModelsLookup(Catalog,Id):
        Catalog->DefaultModelIndex<Catalog->ModelCount?&Catalog->Models[Catalog->DefaultModelIndex]:NULL;
    return M?(M->Policy?MdoModelPolicyBudget(M->Policy,Effort&&*Effort?Effort:M->DefaultReasoningEffort):MdoModelsLocalOwned(M->Id)?M->OutputReserveTokens:M->MaxOutputTokens):0;
}

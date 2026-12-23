#ifndef MDO_APPLICATION_H
#define MDO_APPLICATION_H
#include <xsbase.h>
#include <xwork.h>
#include <stdio.h>
#include <string.h>
#include "../../generated/module-sdk/mdo/sdk.h"
typedef struct MdoApplicationInvocation {
    xcancel* Cancel;
    xvalue* Actions;
    unsigned Depth;
    void* Catalog; /* retained module generation for an asynchronous invocation */
    char WriteToken[64]; /* original HTTP admission generation, never returned */
} MdoApplicationInvocation;
typedef struct MdoApplicationMemberTurn MdoApplicationMemberTurn;
/* Best-effort review receipts never decide whether an Agent may execute. */
typedef struct MdoAgentSession MdoAgentSession;
typedef struct MdoTurnCapture MdoTurnCapture;
MdoTurnCapture* MdoApplicationTurnChangesBegin(const mdo_sdk_context_v1*,uint64,MdoAgentSession*,bool);
void MdoApplicationTurnChangesFinish(const mdo_sdk_context_v1*,MdoTurnCapture*,bool);
void MdoTurnCaptureFree(MdoTurnCapture*);
bool MdoTurnObserve(MdoTurnCapture*,const xwork_hook_event*,bool);
void MdoAgentTrackChanges(MdoAgentSession*,MdoTurnCapture*);
typedef struct MdoSession MdoSession;
typedef struct MdoSessionInfo MdoSessionInfo;
bool MdoApplicationSessionExecution(const mdo_sdk_context_v1*,const MdoSessionInfo*,xvalue**,mdo_error_v1*);
/* Internal shared member execution lease. Public plugins use instance.* and
 * run.route hooks; synchronous steps and interactive runs share this claim. */
MdoApplicationMemberTurn* MdoApplicationMemberTurnOpen(const mdo_sdk_context_v1*,cstr,const xvalue*,MdoSession*,bool*,xwork_error*,mdo_error_v1*);
MdoAgentSession* MdoApplicationMemberTurnAgentRef(MdoApplicationMemberTurn*);
const char* MdoApplicationMemberTurnPrompt(MdoApplicationMemberTurn*);
const xllm_message* MdoApplicationMemberTurnUserMessage(MdoApplicationMemberTurn*);
xcancel* MdoApplicationMemberTurnCancelRef(MdoApplicationMemberTurn*);
bool MdoApplicationMemberTurnFinish(MdoApplicationMemberTurn*,xwork_result,const xwork_run_result*,const xwork_error*,xvalue**,mdo_error_v1*);
void MdoApplicationMemberTurnRelease(MdoApplicationMemberTurn*);
typedef struct MdoApplicationRunRoute MdoApplicationRunRoute;
void MdoApplicationRunRouteCaptureChanges(MdoApplicationRunRoute*,uint64,MdoAgentSession*,bool);
typedef struct MdoRunStartOptions MdoRunStartOptions;
bool MdoApplicationRunRoutePrepare(const MdoRunStartOptions*,cstr,MdoSession*,xcancel*,uint64,MdoApplicationRunRoute**,xwork_error*);
MdoApplicationMemberTurn* MdoApplicationRunRouteMember(MdoApplicationRunRoute*);
bool MdoApplicationRunRouteFinish(MdoApplicationRunRoute*,xwork_result,const xwork_run_result*,const xwork_error*,bool);
void MdoApplicationRunRouteRelease(MdoApplicationRunRoute*);
bool MdoApplicationMemberResumeManaged(const mdo_sdk_context_v1*,const xvalue*,xvalue**,mdo_error_v1*,bool*);
const mdo_application_v1* MdoApplicationApi(void);
void MdoApplicationContext(mdo_sdk_context_v1*,MdoApplicationInvocation*,cstr Extension,
    cstr Invocation,cstr Project,cstr Session,cstr Run,cstr Workspace,uint64 Deadline);
bool MdoApplicationInit(XS_ServerInfo*);
void MdoApplicationUnit(void);
bool MdoApplicationChangesInit(void);
void MdoApplicationChangesUnit(void);
void MdoApplicationCaptureChanges(cstr Project,cstr Session,cstr Workspace);
xvalue* MdoApplicationCatalog(void);
xvalue* MdoApplicationCatalogFor(const mdo_sdk_context_v1* Context);
/* Product handlers own their lifecycle coordination, including exclusive
 * purge/restore operations. Native/custom jobs pin their invocation project. */
bool MdoApplicationProductService(cstr Method);
xvalue* MdoApplicationRuntimeCatalog(void);
bool MdoApplicationRuntimeCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
bool MdoApplicationJobsInit(void);
bool MdoApplicationJobToolTarget(const mdo_sdk_context_v1*,cstr,cstr,cstr);
bool MdoApplicationToolOutcome(cstr,cstr,cstr,cstr,xvalue**);
void MdoApplicationJobsStop(void);
void MdoApplicationJobsUnit(void);
xvalue* MdoApplicationJobsCatalog(void);
bool MdoApplicationJobsCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
bool MdoApplicationStateInit(void);
void MdoApplicationInstancesStop(void);
void MdoApplicationStateUnit(void);
xvalue* MdoApplicationStateCatalog(void);
bool MdoApplicationStateCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
bool MdoApplicationReceiversInit(void);
void MdoApplicationReceiversUnit(void);
bool MdoApplicationStreamsInit(void);
void MdoApplicationStreamsStop(void);
void MdoApplicationStreamsUnit(void);
xvalue* MdoApplicationStreamsCatalog(void);
bool MdoApplicationStreamsCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
bool MdoApplicationTerminalsInit(void);
void MdoApplicationTerminalsStop(void);
void MdoApplicationTerminalsUnit(void);
bool MdoApplicationTerminalsProjectBusy(cstr Project);
xvalue* MdoApplicationTerminalsCatalog(void);
bool MdoApplicationTerminalsCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
bool MdoApplicationPluginsInit(void);
bool MdoApplicationPluginsReload(char* Error,size_t Capacity);
bool MdoApplicationPluginsPending(bool* RestartRequired);
xvalue* MdoApplicationPluginNativeSources(void);
xvalue* MdoApplicationPluginPromptSources(void);
bool MdoApplicationPluginWarnings(xvalue* Items);
bool MdoApplicationPluginsRecover(void);
bool MdoApplicationPluginsRecovery(void);
bool MdoApplicationPluginCoreRequired(void);
bool MdoApplicationPluginHasFile(cstr);
xvalue* MdoApplicationPluginFileOwner(cstr);
bool MdoApplicationPluginEntriesOnly(void);
void MdoApplicationPluginViewBegin(void);
void MdoApplicationPluginViewEnd(void);
void MdoApplicationPluginsUnit(void);
xvalue* MdoApplicationPluginsCatalog(void);
bool MdoApplicationPluginsCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
/* Internal store transaction reservation. Begin/End enclose filesystem journal
 * publication and rollback; Publish mounts only verified immutable revisions. */
bool MdoApplicationPluginsStoreBegin(xvalue**,char*,size_t);
xvalue* MdoApplicationPluginsStoreIssues(const xvalue*,const xvalue*);
bool MdoApplicationPluginsStorePublish(const xvalue*,char*,size_t);
void MdoApplicationPluginsStoreEnd(void);
void MdoApplicationUiCancelBrowser(const mdo_sdk_context_v1*,cstr);
bool MdoApplicationUiInit(void);
bool MdoApplicationWorkbenchInit(void);
void MdoApplicationWorkbenchUnit(void);
xvalue* MdoApplicationWorkbenchCatalog(void);
bool MdoApplicationWorkbenchCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
void MdoApplicationUiUnit(void);
xvalue* MdoApplicationUiCatalog(void);
bool MdoApplicationUiCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool*);
mdo_result MdoApplicationCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*);
/* Captured product routes are generated from the production router, never a
 * separately maintained allowlist. */
typedef struct MdoApplicationRoute {const char *Id,*Method,*Path,*Domain,*InputSchema,*OutputSchema;} MdoApplicationRoute;
typedef struct MdoApplicationResponse {
    uint32 Status;
    char *Body,*ContentType,*Revision;
    size_t Bytes;
    bool MayHaveCompleted;
} MdoApplicationResponse;
#define MDO_APPLICATION_RESPONSE_LIMIT (96u*1024u*1024u)
XS_ServerInfo* MdoApplicationServer(void); /* borrowed until the SDK is drained */
bool MdoApiApplicationInvoke(const mdo_sdk_context_v1*,cstr Method,cstr Target,
    const xvalue* Body,const xvalue* Headers,xbytesview Binary,MdoApplicationResponse*,mdo_error_v1*);
bool MdoApplicationRouteInvoke(const mdo_sdk_context_v1*,const MdoApplicationRoute*,const xvalue*,xvalue**,mdo_error_v1*);
void MdoApplicationEvent(cstr Topic,const mdo_sdk_context_v1*,const xvalue*);
xvalue* MdoApplicationEvents(const xvalue*,mdo_error_v1*);
xvalue* MdoApplicationEventsWait(const mdo_sdk_context_v1*,const xvalue*,mdo_error_v1*);
bool MdoApplicationCustomCall(const mdo_sdk_context_v1*,cstr,const xvalue*,xvalue**,mdo_error_v1*,bool* Found);
xvalue* MdoApplicationCustomCatalog(void);
xvalue* MdoApplicationCustomCatalogFor(const mdo_sdk_context_v1* Context);
bool MdoApplicationHooks(const mdo_sdk_context_v1*,cstr,xvalue**,mdo_error_v1*);
static inline bool MdoApplicationError(mdo_error_v1* E,cstr Code,cstr Message,cstr Stage,uint32 Status,bool Uncertain){
    if(E){memset(E,0,sizeof(*E));E->Size=sizeof(*E);snprintf(E->Code,sizeof(E->Code),"%s",Code?Code:"sdk_error");
        snprintf(E->Message,sizeof(E->Message),"%s",Message?Message:"");snprintf(E->Stage,sizeof(E->Stage),"%s",Stage?Stage:"");
        E->Status=Status;E->MayHaveCompleted=Uncertain;E->Retryable=Status==429||Status==503;}
    return false;
}
#endif

#include "internal.h"
#include "../agents/operations.h"
#include "../../include/mdo/sessions.h"
#include "../../include/mdo/approvals.h"
#include "../../include/mdo/time.h"
#include "browser_use_tool_admission.inc.c"
#include "browser_use_tool_outcome.inc.c"
#include "browser_use_tool_terminal.inc.c"
static bool SdkToolResult(void* User, const xwork_executor_result* Result)
{
    xvalue* Outcome = xrtValueObject();
    bool Ok = Outcome && SdkPut(Outcome, "text", Result->sContent) &&
        xrtValueObjectSetNew(Outcome, XRT_STR_LITERAL("success"), xrtValueBool(Result->bSuccess)) &&
        xrtValueObjectSetNew(Outcome, XRT_STR_LITERAL("effect_applied"),
            xrtValueBool((Result->uFlags & XWORK_EXECUTOR_RESULT_EFFECT_APPLIED) != 0));
    if (Ok && Result->pImageBytes) {
        xvalue* Image = xrtValueObject();
        Ok = Image && SdkByteValue(Image, Result->pImageBytes, Result->iImageSize) &&
            SdkPut(Image, "media_type", Result->sImageMime) &&
            xrtValueObjectSet(Outcome, XRT_STR_LITERAL("image"), Image);
        xrtValueRelease(Image);
    }
    if (Ok) *(xvalue**)User = Outcome;
    else xrtValueRelease(Outcome);
    return Ok;
}
static bool SdkToolCall(const mdo_sdk_context_v1* C,const xvalue* P,xvalue** R,mdo_error_v1* E){
    cstr Project=SdkField(P,"project"),SessionId=SdkField(P,"session"),Tool=SdkField(P,"tool");if(!Project)Project=C->ProjectId;if(!SessionId)SessionId=C->SessionId;
    if(!Project||!Project[0]||!SessionId||!SessionId[0]||!Tool||!Tool[0])return MdoApplicationError(E,"sdk_arguments_invalid","Select a product project/session and a tool ID","tool",400,false);
    BuToolBoundary* Boundary=BuToolBoundaryCreate();
    if(!Boundary)return MdoApplicationError(E,"sdk_allocation_failed","Cannot retain tool execution boundary","tool_admission",503,false);
    BuToolTerminal* Terminal=BuToolTerminalCreate(Boundary,C->InvocationId,Tool);
    if(!Terminal){BuToolBoundaryRelease(Boundary);return MdoApplicationError(E,"sdk_allocation_failed","Cannot retain tool terminal identity","tool_admission",503,false);}
    MdoSessionRuntimeOptions Options;MdoSessionRuntimeOptionsInit(&Options);MdoApplicationInvocation* I=C->Opaque;Options.Cancel=I?I->Cancel:NULL;Options.Deadline=C->Deadline?C->Deadline:MDO_DEADLINE_NEVER;Options.OnPermission=MdoApprovalOnPermission;Options.UseRunPermissionScope=true;
    Options.OnHook=BuToolBoundaryHook;Options.HookUserData=Boundary;
    Options.OnEvent=BuToolTerminalEvent;Options.EventUserData=Terminal;
    Options.OwnerUserData=Terminal;Options.OnOwnerRetain=BuToolTerminalRetain;Options.OnOwnerRelease=BuToolTerminalRelease;
    xwork_error Error;MdoSession* Session=BuToolSessionOpen(C,Project,SessionId,&Options,&Error);
    if(!Session){BuToolTerminalRelease(Terminal);BuToolBoundaryRelease(Boundary);return MdoApplicationError(E,Error.eCode==XWORK_ERROR_CANCELLED?"sdk_cancelled":Error.eCode==XWORK_ERROR_TIMEOUT?"sdk_deadline_expired":Error.eCode==XWORK_ERROR_CONTEXT&&!strcmp(Error.sMessage,"session already has an active runtime")?"sdk_tool_busy":"sdk_tool_execution_failed",Error.sMessage,"tool_admission",Error.eCode==XWORK_ERROR_CANCELLED?499:Error.eCode==XWORK_ERROR_TIMEOUT?504:409,false);}
    MdoAgentSession* Agent=MdoSessionAgentRef(Session);
    bool Required=false,Ready=Agent&&MdoAgentSessionRecoveryRequired(Agent,&Required,&Error);
    if(Ready&&Required){Ready=false;xworkErrorInit(&Error);Error.eCode=XWORK_ERROR_CONTEXT;snprintf(Error.sMessage,sizeof(Error.sMessage),"Resolve interrupted tool calls before executing another managed tool");}
    if(Ready&&!MdoApplicationJobToolTarget(C,Project,SessionId,Tool)){Ready=false;xworkErrorInit(&Error);Error.eCode=XWORK_ERROR_IO;snprintf(Error.sMessage,sizeof(Error.sMessage),"Cannot retain the original tool operation target before execution");}
    *R=NULL;
    char* Args=Ready?(SdkGet(P,"arguments")?SdkJson(SdkGet(P,"arguments")):xrtStrDup("{}")):NULL;
    if(Ready&&!Args){Error.eCode=XWORK_ERROR_OUT_OF_MEMORY;snprintf(Error.sMessage,sizeof(Error.sMessage),"Cannot retain managed tool arguments");}
    xllm_tool_call Call={(char*)C->InvocationId,(char*)Tool,Args};
    xwork_executor_ctx Context={0};Context.pCancel=Options.Cancel;Context.uDeadline=C->Deadline;
    bool Ok=Args&&MdoAgentSessionExecuteTool(Agent,&Call,&Context,SdkToolResult,R,&Error);
    xrtFree(Args);
    if(!BuToolTerminalFinish(Terminal,Agent,C,&Error))Ok=false;
    MdoAgentSessionRelease(Agent);MdoSessionRelease(Session);
    bool Report=Ok||BuToolExecutionFailure(C,Boundary,*R!=NULL,&Error,E);
    BuToolTerminalRelease(Terminal);BuToolBoundaryRelease(Boundary);return Report;
}
static bool SdkCompactCall(const mdo_sdk_context_v1* C,xvalue** R,mdo_error_v1* E){
    MdoSessionRuntimeOptions Options;MdoSessionRuntimeOptionsInit(&Options);MdoApplicationInvocation* I=C->Opaque;Options.Cancel=I?I->Cancel:NULL;Options.Deadline=C->Deadline?C->Deadline:MDO_DEADLINE_NEVER;
    xwork_error Error;MdoSession* Session=MdoSessionOpen(C->ProjectId,C->SessionId,&Options,&Error);bool Ok=Session&&MdoSessionCompact(Session,&Error);MdoSessionRelease(Session);
    if(!Ok){
        bool MissingAgent=Error.eCode==XWORK_ERROR_CONTEXT&&
            !strncmp(Error.sMessage,MDO_AGENT_UNAVAILABLE_PREFIX,sizeof(MDO_AGENT_UNAVAILABLE_PREFIX)-1);
        return MdoApplicationError(E,MissingAgent?"agent_unavailable":"sdk_compact_failed",Error.sMessage,"context",SdkCancelled(C)?499:409,false);
    }
    if(I&&I->Actions){xvalue* P=xrtValueObject(),*Result=NULL;SdkPut(P,"action","ui.refresh");bool Found=false;Ok=MdoApplicationUiCall(C,"ui.invoke",P,&Result,E,&Found);xrtValueRelease(Result);xrtValueRelease(P);if(!Ok){E->MayHaveCompleted=true;return false;}}
    *R=xrtValueObject();SdkPut(*R,"message","上下文已压缩，原始会话记录仍可查看。");return true;
}

#include <mdo/sdk.h>
#include <mdo/native/agents.h>
#include <mdo/native/sessions.h>
#include <string.h>

static mdo_result Execute(void* User,const mdo_sdk_context_v1* C,const xvalue* Params,xvalue** R,mdo_error_v1* E){
    (void)User;(void)E;const mdo_values_v1* V=C->Api->Values;
    const char* Project=V->Text(V->Get(Params,"project")),*Id=V->Text(V->Get(Params,"session"));
    if(!Project)Project=C->ProjectId;if(!Id)Id=C->SessionId;
    MdoSessionRuntimeOptions Options;MdoSessionRuntimeOptionsInit(&Options);Options.Deadline=C->Deadline;
    xwork_error Error;MdoSession* Session=MdoSessionOpen(Project,Id,&Options,&Error);MdoAgentSession* Agent=Session?MdoSessionAgentRef(Session):NULL;
    MdoAgentSessionInfo Info={0};Info.Size=sizeof(Info);
    bool Ok=Agent&&MdoAgentSessionGetInfo(Agent,&Info);
    MdoAgentSessionRelease(Agent);MdoSessionRelease(Session);
    if(!Ok)return MDO_RESULT_ERROR;
    *R=V->Object();xvalue* Count=V->UInt(Info.ToolCount);
    Ok=*R&&Count&&V->Set(*R,"tools",Count);V->Release(Count);
    return Ok?MDO_RESULT_OK:MDO_RESULT_ERROR;
}
static mdo_result Register(const mdo_host_services_v1* Host,const mdo_registrar_v1* R,void** Data,char* Error,size_t Capacity){
    (void)Host;(void)Data;mdo_service_v1 Service={0};Service.Size=sizeof(Service);Service.Version=MDO_SDK_VERSION;
    Service.Id="example.agent.inspect";Service.Description="Inspect a managed session tool count";Service.InputSchema="{\"type\":\"object\"}";Service.OutputSchema="{\"type\":\"object\"}";Service.Effects=MDO_TOOL_EFFECT_READ;Service.Execute=Execute;
    return R->AddService(R->Context,&Service,Error,Capacity);
}
static const mdo_module_v1 Module={MDO_V1_HEADER(mdo_module_v1),"example.application","Application SDK example","Session metadata example","1",MDO_CAPABILITY_APPLICATION,NULL,0,Register,NULL,NULL};
MDO_EXPORT const mdo_module_v1* mdoModuleEntry(void){return &Module;}

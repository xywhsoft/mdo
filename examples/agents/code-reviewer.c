#include "mdo/agent.h"
#include <stdio.h>

static mdo_result OnEvent(void* Data,mdo_agent_phase Phase,
    const mdo_agent_context_v1* Context,char* Error,size_t Capacity)
{
    (void)Data;(void)Error;(void)Capacity;
    if(Phase==MDO_AGENT_CONTEXT){
        xvalue* State=mdoAgentState(Context);
        if(!State || !mdoAgentContextSource(Context,"system"))return MDO_RESULT_ERROR;
        /* State belongs to this runtime instance; module globals are shared.
         * Add/disable/reorder sources through the mutable context plan here. */
        if(!xrtValueObjectSetNew(State,xrtStrView("prepared"),xrtValueBool(true)))return MDO_RESULT_ERROR;
    }
    return MDO_RESULT_OK;
}

static const mdo_agent_program_v1 Program={MDO_V1_HEADER(mdo_agent_program_v1),OnEvent};
static const char* Tools[]={"read","ls","glob","grep","skill"};
static const mdo_agent_v1 Role={
    .Size=sizeof(mdo_agent_v1),.AbiVersion=MDO_MODULE_ABI_VERSION,
    .Id="agent.code-reviewer",.Name="C 审查员",.Description="使用 C 回调定制上下文，通过角色配置选择采样参数。",
    .SystemPrompt="Inspect relevant evidence and report actionable findings.",
    .Tools=Tools,.ToolCount=sizeof(Tools)/sizeof(*Tools),
    .AllowedEffects=MDO_TOOL_EFFECT_READ,
    .Flags=MDO_AGENT_MAIN|MDO_AGENT_SUBAGENT|MDO_AGENT_READ_ONLY|MDO_AGENT_EXPLICIT_TOOLS,
    .MaxTurns=64,.MaxDepth=4,.MaxFinalBytes=65536,.Program=&Program,
    .ConfigurationJson="{\"schema\":\"mdo.agent.v1\",\"model_options\":{\"temperature\":0.2},\"context\":{\"environment\":true,\"memory.global\":false}}"
};
MDO_AGENT_MODULE(Role)

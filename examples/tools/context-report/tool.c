#include "mdo/tool_context.h"
#include <stdio.h>

/* The execution path can contribute information that would be expensive to
 * infer from text later. Failure to write a hint does not fail the report. */
static mdo_result Report(void* User,const mdo_tool_context_v1* Tool,const char* Args,
    mdo_result_writer_v1* Out,char* Error,size_t Size)
{
    (void)User;(void)Tool;(void)Args;(void)Error;(void)Size;
    mdo_context_writer_v1* View=MDO_TOOL_HISTORY(Out);
    if(View){
        View->SetResourceKey(View->Context,"sample-report");
        View->SetRevision(View->Context,"1");
        View->SetMetadataJson(View->Context,"{\"passed\":80,\"failed\":0}");
    }
    for(unsigned I=1;I<=80;I++){
        char Line[96];
        snprintf(Line,sizeof(Line),"Case %03u: PASS (expected and observed values match)\n",I);
        if(!Out->WriteText(Out->Context,Line))return MDO_RESULT_LIMIT;
    }
    return Out->SetSuccess(Out->Context,true)?MDO_RESULT_OK:MDO_RESULT_ERROR;
}

static mdo_result Render(void* User,const mdo_context_record_v1* Record,
    mdo_context_level Level,mdo_context_writer_v1* View)
{
    (void)User;
    if(!Record->MetadataJson)return MDO_RESULT_ERROR;
    if(Level==MDO_CONTEXT_SUMMARY)
        return View->SetSummary(View->Context,"All 80 cases passed.")?MDO_RESULT_OK:MDO_RESULT_ERROR;
    return View->SetResultText(View->Context,Record->MetadataJson)?MDO_RESULT_OK:MDO_RESULT_ERROR;
}

static mdo_result Register(const mdo_host_services_v1* Host,const mdo_registrar_v1* R,
    void** Data,char* Error,size_t Size)
{
    (void)Host;(void)Data;
    mdo_tool_v1 Tool={MDO_V1_HEADER(mdo_tool_v1),"context_report","Context report",
        "Run the self-contained sample report.",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        MDO_TOOL_EFFECT_READ,MDO_TOOL_PARALLEL_SAFE,NULL,NULL,8192,NULL,NULL,Report,NULL};
    mdo_result Status=R->AddTool(R->Context,&Tool,Error,Size);
    if(Status!=MDO_RESULT_OK || !MDO_HAS_TOOL_CONTEXT(R))return Status;
    mdo_tool_context_policy_v1 Policy={MDO_V1_HEADER(mdo_tool_context_policy_v1),
        Tool.Id,MDO_CONTEXT_CUSTOM,4,512,0,NULL,NULL,Render,NULL,NULL};
    return R->AddToolContextPolicy(R->Context,&Policy,Error,Size);
}
static const mdo_module_v1 Module={MDO_V1_HEADER(mdo_module_v1),"example.context-report",
    "Context report","Tool Context SDK sample","1.0.0",0,NULL,0,Register,NULL,NULL};
MDO_EXPORT const mdo_module_v1* mdoModuleEntry(void){return &Module;}

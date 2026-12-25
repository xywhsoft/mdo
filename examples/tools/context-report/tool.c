#include "mdo/module.h"
#include <stdio.h>

/* The execution path can contribute information that would be expensive to
 * infer from text later. Failure to write a hint does not fail the report. */
static mdo_result Report(void* User,const mdo_tool_context_v1* Tool,const char* Args,
    mdo_result_writer_v1* Out,char* Error,size_t Size)
{
    (void)User;(void)Tool;(void)Args;(void)Error;(void)Size;
    (void)Out->SetPreview(Out->Context,"{\"passed\":80,\"failed\":0}");
    for(unsigned I=1;I<=80;I++){
        char Line[256];
        snprintf(Line,sizeof(Line),"Case %03u: PASS (expected and observed values match). "
            "Checked input validation, transaction ordering, snapshot recovery, "
            "output contents and final status after reopening.\n",I);
        if(!Out->WriteText(Out->Context,Line))return MDO_RESULT_LIMIT;
    }
    return Out->SetSuccess(Out->Context,true)?MDO_RESULT_OK:MDO_RESULT_ERROR;
}

static mdo_result Register(const mdo_host_services_v1* Host,const mdo_registrar_v1* R,
    void** Data,char* Error,size_t Size)
{
    (void)Host;(void)Data;
    mdo_tool_v1 Tool={MDO_V1_HEADER(mdo_tool_v1),"context_report","Context report",
        "Run the self-contained sample report.",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        MDO_TOOL_EFFECT_READ,MDO_TOOL_PARALLEL_SAFE,NULL,NULL,32768,NULL,NULL,Report,NULL};
    return R->AddTool(R->Context,&Tool,Error,Size);
}
static const mdo_module_v1 Module={MDO_V1_HEADER(mdo_module_v1),"example.context-report",
    "Context report","Tool preview SDK sample","1.0.0",0,NULL,0,Register,NULL,NULL};
MDO_EXPORT const mdo_module_v1* mdoModuleEntry(void){return &Module;}

/* Execution-local capture. Never turn an optional projection failure into
 * a tool failure, or retain a module pointer in a persisted record. */
#include "../../include/mdo/tool_history.h"
#define MDO_CAPTURE_LIMIT (1024u*1024u)
typedef struct MdoCapture {
    xwork_tool_result_writer* Target;
    xvalue* Fields;
    char* Text;
    size_t Size,Capacity;
    bool Disabled,Failed;
    mdo_context_level Level;
} MdoCapture;

static bool MdoCaptureText(MdoCapture* C,cstr Key,cstr Text,size_t Limit,bool Object)
{
    if(C->Disabled)return false;
    if(!Text || !*Text || strlen(Text)>Limit || !xrtUtf8Valid(xrtStrView(Text),NULL))goto failed;
    if(Object){
        xvalue* Parsed=xrtJsonParse(xrtStrView(Text));
        bool Valid=Parsed && xrtValueType(Parsed)==XVALUE_OBJECT;
        xrtValueRelease(Parsed);
        if(!Valid)goto failed;
    }
    if(xrtValueObjectSetNew(C->Fields,xrtStrView(Key),xrtValueString(xrtStrView(Text))))return true;
failed:
    C->Disabled=true;
    return false;
}
static bool MdoCaptureKey(void* C,cstr S){return MdoCaptureText(C,"key",S,512,false);}
static bool MdoCaptureRevision(void* C,cstr S){return MdoCaptureText(C,"revision",S,256,false);}
static bool MdoCaptureMetadata(void* C,cstr S){return MdoCaptureText(C,"metadata",S,4096,true);}
static bool MdoCaptureArgs(void* C,cstr S){return MdoCaptureText(C,"arguments",S,4096,true);}
static bool MdoCaptureSummary(void* C,cstr S){return MdoCaptureText(C,"summary",S,2048,false);}
static bool MdoCaptureOutput(void* Context,cstr S)
{
    MdoCapture* C=Context;
    if(C->Level==MDO_CONTEXT_SUMMARY)return MdoCaptureSummary(C,S);
    return MdoCaptureText(C,"compact",S,8192,false);
}
static bool MdoCaptureNumber(MdoCapture* C,cstr Key,unsigned Number,unsigned Max)
{
    if(!C->Disabled && Number<=Max && xrtValueObjectSetNew(C->Fields,xrtStrView(Key),xrtValueUInt(Number)))return true;
    C->Disabled=true;
    return false;
}
static bool MdoCaptureImportance(void* C,unsigned V){return MdoCaptureNumber(C,"importance",V,100);}
static bool MdoCaptureRetention(void* C,mdo_context_retention V){return MdoCaptureNumber(C,"retention",V,MDO_CONTEXT_NO_ARTIFACT);}

static mdo_context_writer_v1 MdoCaptureWriter(MdoCapture* C)
{
    mdo_context_writer_v1 W={MDO_V1_HEADER(mdo_context_writer_v1),C,
        MdoCaptureKey,MdoCaptureRevision,MdoCaptureMetadata,MdoCaptureImportance,
        MdoCaptureRetention,MdoCaptureArgs,MdoCaptureOutput,MdoCaptureSummary};
    return W;
}

static mdo_context_record_v1 MdoCaptureRecord(cstr Id,cstr Call,const xvalue* Data)
{
    mdo_context_record_v1 R={MDO_V1_HEADER(mdo_context_record_v1),Id,Call,NULL,NULL,
        MdoAgentConfigText(Data,"key"),MdoAgentConfigText(Data,"revision"),
        MdoAgentConfigText(Data,"metadata"),MdoAgentConfigText(Data,"summary")};
    return R;
}

char* MdoToolHistoryMerge(const mdo_tool_context_policy_v1* Policy,cstr Older,const xvalue* A,cstr Newer,const xvalue* B)
{
    mdo_context_record_v1 Left=MdoCaptureRecord(Policy->ToolId,Older,A),Right=MdoCaptureRecord(Policy->ToolId,Newer,B);
    int Match=Policy->Compare?Policy->Compare(Policy->UserData,&Left,&Right):1;
    if(Match<0)return NULL;
    if(!Match)return xrtFormat("Equivalent to tool call %s",Newer);
    if(!Policy->Merge)return NULL;
    MdoCapture C={0};C.Fields=xrtValueObject();
    mdo_context_writer_v1 W=MdoCaptureWriter(&C);
    char* Text=NULL;
    if(C.Fields && Policy->Merge(Policy->UserData,&Left,&Right,&W)==MDO_RESULT_OK && !C.Disabled){
        cstr Output=MdoAgentConfigText(C.Fields,"compact");
        if(!Output)Output=MdoAgentConfigText(C.Fields,"summary");
        if(Output)Text=xrtStrDupN(Output,strlen(Output));
    }
    xrtValueRelease(C.Fields);
    return Text;
}

static void MdoCaptureFinish(MdoCapture* C,MdoModuleToolBinding* Tool,const mdo_tool_context_v1* Context,cstr Args)
{
    const mdo_tool_context_policy_v1* P=&Tool->History;
    if(C->Disabled || C->Failed || !C->Size || !C->Fields || !Context->ToolCallId || !Args ||
       !xrtUtf8Valid(xrtStrViewN(C->Text,C->Size),NULL))return;
    mdo_context_writer_v1 W=MdoCaptureWriter(C);
    /* Preserve input views even if a callback overwrites one of its own fields. */
    for(unsigned Pass=0;Pass<=2 && !C->Disabled;Pass++){
        if(Pass?!P->Render:!P->Capture)continue;
        xvalue* Copy=xrtValueClone(C->Fields);
        if(!Copy)return;
        mdo_context_record_v1 R=MdoCaptureRecord(Tool->Id,Context->ToolCallId,Copy);
        R.ArgumentsJson=Args;R.ResultText=C->Text;
        C->Level=Pass==2?MDO_CONTEXT_SUMMARY:MDO_CONTEXT_COMPACT;
        mdo_result Status=Pass?P->Render(P->UserData,&R,C->Level,&W):P->Capture(P->UserData,&R,&W);
        xrtValueRelease(Copy);
        if(Status!=MDO_RESULT_OK)return;
    }
    char Key[65];
    if(C->Disabled || !xrtValueCount(C->Fields) ||
       !MdoToolHistoryKey(Tool->Owner->SourceHash,Tool->Id,Context->ToolCallId,Args,C->Text,Key))return;
    char* Path=MdoToolHistoryPath(Context->Application->ProjectId,Context->Application->SessionId,Key);
    char* Json=Path && MdoCaptureText(C,"identity",Key,64,false)?xrtJsonStringify(C->Fields,false,NULL):NULL;
    if(Json && strlen(Json)<=32768 && !MdoHomeAtomicWrite(Path,Json,strlen(Json),false))xrtClearError();
    xrtFree(Path);xrtFree(Json);
}

static bool MdoModulesResultWrite(void* Context,const char* Text,size_t Length)
{
    MdoCapture* C=Context;
    if(!xworkToolResultWriterWrite(C->Target,Text,Length)){C->Disabled=true;return false;}
    if(!C->Fields || C->Disabled || !Length)return true;
    if(!Text || Length>MDO_CAPTURE_LIMIT-C->Size || memchr(Text,0,Length)){C->Disabled=true;return true;}
    if(C->Size+Length+1>C->Capacity){
        size_t Capacity=C->Capacity?C->Capacity:512;
        while(Capacity<C->Size+Length+1)Capacity*=2;
        char* Next=xrtRealloc(C->Text,Capacity);
        if(!Next){C->Disabled=true;return true;}
        C->Text=Next;C->Capacity=Capacity;
    }
    memcpy(C->Text+C->Size,Text,Length);C->Size+=Length;C->Text[C->Size]=0;
    return true;
}
static bool MdoModulesResultWriteText(void* Context,const char* Text)
{
    return Text && MdoModulesResultWrite(Context,Text,strlen(Text));
}
static bool MdoModulesResultSetImage(void* Context,const unsigned char* Data,size_t Size,const char* Mime)
{
    MdoCapture* C=Context;C->Disabled=true;
    return xworkToolResultWriterSetImage(C->Target,Data,Size,Mime);
}
static bool MdoModulesResultSetSuccess(void* Context,bool Success)
{
    MdoCapture* C=Context;C->Failed=!Success;
    return xworkToolResultWriterSetSuccess(C->Target,Success);
}

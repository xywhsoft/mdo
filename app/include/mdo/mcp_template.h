#ifndef MDO_MCP_TEMPLATE_H
#define MDO_MCP_TEMPLATE_H
#include "extension_manifest.h"
/* Public service recipes inside an extension directory. Programs and their
 * dependencies are ordinary sibling files; credentials belong to private
 * connection state. The recipe never embeds file contents. */
#define MDO_MCP_TEMPLATE_FORMAT "mdo.mcp-template.v1"
static bool MdoMcpTemplateKeys(const xvalue* V,cstr Keys)
{
    if(xrtValueType(V)!=XVALUE_OBJECT)return false;
    xvalueiter It={0};xvaluekey K;xvalue* E;bool Ok=true;
    if(xrtValueIterBegin(V,&It)){while((E=xrtValueIterNext(&It,&K))){char Key[100];
        if(!K.String.Size||K.String.Size>96){Ok=false;break;}
        for(size_t i=0;i<K.String.Size;i++){unsigned char C=K.String.Data[i];if(!((C>='a'&&C<='z')||(C>='A'&&C<='Z')||(C>='0'&&C<='9')||C=='_'))Ok=false;}
        if(!Ok)break;
        snprintf(Key,sizeof(Key),"|%.*s|",(int)K.String.Size,K.String.Data);
        if(!strstr(Keys,Key)){Ok=false;break;}}
        xrtValueIterEnd(&It);}return Ok;
}
static bool MdoMcpTemplateFlag(const xvalue* V,cstr Key,bool Fallback)
{bool B=Fallback;return xrtValueGetBool(xrtValueObjectGet(V,xrtStrView(Key)),&B)?B:Fallback;}
static const xvalue* MdoMcpTemplateInput(const xvalue* T,cstr Id)
{
    const xvalue* A=xrtValueObjectGet(T,XRT_STR_LITERAL("inputs"));
    for(size_t i=0;Id&&i<xrtValueCount(A);i++){const xvalue* E=xrtValueArrayGet(A,i);cstr N=MdoExtensionText(E,"id",64);if(N&&!strcmp(N,Id))return E;}return NULL;
}
static bool MdoMcpTemplateString(cstr S)
{if(!S)return false;for(cstr P=S;*P;P++)if((unsigned char)*P<32)return false;return true;}
static bool MdoMcpTemplateHeader(cstr Name)
{
    size_t N=Name?strlen(Name):0;char Lower[257];if(!N||N>256)return false;
    for(size_t i=0;i<=N;i++){unsigned char C=Name[i];if(C&&!(C>='a'&&C<='z')&&!(C>='A'&&C<='Z')&&!(C>='0'&&C<='9')&&!strchr("!#$%&'*+-.^_`|~",C))return false;Lower[i]=C>='A'&&C<='Z'?C+32:C;}
    return strcmp(Lower,"host")&&strcmp(Lower,"content-type")&&strcmp(Lower,"accept")&&strcmp(Lower,"content-length")&&strcmp(Lower,"transfer-encoding")&&strcmp(Lower,"connection")&&strncmp(Lower,"mcp-",4);
}
static bool MdoMcpTemplateUrl(cstr S)
{
    /* User-specific queries, fragments and URL userinfo are inputs, never
     * published defaults. HTTP is allowed only by the local runtime policy. */
    if(!S||strncmp(S,"https://",8)||!S[8])return false;
    for(cstr P=S;*P;P++)if(strchr("@?#\\ \t\r\n",*P))return false;
    return true;
}
static bool MdoMcpTemplateLeaf(const xvalue* T,const xvalue* V,bool Secret,bool Url,bool Program)
{
    if(xrtValueType(V)==XVALUE_OBJECT){
        if(Program&&xrtValueObjectHas(V,XRT_STR_LITERAL("ref"))){cstr Ref=MdoExtensionText(V,"ref",MDO_EXTENSION_REF_BYTES),Export=MdoExtensionText(V,"export",64),Kind=MdoExtensionRefKind(Ref);return Kind&&!strcmp(Kind,"external-tools")&&MdoMcpTemplateKeys(V,"|ref||export|")&&MdoExtensionAlias(Export);}
        cstr Id=MdoExtensionText(V,"input",64);const xvalue* I=MdoMcpTemplateInput(T,Id);
        return MdoMcpTemplateKeys(V,"|input|")&&I&&MdoMcpTemplateFlag(I,"secret",false)==Secret;}
    xstrview S;if(Secret||!xrtValueGetString(V,&S)||S.Size>4096||memchr(S.Data,0,S.Size)||!MdoMcpTemplateString(S.Data))return false;
    if(Url)return MdoMcpTemplateUrl(S.Data);
    if(Program)return S.Size&&MdoExtensionRelativePath(S.Data);
    return true;
}
static bool MdoMcpTemplateValidate(const xvalue* T,cstr Id,char* Error,size_t Capacity)
{
    cstr Why="Invalid MCP service template";int64 N=0;
    if(!MdoMcpTemplateKeys(T,"|format||id||operator||homepage||source_url||capabilities||inputs||variants|"))goto bad;
    cstr F=MdoExtensionText(T,"format",32),Tid=MdoExtensionText(T,"id",64);
    if(!F||strcmp(F,MDO_MCP_TEMPLATE_FORMAT)||!Tid||strcmp(Tid,Id))goto bad;
    for(size_t k=0;k<2;k++){cstr S=MdoExtensionText(T,k?"source_url":"homepage",1000);if(xrtValueObjectHas(T,xrtStrView(k?"source_url":"homepage"))&&(!S||(*S&&!MdoMcpTemplateUrl(S))))goto bad;}
    if(xrtValueObjectHas(T,XRT_STR_LITERAL("operator"))&&!MdoExtensionText(T,"operator",256))goto bad;
    const xvalue* Inputs=xrtValueObjectGet(T,XRT_STR_LITERAL("inputs"));
    Why="Invalid MCP input declaration, sensitive default, or duplicate input ID";
    size_t SecretCount=0;
    if(xrtValueType(Inputs)!=XVALUE_ARRAY||xrtValueCount(Inputs)>292)goto bad;
    for(size_t i=0;i<xrtValueCount(Inputs);i++){
        const xvalue* I=xrtValueArrayGet(Inputs,i);cstr Name=MdoExtensionText(I,"id",64),Type=MdoExtensionText(I,"type",16),Label=MdoExtensionText(I,"label",256);
        if(!MdoMcpTemplateKeys(I,"|id||type||label||description||required||secret||default||options||min||max|")||!MdoExtensionAlias(Name)||!Type||!Label||!*Label||!MdoExtensionText(I,"description",1000))goto bad;
        if(strcmp(Type,"text")&&strcmp(Type,"number")&&strcmp(Type,"select")&&strcmp(Type,"directory")&&strcmp(Type,"file")&&strcmp(Type,"boolean"))goto bad;
        bool Secret=MdoMcpTemplateFlag(I,"secret",false),B;
        if(!xrtValueGetBool(xrtValueObjectGet(I,XRT_STR_LITERAL("required")),&B)||!xrtValueGetBool(xrtValueObjectGet(I,XRT_STR_LITERAL("secret")),&B))goto bad;
        const xvalue* D=xrtValueObjectGet(I,XRT_STR_LITERAL("default"));
        if(D&&(Secret||!MdoExtensionText(I,"default",4096)||!MdoMcpTemplateString(MdoExtensionText(I,"default",4096))))goto bad;
        if(Secret&&(strcmp(Type,"text")||++SecretCount>32))goto bad;
        for(size_t j=0;j<i;j++)if(!strcmp(Name,MdoExtensionText(xrtValueArrayGet(Inputs,j),"id",64)))goto bad;
        const xvalue* Options=xrtValueObjectGet(I,XRT_STR_LITERAL("options"));
        if(!strcmp(Type,"select")&&(xrtValueType(Options)!=XVALUE_ARRAY||!xrtValueCount(Options)||xrtValueCount(Options)>64))goto bad;
        for(size_t j=0;j<xrtValueCount(Options);j++){xstrview S;if(!xrtValueGetString(xrtValueArrayGet(Options,j),&S)||S.Size>256||memchr(S.Data,0,S.Size))goto bad;}
        if((xrtValueObjectHas(I,XRT_STR_LITERAL("min"))&&!MdoExtensionNumber(I,"min",&N))||(xrtValueObjectHas(I,XRT_STR_LITERAL("max"))&&!MdoExtensionNumber(I,"max",&N)))goto bad;
    }
    const xvalue* Variants=xrtValueObjectGet(T,XRT_STR_LITERAL("variants"));
    Why="MCP templates require 1-8 connection variants";
    if(xrtValueType(Variants)!=XVALUE_ARRAY||!xrtValueCount(Variants)||xrtValueCount(Variants)>8)goto bad;
    for(size_t i=0;i<xrtValueCount(Variants);i++){
        const xvalue* V=xrtValueArrayGet(Variants,i),*C=xrtValueObjectGet(V,XRT_STR_LITERAL("config")),*Tr=xrtValueObjectGet(C,XRT_STR_LITERAL("transport"));
        cstr Vid=MdoExtensionText(V,"id",64),Label=MdoExtensionText(V,"label",256),Type=MdoExtensionText(Tr,"type",32);
        Why="Invalid MCP connection variant or runtime config";
        if(!MdoMcpTemplateKeys(V,"|id||label||platforms||config||requirements||default|")||!MdoExtensionAlias(Vid)||!Label||!*Label||!Type)goto bad;
        bool Default=false;
        if(xrtValueObjectHas(V,XRT_STR_LITERAL("default"))&&!xrtValueGetBool(xrtValueObjectGet(V,XRT_STR_LITERAL("default")),&Default))goto bad;
        for(size_t j=0;j<i;j++)if(!strcmp(Vid,MdoExtensionText(xrtValueArrayGet(Variants,j),"id",64)))goto bad;
        const xvalue* Ps=xrtValueObjectGet(V,XRT_STR_LITERAL("platforms"));if(xrtValueType(Ps)!=XVALUE_ARRAY||!xrtValueCount(Ps)||xrtValueCount(Ps)>8)goto bad;
        for(size_t j=0;j<xrtValueCount(Ps);j++){xstrview S;if(!xrtValueGetString(xrtValueArrayGet(Ps,j),&S)||S.Size>40||memchr(S.Data,0,S.Size))goto bad;}
        if(Default)for(size_t j=0;j<i;j++){
            const xvalue* Other=xrtValueArrayGet(Variants,j);if(!MdoMcpTemplateFlag(Other,"default",false))continue;
            const xvalue* Platforms=xrtValueObjectGet(Other,XRT_STR_LITERAL("platforms"));
            for(size_t a=0;a<xrtValueCount(Ps);a++)for(size_t b=0;b<xrtValueCount(Platforms);b++){
                xstrview A={0},B={0};xrtValueGetString(xrtValueArrayGet(Ps,a),&A);xrtValueGetString(xrtValueArrayGet(Platforms,b),&B);
                if(xrtStrEqual(A,B)||xrtStrEqual(A,XRT_STR_LITERAL("any"))||xrtStrEqual(B,XRT_STR_LITERAL("any"))||(xrtStrEqual(A,XRT_STR_LITERAL("linux-x86_64"))&&B.Size>13&&!memcmp(B.Data,"linux-x86_64-",13))||(xrtStrEqual(B,XRT_STR_LITERAL("linux-x86_64"))&&A.Size>13&&!memcmp(A.Data,"linux-x86_64-",13))){Why="Only one default MCP variant is allowed per platform";goto bad;}
            }
        }
        if(xrtValueObjectHas(V,XRT_STR_LITERAL("requirements"))&&!MdoExtensionText(V,"requirements",4000))goto bad;
        if(!MdoMcpTemplateKeys(C,"|schema_version||name||description||transport||protocol_version||startup_timeout_ms||request_timeout_ms||limits||tools||security||auto_reconnect||oauth|")||!MdoExtensionNumber(C,"schema_version",&N)||N!=1||!MdoExtensionText(C,"name",256)||!MdoExtensionText(C,"description",2048))goto bad;
        cstr Protocol=MdoExtensionText(C,"protocol_version",32);if(!Protocol||(strcmp(Protocol,"auto")&&strcmp(Protocol,"2025-11-25")&&strcmp(Protocol,"2026-07-28")&&strcmp(Protocol,"2025-06-18")&&strcmp(Protocol,"2025-03-26")&&strcmp(Protocol,"2024-11-05")))goto bad;
        if(!MdoExtensionNumber(C,"startup_timeout_ms",&N)||N<100||N>300000||!MdoExtensionNumber(C,"request_timeout_ms",&N)||N<100||N>600000)goto bad;
        if(!strcmp(Type,"streamable-http")||!strcmp(Type,"sse")||!strcmp(Type,"lan-http")){
            if(!strcmp(Type,"lan-http")&&(xrtValueCount(xrtValueObjectGet(Tr,XRT_STR_LITERAL("headers")))||
                xrtValueObjectHas(C,XRT_STR_LITERAL("oauth"))||
                xrtValueType(xrtValueObjectGet(Tr,XRT_STR_LITERAL("endpoint")))!=XVALUE_OBJECT))goto bad;
            if(!MdoMcpTemplateKeys(Tr,"|type||endpoint||headers|")||!MdoMcpTemplateLeaf(T,xrtValueObjectGet(Tr,XRT_STR_LITERAL("endpoint")),false,true,false))goto bad;
        }else if(!strcmp(Type,"stdio")){
            if(!MdoMcpTemplateKeys(Tr,"|type||program||arguments||environment||inherit_environment||working_directory|")||!MdoMcpTemplateLeaf(T,xrtValueObjectGet(Tr,XRT_STR_LITERAL("program")),false,false,true))goto bad;
            const xvalue* A=xrtValueObjectGet(Tr,XRT_STR_LITERAL("arguments"));if(xrtValueType(A)!=XVALUE_ARRAY||xrtValueCount(A)>256)goto bad;
            for(size_t j=0;j<xrtValueCount(A);j++)if(!MdoMcpTemplateLeaf(T,xrtValueArrayGet(A,j),false,false,false))goto bad;
            const xvalue* Cwd=xrtValueObjectGet(Tr,XRT_STR_LITERAL("working_directory"));
            if(Cwd&&xrtValueType(Cwd)!=XVALUE_NULL){
                xstrview Path={0};bool Relative=xrtValueGetString(Cwd,&Path)&&(!strcmp(Path.Data,".")||MdoExtensionRelativePath(Path.Data));
                if(!Relative&&(xrtValueType(Cwd)!=XVALUE_OBJECT||!MdoMcpTemplateLeaf(T,Cwd,false,false,false)))goto bad;
            }
        }else goto bad;
        for(size_t k=0;k<2;k++){
            const xvalue* A=xrtValueObjectGet(Tr,xrtStrView(k?"headers":"environment"));
            if(A&&(xrtValueType(A)!=XVALUE_ARRAY||xrtValueCount(A)>32))goto bad;
            for(size_t j=0;j<xrtValueCount(A);j++){
                const xvalue* E=xrtValueArrayGet(A,j);cstr Name=MdoExtensionText(E,"name",256),Ref=MdoExtensionText(E,"secret_ref",80);
                if(!MdoMcpTemplateKeys(E,"|name||secret_ref|")||!Name||!*Name||!Ref||strncmp(Ref,"input:",6)||!MdoMcpTemplateFlag(MdoMcpTemplateInput(T,Ref+6),"secret",false))goto bad;
                if(k&&!MdoMcpTemplateHeader(Name))goto bad;
                /* Header/env values, including non-secret constants, are supplied
                 * privately by the installing user. */
            }
        }
        const xvalue* O=xrtValueObjectGet(C,XRT_STR_LITERAL("oauth"));
        if(O){
            bool Deferred;
            if(!MdoMcpTemplateKeys(O,"|enabled||client_id||client_metadata_url||client_secret_ref||scope||resource_metadata_url||authorization_server||redirect_uri||auth_method||on_challenge|")||
               (xrtValueObjectHas(O,XRT_STR_LITERAL("on_challenge"))&&!xrtValueGetBool(xrtValueObjectGet(O,XRT_STR_LITERAL("on_challenge")),&Deferred)))goto bad;
            const char* Keys[]={"client_id","client_metadata_url","scope","resource_metadata_url","authorization_server","redirect_uri","auth_method"};
            for(size_t j=0;j<7;j++)if(xrtValueObjectHas(O,xrtStrView(Keys[j]))&&!MdoMcpTemplateLeaf(T,xrtValueObjectGet(O,xrtStrView(Keys[j])),false,j==1||j==3||j==4||j==5,false))goto bad;
            cstr R=MdoExtensionText(O,"client_secret_ref",80);if(xrtValueObjectHas(O,XRT_STR_LITERAL("client_secret_ref"))&&(!R||strncmp(R,"input:",6)||!MdoMcpTemplateFlag(MdoMcpTemplateInput(T,R+6),"secret",false)))goto bad;
        }
        const xvalue* Limits=xrtValueObjectGet(C,XRT_STR_LITERAL("limits")),*Tools=xrtValueObjectGet(C,XRT_STR_LITERAL("tools")),*Security=xrtValueObjectGet(C,XRT_STR_LITERAL("security"));bool B;
        if(!MdoMcpTemplateKeys(Limits,"|message_bytes||tools|")||!MdoExtensionNumber(Limits,"message_bytes",&N)||N<1024||N>16777216||!MdoExtensionNumber(Limits,"tools",&N)||N<1||N>4096||
           !MdoMcpTemplateKeys(Tools,"|allow||deny|")||!MdoMcpTemplateKeys(Security,"|default_effects||permission_profile||trust_read_only_annotations|")||!MdoExtensionText(Security,"permission_profile",32)||
           !xrtValueGetBool(xrtValueObjectGet(Security,XRT_STR_LITERAL("trust_read_only_annotations")),&B)||!xrtValueGetBool(xrtValueObjectGet(C,XRT_STR_LITERAL("auto_reconnect")),&B))goto bad;
        for(size_t k=0;k<3;k++){const xvalue* A=xrtValueObjectGet(k<2?Tools:Security,xrtStrView(k==0?"allow":k==1?"deny":"default_effects"));if(xrtValueType(A)!=XVALUE_ARRAY||xrtValueCount(A)>256)goto bad;
            for(size_t j=0;j<xrtValueCount(A);j++){xstrview S;if(!xrtValueGetString(xrtValueArrayGet(A,j),&S)||S.Size>256||memchr(S.Data,0,S.Size))goto bad;}}
    }
    if(xrtValueObjectHas(T,XRT_STR_LITERAL("capabilities"))){const xvalue* A=xrtValueObjectGet(T,XRT_STR_LITERAL("capabilities"));if(xrtValueType(A)!=XVALUE_ARRAY||xrtValueCount(A)>128)goto bad;for(size_t i=0;i<xrtValueCount(A);i++){xstrview S;if(!xrtValueGetString(xrtValueArrayGet(A,i),&S)||S.Size>1000||memchr(S.Data,0,S.Size))goto bad;}}
    return true;
bad:if(Error&&Capacity)snprintf(Error,Capacity,"%s",Why);return false;
}

/* Declaration order is the existing template's implicit default. Explicitly
 * false variants are advanced-only; a true marker takes precedence. */
static const xvalue* MdoMcpTemplateDefault(const xvalue* Template,cstr Platform)
{
    const xvalue* Variants=xrtValueObjectGet(Template,XRT_STR_LITERAL("variants")),*Fallback=NULL;
    for(size_t I=0;I<xrtValueCount(Variants);I++){
        const xvalue* V=xrtValueArrayGet(Variants,I);bool Matches=MdoExtensionSupportsPlatform(V,Platform);
        if(!Matches)continue;
        if(MdoMcpTemplateFlag(V,"default",false))return V;
        if(!Fallback&&!xrtValueObjectHas(V,XRT_STR_LITERAL("default")))Fallback=V;
    }
    return Fallback;
}
#endif

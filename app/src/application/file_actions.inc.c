#include "conversation_file.h"
#include "file_desktop.inc.c"

static bool SdkFileReferenceValid(cstr Path)
{
    if (!Path || !Path[0] || strlen(Path)>4096 || !xrtUtf8Valid(xrtStrView(Path),NULL)) return false;
    if ((Path[0]=='/' || Path[0]=='\\') && (Path[1]=='/' || Path[1]=='\\')) return false;
    for (cstr P=Path; *P; ++P) {
        if ((unsigned char)*P<32 || (unsigned char)*P==127) return false;
#if defined(_WIN32) || defined(_WIN64)
        if (*P==':' && (P!=Path+1 || (P[1]!='/' && P[1]!='\\'))) return false;
        if ((*P=='.' || *P==' ') && !P[1]) return false;
#endif
    }
    return true;
}

static bool SdkFileNeedsConfirmation(cstr Path,const xfileinfo* Info)
{
#if !defined(_WIN32) && !defined(_WIN64) && !defined(__ANDROID__)
    if (Info->Mode & 0111) return true;
#else
    (void)Info;
#endif
    const char* Dot=strrchr(Path,'.');
    if (!Dot || !Dot[1] || strlen(Dot)>16) return false;
    char Ext[20]="|";size_t N=1;
    for (cstr P=Dot+1; *P; ++P) Ext[N++]=*P>='A'&&*P<='Z'?*P+32:*P;
    Ext[N++]='|'; Ext[N]=0;
    return strstr("|exe|com|scr|pif|bat|cmd|ps1|ps1xml|psm1|vbs|vbe|js|jse|mjs|cjs|ws|wsf|wsh|hta|lnk|url|"
        "appref-ms|application|scf|msi|msp|mst|cpl|msc|reg|jar|inf|chm|gadget|diagcab|msix|appx|"
        "py|pyw|pl|rb|sh|bash|zsh|fish|run|desktop|command|appimage|apk|",Ext)!=NULL;
}

static char* SdkConversationFile(const mdo_sdk_context_v1* C,cstr Path,bool External)
{
    if (!SdkIdValid(C->ProjectId) || !SdkIdValid(C->SessionId)) return NULL;
    xwork_error Error={0}; MdoSessionInfo Info={0}; Info.Size=sizeof(Info);
    MdoSession* Session=MdoSessionLoad(C->ProjectId,C->SessionId,&Error);
    if (!Session) return NULL;
    bool Loaded=MdoSessionGetInfo(Session,&Info);
    MdoSessionRelease(Session);
    if (!Loaded) return NULL;
    bool Full=!strcmp(Info.PermissionProfile,"full-access");
    if (External) return Full ? TurnReadLocation(C,Path) : NULL;
    if (!strncmp(Path,"@external/",10)) return NULL;
    char* Native=NULL;
    xfile File=MdoConversationFileOpen(&Info,Path,&Native);
    if (File) { xrtClose(File); return Native; }
    xrtClearError();
    /* Explicit user gestures may target an external path in full access.
     * The automatic Markdown image/resource GET remains rooted. */
    if (!Full || Path[0]=='@') return NULL;
    if (xrtPathIsAbs(Path)) return xrtStrDup(Path);
    char* Base=MdoPathResolve(Info.WorkspaceRoot);
    Native=Base?xrtPathJoin(Base,Path):NULL;
    xrtFree(Base);
    return Native;
}

static bool SdkFileAction(const mdo_sdk_context_v1* C,const xvalue* P,xvalue** R,mdo_error_v1* E)
{
    cstr Action=SdkField(P,"action"),Space=SdkField(P,"space"),Path=SdkField(P,"path");
    if (!Action || !Space || !SdkFileReferenceValid(Path) ||
        (strcmp(Action,"inspect") && strcmp(Action,"open") && strcmp(Action,"edit") && strcmp(Action,"reveal")) ||
        (strcmp(Space,"native") && strcmp(Space,"conversation") && strcmp(Space,"external")))
        return MdoApplicationError(E,"sdk_arguments_invalid","Invalid file action or path","file",400,false);
    char* Source=!strcmp(Space,"native") ? (xrtPathIsAbs(Path)?xrtStrDup(Path):NULL) :
        SdkConversationFile(C,Path,!strcmp(Space,"external"));
    char* Native=SdkFileReferenceValid(Source) && xrtPathIsAbs(Source)?xrtPathAbs(Source):NULL;
    xrtFree(Source);
    if (!Native) return MdoApplicationError(E,"file_reference_unavailable","File reference unavailable in this session","file",404,false);
#if defined(_WIN32) || defined(_WIN64)
    for (char* At=Native;*At;At++) if (*At=='/') *At='\\';
#endif
    xfileinfo Info={0};
    bool Exists=xrtPathStat(Native,false,&Info);
    if (!Exists) xrtClearError();
    bool Regular=Exists && Info.Type==XFILE_TYPE_FILE;
    bool Risk=Regular && SdkFileNeedsConfirmation(Native,&Info);
    bool Inspect=!strcmp(Action,"inspect"),Reveal=!strcmp(Action,"reveal");
    bool Confirm=false,ParentOnly=false;
    if (Reveal) xrtValueGetBool(SdkGet(P,"parent_only"),&ParentOnly);
    xrtValueGetBool(SdkGet(P,"confirm"),&Confirm);
    cstr Revision=SdkField(P,"revision");
    xvalue* Result=Regular?SdkFileInfo(&Info):xrtValueObject();
    char* Parent=NULL;
    bool Ok=false;
    if (!Result || !SdkPut(Result,"path",Native) || !SdkPut(Result,"platform",MDO_FILE_PLATFORM) ||
        !xrtValueObjectSetNew(Result,XRT_STR_LITERAL("exists"),xrtValueBool(Regular)) ||
        !xrtValueObjectSetNew(Result,XRT_STR_LITERAL("confirm_required"),xrtValueBool(Risk)) ||
        !xrtValueObjectSetNew(Result,XRT_STR_LITERAL("parent"),xrtValueBool(!Regular || ParentOnly))) {
        MdoApplicationError(E,"allocation_failed","Cannot prepare file action","file",500,false); goto done;
    }
    if (Inspect) { Ok=true; goto done; }
    if (!Regular && !Reveal) {
        MdoApplicationError(E,"file_reference_unavailable","File not available","file",404,false); goto done;
    }
    if (Revision && (!Regular || !SdkField(Result,"revision") || strcmp(Revision,SdkField(Result,"revision")))) {
        MdoApplicationError(E,"file_reference_changed","File changed since inspection","file",409,false); goto done;
    }
    if (Risk && !strcmp(Action,"open") && (!Confirm || !Revision)) {
        MdoApplicationError(E,"file_open_confirmation","Opening this file may run a program","file",409,false); goto done;
    }
    if (!Regular || ParentOnly) {
        Parent=xrtPathParent(Native);
        if (!Parent || !xrtPathStat(Parent,false,&Info) || Info.Type!=XFILE_TYPE_DIRECTORY) {
            MdoApplicationError(E,"file_reference_unavailable","Parent directory unavailable","file",404,false); goto done;
        }
    }
    Ok=SdkDesktopFile(Parent?Parent:Native,Action,Parent!=NULL);
    if (!Ok) MdoApplicationError(E,"file_action_unavailable","Desktop application unavailable or cancelled","file",422,false);
done:
    xrtFree(Parent); xrtFree(Native);
    if (Ok) *R=Result; else xrtValueRelease(Result);
    return Ok;
}

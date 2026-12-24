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

static bool SdkFileSession(const mdo_sdk_context_v1* C,MdoSessionInfo* Info)
{
    if (!SdkIdValid(C->ProjectId) || !SdkIdValid(C->SessionId)) return false;
    xwork_error Error={0}; Info->Size=sizeof(*Info);
    MdoSession* Session=MdoSessionLoad(C->ProjectId,C->SessionId,&Error);
    if (!Session) return false;
    bool Loaded=MdoSessionGetInfo(Session,Info);
    MdoSessionRelease(Session);
    return Loaded;
}

/* Suggestions never inherit full-access fallback, even for absolute paths in
 * model output. Reopen the chosen relative path under the same session root
 * for inspect and for each action. No lookup writes to the session. */
static char* SdkWorkspaceReference(cstr Root,cstr Path)
{
    char* Native=NULL;
    xfile File=MdoMarkdownOpen(Root,Path,&Native);
    xfileinfo Info={0};
    bool Regular=File && xrtFileStat(File,&Info) && Info.Type==XFILE_TYPE_FILE;
    if (File) xrtClose(File);
    if (!Regular) { xrtFree(Native); xrtClearError(); return NULL; }
    return Native;
}

static bool SdkFileCandidates(const mdo_sdk_context_v1* C,const xvalue* P,cstr Path,xvalue** R,mdo_error_v1* E)
{
    const xvalue* Hints=SdkGet(P,"candidates");
    if (!SdkPortablePath(Path) || Path[0]=='@' || xrtValueType(Hints)!=XVALUE_ARRAY || xrtValueCount(Hints)>64)
        return MdoApplicationError(E,"sdk_arguments_invalid","Use a relative file name and up to 64 candidates","file",400,false);
    MdoSessionInfo Info={0};
    char* Root=SdkFileSession(C,&Info) ? MdoPathResolve(Info.WorkspaceRoot) : NULL;
    if (!Root) return MdoApplicationError(E,"file_reference_unavailable","Session workspace unavailable","file",404,false);
    xvalue* Items=xrtValueArray();
    bool Ok=Items!=NULL;
    for (size_t I=0;Ok && I<xrtValueCount(Hints);++I) {
        cstr Hint=SdkText(xrtValueArrayGet(Hints,I));
        if (!SdkFileReferenceValid(Hint) || Hint[0]=='@' || !SdkFileSuffix(Hint,Path)) continue;
        char* Native=SdkWorkspaceReference(Root,Hint);
        if (!Native) continue;
        char* Relative=xrtPathRel(Root,Native);
        xrtFree(Native);
#if defined(_WIN32) || defined(_WIN64)
        if (Relative) for (char* At=Relative;*At;At++) if (*At=='\\') *At='/';
#endif
        if (SdkPortablePath(Relative) && SdkFileSuffix(Relative,Path)) {
            xvalue* Row=xrtValueObject();
            Ok=Row && SdkPut(Row,"path",Relative) && SdkPutUInt(Row,"index",I);
            if (Ok) Ok=xrtValueArrayAppendNew(Items,Row);
            else xrtValueRelease(Row);
        }
        xrtFree(Relative);
    }
    if (Ok && !xrtValueCount(Items)) {
        xrtValueRelease(Items);
        return SdkFileWalk(C,Root,Path,32,true,true,R,E);
    }
    xrtFree(Root);
    xvalue* Result=Ok ? xrtValueObject() : NULL;
    Ok=Result && xrtValueObjectSet(Result,XRT_STR_LITERAL("items"),Items);
    xrtValueRelease(Items);
    if (!Ok) {
        xrtValueRelease(Result);
        return MdoApplicationError(E,"allocation_failed","Cannot collect file references","file",500,false);
    }
    *R=Result;
    return true;
}

static char* SdkConversationFile(const mdo_sdk_context_v1* C,cstr Path,cstr Space)
{
    MdoSessionInfo Info={0};
    if (!SdkFileSession(C,&Info)) return NULL;
    if (!strcmp(Space,"workspace")) {
        if (!SdkPortablePath(Path) || Path[0]=='@') return NULL;
        char* Root=MdoPathResolve(Info.WorkspaceRoot);
        char* Native=Root ? SdkWorkspaceReference(Root,Path) : NULL;
        xrtFree(Root);
        return Native;
    }
    bool Full=!strcmp(Info.PermissionProfile,"full-access");
    if (!strcmp(Space,"external")) return Full ? TurnReadLocation(C,Path) : NULL;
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
    if (Action && !strcmp(Action,"resolve") && Space && !strcmp(Space,"conversation") && SdkFileReferenceValid(Path)) {
        if (!SdkFileCandidates(C,P,Path,R,E)) return false;
        return SdkPut(*R,"platform",MDO_FILE_PLATFORM);
    }
    if (!Action || !Space || !SdkFileReferenceValid(Path) ||
        (strcmp(Action,"inspect") && strcmp(Action,"open") && strcmp(Action,"edit") && strcmp(Action,"reveal")) ||
        (strcmp(Space,"native") && strcmp(Space,"conversation") && strcmp(Space,"external") && strcmp(Space,"workspace")))
        return MdoApplicationError(E,"sdk_arguments_invalid","Invalid file action or path","file",400,false);
    char* Source=!strcmp(Space,"native") ? (xrtPathIsAbs(Path)?xrtStrDup(Path):NULL) :
        SdkConversationFile(C,Path,Space);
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

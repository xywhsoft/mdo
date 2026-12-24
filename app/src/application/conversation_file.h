#ifndef MDO_CONVERSATION_FILE_H
#define MDO_CONVERSATION_FILE_H
#include "../../include/mdo/sessions.h"
#include "../../include/mdo/home.h"

/* Open under an anchored root: both lexical traversal and intermediate links
 * remain constrained to the session workspace or its own artifact directory. */
static xfile MdoMarkdownOpen(cstr Base,cstr Requested,char** Native) {
    if(!Base||!Base[0])return NULL;
    char* Joined=xrtPathIsRooted(Requested)?xrtStrDup(Requested):xrtPathJoin(Base,Requested);
    char* Absolute=Joined?xrtPathAbs(Joined):NULL;xrtFree(Joined);
    char* Relative=Absolute?xrtPathRel(Base,Absolute):NULL;
    if(!Relative||xrtPathIsRooted(Relative)||!strcmp(Relative,"..")||!strncmp(Relative,"../",3)||!strncmp(Relative,"..\\",3)){
        xrtFree(Absolute);xrtFree(Relative);return NULL;
    }
    xroot Root=xrtRootOpen(Base);xfile File=NULL;
    if(Root){xfileoptions Options;xrtFileOptionsInit(&Options);Options.Flags=XFILE_READ|XFILE_NOFOLLOW;
        File=xrtRootFileOpen(Root,Relative,&Options);xrtRootClose(Root);}
    xrtFree(Relative);
    if(File)*Native=Absolute;else xrtFree(Absolute);
    return File;
}

static xfile MdoConversationFileOpen(const MdoSessionInfo* Info,cstr Path,char** Native)
{
    char* Workspace=MdoPathResolve(Info->WorkspaceRoot);
    char Relative[320];
    snprintf(Relative,sizeof(Relative),"sessions/%s/%s",Info->ProjectId,Info->Id);
    char* SessionRoot=MdoHomeExternalPath(Relative);
    bool UploadAlias=!strncmp(Path,"@uploads/",9);
    xfile File=UploadAlias?MdoMarkdownOpen(SessionRoot,Path+1,Native):MdoMarkdownOpen(Workspace,Path,Native);
    if(!File&&!UploadAlias){xrtClearError();File=MdoMarkdownOpen(SessionRoot,Path,Native);}
    xrtFree(Workspace);xrtFree(SessionRoot);
    return File;
}
#endif

#include "../../include/mdo/extensions.h"
#include "../../include/mdo/extension_files.h"
#include "../../include/mdo/extension_manifest.h"
#include "../../generated/builtin-extensions/index.h"

bool MdoExtensionsEditableSource(cstr Kind,cstr Source)
{
    return Source&&(!strcmp(Source,"manual")||(!strcmp(Source,"builtin")&&Kind&&(!strcmp(Kind,"agents")||!strcmp(Kind,"subagents"))));
}
bool MdoExtensionsBuiltinRole(cstr Kind,cstr Directory,cstr Ref)
{
    if(!Kind||!Directory||!Ref||(strcmp(Kind,"agents")&&strcmp(Kind,"subagents")))return false;
    char Identity[170];snprintf(Identity,sizeof(Identity),"%s:%s",!strcmp(Kind,"agents")?"agent":"subagent",Directory);
    if(strcmp(Identity,Ref))return false;
    for(size_t I=0;I<sizeof(MdoBuiltinExtensions)/sizeof(*MdoBuiltinExtensions);I++)
        if(!strcmp(Kind,MdoBuiltinExtensions[I].Kind)&&!strcmp(Directory,MdoBuiltinExtensions[I].Id))return true;
    return false;
}
/* Builtin ZIPs are immutable application VFS files. Borrow the handle for
 * the regular install transaction, including both digest checks. Only the
 * extracted staging directory and recovery records belong on disk. */
static bool MdoExtInstallPackaged(size_t I,cstr Directory,cstr Expected,bool Trust,xcancel* Cancel,xvalue** Result,char Error[512])
{
    char* Packaged=xrtFormat("/app/generated/builtin-extensions/%s",MdoBuiltinExtensions[I].File);
    xfileoptions Options;xrtFileOptionsInit(&Options);Options.Flags=XFILE_READ;
    xfile Input=Packaged?xrtVfsOpen(MdoHomeApplicationVfs(),Packaged,&Options):NULL;
    xrtFree(Packaged);
    xvalue* Credits=xrtValueObject();
    bool Ok=Input&&Credits&&(!Cancel||!xrtCancelRequested(Cancel))&&
        xrtValueObjectSetNew(Credits,XRT_STR_LITERAL("source"),xrtValueString(XRT_STR_LITERAL("builtin")))&&
        xrtValueObjectSetNew(Credits,XRT_STR_LITERAL("expected_revision"),xrtValueString(xrtStrView(Expected)))&&
        xrtValueObjectSetNew(Credits,XRT_STR_LITERAL("sha256"),xrtValueString(xrtStrView(MdoBuiltinExtensions[I].Sha256)))&&
        MdoExtInstallArchive(MdoBuiltinExtensions[I].Kind,Directory,NULL,Input,Credits,Trust,Cancel,Result,Error);
    xrtValueRelease(Credits);
    if(Input)xrtClose(Input);
    return Ok;
}
bool MdoExtensionsRestoreBuiltin(cstr Kind,cstr Directory,cstr Expected,bool Trust,xcancel* Cancel,xvalue** Result,char Error[512])
{
    *Result=NULL;
    xvalue* Before=MdoExtensionsRead(Kind,Directory,Error);
    bool Allowed=Before&&MdoExtensionsEditableSource(Kind,MdoExtensionText(Before,"source",16))&&
        MdoExtensionsBuiltinRole(Kind,Directory,MdoExtensionText(Before,"id",MDO_EXTENSION_REF_BYTES));
    xrtValueRelease(Before);
    if(!Allowed){snprintf(Error,512,"Only the matching local builtin role can be restored");return false;}
    /* Called by the normal manager after revision, retirement and source checks.
     * The archive and digest come only from this executable's VFS. */
    for(size_t I=0;I<sizeof(MdoBuiltinExtensions)/sizeof(*MdoBuiltinExtensions);I++){
        if(strcmp(Kind,MdoBuiltinExtensions[I].Kind)||strcmp(Directory,MdoBuiltinExtensions[I].Id))continue;
        bool Ok=MdoExtInstallPackaged(I,Directory,Expected,Trust,Cancel,Result,Error);
        if(!Ok&&!Error[0])snprintf(Error,512,"Cannot restore the packaged builtin role");
        return Ok;
    }
    snprintf(Error,512,"No packaged builtin role matches this directory");return false;
}

/* Keep the first-install receipt for downgrades. Only retire an intact
 * product copy when no active extension still depends on it. */
static bool MdoExtRetireExplorer(const xvalue* Receipts,char Error[512])
{
    cstr Kind="skills",Id="project-explorer",Key="skills:project-explorer";
    cstr Receipt=MdoExtensionText(Receipts,Key,64);
    if(!Receipt||strlen(Receipt)!=64)return true;
    if(!MdoExtLock)return false;
    xrtMutexLock(MdoExtLock);
    xvalue* State=MdoExtReadJson(MDO_EXT_STATE,MDO_EXT_STATE_LIMIT,true),*Result=NULL;
    const xvalue* Record=xrtValueObjectGet(State,xrtStrView(Key));
    cstr Source=MdoExtensionText(Record,"source",16),Hash=MdoExtensionText(Record,"sha256",64);
    cstr Ref=MdoExtensionText(Record,"logical_id",MDO_EXTENSION_REF_BYTES);
    char Why[512]={0};
    bool Retire=Source&&!strcmp(Source,"builtin")&&Hash&&!strcmp(Hash,Receipt)&&
        Ref&&!strcmp(Ref,"skill:project-explorer")&&!MdoGraphBool(Record,"pending_remove",false)&&
        !MdoExtBusy(Kind,Id)&&MdoExtVerify(Kind,Id,State,NULL,Why)&&MdoExtRetireValidLocked(Kind,Id,Why);
    bool Ok=!Retire||MdoExtUninstallLocked(Kind,Id,&Result,Error);
    xrtValueRelease(Result);xrtValueRelease(State);
    xrtMutexUnlock(MdoExtLock);
    if(Ok)xrtClearError();
    return Ok;
}

/* A separate receipt remembers first installation even after uninstall. It
 * prevents a packaged fallback from reviving removed/disabled extensions. */
static bool MdoExtensionsSeedBuiltinsMode(bool Migrate,bool PluginsOnly,char Error[512])
{
    bool Missing=false;char* Text=MdoExtensionRead("data/extensions/builtins.json",true,128u*1024u,&Missing);
    xvalue* Receipts=Text?xrtJsonParse(xrtStrView(Text)):Missing?xrtValueObject():NULL;xrtFree(Text);
    if(!Receipts||xrtValueType(Receipts)!=XVALUE_OBJECT){xrtValueRelease(Receipts);snprintf(Error,512,"Cannot read builtin extension installation receipts");return false;}
    xvalue* Rows=NULL;
    bool Ok=PluginsOnly||Migrate||MdoExtRetireExplorer(Receipts,Error),Changed=Missing;
    for(size_t I=0;Ok&&I<sizeof(MdoBuiltinExtensions)/sizeof(*MdoBuiltinExtensions);I++){
        cstr Kind=MdoBuiltinExtensions[I].Kind,Id=MdoBuiltinExtensions[I].Id,Sha=MdoBuiltinExtensions[I].Sha256;
        if(PluginsOnly&&strcmp(Kind,"plugins"))continue;
        bool Browser=!strcmp(Kind,"plugins")&&!strcmp(Id,"mdo.browser-use");
        if(Browser){
            if(strcmp(MdoExtensionRuntimePlatform(),"windows-x86_64"))continue;
            if(!Rows)Rows=MdoExtensionsSnapshot(Error);
            if(!Rows){Ok=false;break;}
            /* Use the store directory in place, including after adoption.
             * Never shadow a manual copy or create a duplicate logical ID. */
            bool Conflict=false,Present=false;
            size_t PluginCount=0;
            for(size_t J=0;J<xrtValueCount(Rows);J++){
                const xvalue* Row=xrtValueArrayGet(Rows,J);
                cstr Category=MdoExtensionText(Row,"kind",32),Dir=MdoExtensionText(Row,"directory_id",96);
                if(!Category||strcmp(Category,Kind)||!Dir)continue;
                cstr Ref=MdoExtensionText(Row,"id",MDO_EXTENSION_REF_BYTES);
                PluginCount++;
                if(!strcmp(Dir,"mdo.browser-use"))Present=true;
                if(!strcmp(Dir,MDO_BROWSER_USE_WORK)){Id=Dir;Present=true;}
                else if(strcmp(Dir,"mdo.browser-use")&&Ref&&!strcmp(Ref,MDO_BROWSER_USE_REF))Conflict=true;
            }
            /* Leave full user catalogues intact instead of pushing them into recovery. */
            if(Conflict||(!Present&&PluginCount>=32))continue;
        }
        if(MdoExtensionsRecoveryBlocked(Kind,Id,NULL))continue;
        char* Key=xrtFormat("%s:%s",Kind,Id),*Root=MdoExtensionsRoot(Kind,Id);
        bool Exists=false;xfileinfo Info={0};Ok=Key&&Root&&MdoHomeExternalStat(Root,&Exists,&Info);
        const xvalue* Before=Key?xrtValueObjectGet(Receipts,xrtStrView(Key)):NULL;
        const xvalue* Installed=NULL;
        if(Ok&&Exists){
            if(!Rows){Rows=MdoExtensionsSnapshot(Error);Ok=Rows!=NULL;}
            for(size_t J=0;J<xrtValueCount(Rows);J++){
                const xvalue* Row=xrtValueArrayGet(Rows,J);
                cstr Directory=MdoExtensionText(Row,"directory_id",96);
                cstr Category=MdoExtensionText(Row,"kind",32);
                if(Directory&&Category&&!strcmp(Directory,Id)&&!strcmp(Category,Kind)){
                    Installed=Row;
                    break;
                }
            }
        }
        cstr Source=Installed?MdoExtensionText(Installed,"source",16):NULL;
        const xvalue* Record=xrtValueObjectGet(Installed,XRT_STR_LITERAL("installation"));
        cstr InstalledSha=MdoExtensionText(Record,"sha256",64);
        bool Pending=false;xrtValueGetBool(xrtValueObjectGet(Record,XRT_STR_LITERAL("pending_remove")),&Pending);
        /* Browser Use is a product setting. If a manual copy is removed,
         * restore access to the switch without enabling automation. */
        bool First=(!Before||Browser)&&!Exists,Update=Exists&&!Pending&&Source&&!strcmp(Source,"builtin")&&
            (!MdoExtensionRefValid(MdoExtensionText(Installed,"id",MDO_EXTENSION_REF_BYTES))||!InstalledSha||strcmp(InstalledSha,Sha));
        bool Adopt=Browser&&Exists&&!Pending&&Source&&!strcmp(Source,"store")&&MdoExtBrowserRelease(Id,Record);
        Update=Update||Adopt;
        char ApprovedRevision[65]={0};
        if(Ok&&Update){
            /* The installed receipt, rather than the new manifest parser,
             * proves whether an old builtin is safe to upgrade. */
            cstr Approved=MdoExtensionText(Record,"directory_digest",64);char Why[512]={0};
            bool Unchanged=Approved&&MdoExtensionsFingerprint(Kind,Id,ApprovedRevision,NULL,Why)&&!strcmp(Approved,ApprovedRevision);
            if(!Unchanged){
                if(Migrate&&!Adopt){Ok=false;snprintf(Error,512,"Builtin %.96s was modified or could not be verified; its files were preserved. Inspect or restore it before retrying",Id);}
                else Update=false; /* Settings and other builtins remain usable. */
            }
        }
        if(Ok&&(First||Update)){
            xvalue* Result=NULL;
            Ok=MdoExtInstallPackaged(I,Id,Update?ApprovedRevision:"",true,NULL,&Result,Error);
            xrtValueRelease(Result);
        }
        xstrview PreviousSha={0};
        if(Ok&&(!xrtValueGetString(Before,&PreviousSha)||!xrtStrEqual(PreviousSha,xrtStrView(Sha)))){
            Ok=xrtValueObjectSetNew(Receipts,xrtStrView(Key),xrtValueString(xrtStrView(Sha)));
            Changed=true;
        }
        xrtFree(Key);xrtFree(Root);
    }
    if(Ok&&Changed){
        Text=xrtJsonStringify(Receipts,false,NULL);
        Ok=Text&&MdoHomeAtomicWrite("data/extensions/builtins.json",Text,strlen(Text),false);
        xrtFree(Text);
    }
    xrtValueRelease(Rows);xrtValueRelease(Receipts);if(Ok)Error[0]=0;else if(!Error[0])snprintf(Error,512,"Cannot initialize builtin extension directories");return Ok;
}
bool MdoExtensionsSeedBuiltinPlugins(char Error[512])
{
    if(strcmp(MdoExtensionRuntimePlatform(),"windows-x86_64"))return true;
    return MdoExtensionsSeedBuiltinsMode(false,true,Error);
}
bool MdoExtensionsSeedBuiltins(char Error[512]){return MdoExtensionsSeedBuiltinsMode(false,false,Error);}
bool MdoExtensionsMigrateBuiltins(char Error[512]){return MdoExtensionsSeedBuiltinsMode(true,false,Error);}

bool MdoExtensionsBuiltinUpdatePending(cstr Kind,cstr Directory,const xvalue* Row)
{
    const xvalue* Record=xrtValueObjectGet(Row,XRT_STR_LITERAL("installation"));
    cstr Source=MdoExtensionText(Record,"source",16),Hash=MdoExtensionText(Record,"sha256",64);bool Removing=false;
    xrtValueGetBool(xrtValueObjectGet(Record,XRT_STR_LITERAL("pending_remove")),&Removing);
    if(!Source||strcmp(Source,"builtin")||Removing)return false;
    for(size_t I=0;I<sizeof(MdoBuiltinExtensions)/sizeof(*MdoBuiltinExtensions);I++)
        if(!strcmp(Kind,MdoBuiltinExtensions[I].Kind)&&Directory&&(!strcmp(Directory,MdoBuiltinExtensions[I].Id)||
           (!strcmp(Kind,"plugins")&&!strcmp(Directory,MDO_BROWSER_USE_WORK)&&!strcmp(MdoBuiltinExtensions[I].Id,"mdo.browser-use"))))
        {
            char Why[512]={0};
            return !MdoExtensionRefValid(MdoExtensionText(Row,"id",MDO_EXTENSION_REF_BYTES))||!Hash||strcmp(Hash,MdoBuiltinExtensions[I].Sha256)||!MdoExtensionsVerify(Kind,Directory,NULL,Why);
        }
    return false;
}

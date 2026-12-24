/* Only registered, enabled programs get command entries. Never search PATH or
 * execute a program to discover capabilities. state.json is the Windows
 * dispatch index as well as the durable registry, published in one rename. */
static bool CliRelativeValid(cstr P)
{return P&&strlen(P)<4096&&MdoExtensionRelativePath(P)&&!strncmp(P,"external-tools/",15);}
static bool CliAliasesValid(const xvalue* R)
{
    const xvalue* A=xrtValueObjectGet(R,XRT_STR_LITERAL("aliases"));if(!A)return true;
    size_t Base=xrtValueCount(xrtValueObjectGet(R,XRT_STR_LITERAL("commands")));if(!Base)Base=1;
    if(xrtValueType(A)!=XVALUE_ARRAY||Base+xrtValueCount(A)>64)return false;
    for(size_t I=0;I<xrtValueCount(A);I++){xstrview V;if(!xrtValueGetString(xrtValueArrayGet(A,I),&V)||memchr(V.Data,0,V.Size)||!MdoCliCommandName(V.Data))return false;}return true;
}
static bool CliStoredMapValid(const xvalue* Map)
{
    if(!Map)return true;
    if(xrtValueType(Map)!=XVALUE_OBJECT||xrtValueCount(Map)>1024)return false;
    for(size_t I=0;I<xrtValueCount(Map);I++){xstrview Name;const xvalue* Row=xrtValueObjectAt(Map,I,&Name);if(memchr(Name.Data,0,Name.Size)||!MdoCliCommandName(Name.Data)||!CliRelativeValid(CliText(Row,"target",4096))||!MdoExtensionDirectoryId(CliText(Row,"tool_id",96)))return false;
        if(xrtValueObjectHas(Row,XRT_STR_LITERAL("script"))&&(!CliRelativeValid(CliText(Row,"script",4096))||!MdoExtensionDirectoryId(CliText(Row,"provider_id",96))))return false;
        const xvalue* Args=xrtValueObjectGet(Row,XRT_STR_LITERAL("args"));if(xrtValueType(Args)!=XVALUE_ARRAY||xrtValueCount(Args)>64)return false;
        for(size_t J=0;J<xrtValueCount(Args);J++){xstrview V;if(!xrtValueGetString(xrtValueArrayGet(Args,J),&V)||V.Size>32768||memchr(V.Data,0,V.Size))return false;}}
    return true;
}
static bool CliMapAdd(xvalue* Map,const xvalue* Tool,cstr Name,cstr Relative,const xvalue* Args)
{
    cstr Script=NULL;
    if(xrtValueObjectHas(Tool,XRT_STR_LITERAL("interpreter"))){
        Script=Relative;Relative=CliText(Tool,"provider_target",4096);
        Args=xrtValueObjectGet(Tool,XRT_STR_LITERAL("prefix"));
        if(!CliRelativeValid(Script)||!Args)return false;
    }
    char Key[65];snprintf(Key,sizeof(Key),"%s",Name);
#if defined(_WIN32) || defined(_WIN64)
    for(char* C=Key;*C;C++)if(*C>='A'&&*C<='Z')*C+=32;
#endif
    if(!MdoCliCommandName(Key)||!CliRelativeValid(Relative))return false;
    const xvalue* Old=xrtValueObjectGet(Map,xrtStrView(Key));
    if(Old){if(!strcmp(CliText(Old,"tool_id",96),CliText(Tool,"directory_id",96))&&!strcmp(CliText(Old,"target",4096),Relative))return true;
        snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Command '%s' is already provided by %s; disable it or choose another command name",Key,CliText(Old,"tool_id",96));return false;}
    if(xrtValueCount(Map)>=1024)return false;
    char* Native=MdoHomeExternalPath(Relative);bool Present=Native&&CliPresent(Native);xrtFree(Native);
    if(!Present){snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Command '%s' program does not exist: %.130s",Key,Relative);return false;}
    xvalue* Row=xrtValueObject();bool Ok=Row&&CliSet(Row,"target",Relative)&&CliSet(Row,"tool_id",CliText(Tool,"directory_id",96));
    if(Script)Ok=Ok&&CliSet(Row,"script",Script)&&CliSet(Row,"provider_id",CliText(Tool,"provider_id",96));
    if(Args)Ok=Ok&&xrtValueObjectSet(Row,XRT_STR_LITERAL("args"),Args);else Ok=Ok&&xrtValueObjectSetNew(Row,XRT_STR_LITERAL("args"),xrtValueArray());
    Ok=Ok&&xrtValueObjectSet(Map,xrtStrView(Key),Row);xrtValueRelease(Row);return Ok;
}
static xvalue* CliCommandMap(void)
{
    xvalue* Map=xrtValueObject();if(!Map)return NULL;
    for(size_t I=0;I<xrtValueCount(CliItems());I++){
        const xvalue* R=xrtValueArrayGet(CliItems(),I);if(!CliBool(R,"valid",false)||!CliBool(R,"enabled",true))continue;
        bool Ok=CliAliasesValid(R);cstr Root=CliText(R,"managed_root",4096),Relative=CliText(R,"relative_path",4096);
        const xvalue* Commands=xrtValueObjectGet(R,XRT_STR_LITERAL("commands"));
        if(xrtValueCount(Commands)){
            Ok=Ok&&MdoCliCommandsValid(Commands,NULL);
            for(size_t J=0;Ok&&J<xrtValueCount(Commands);J++){
                const xvalue* C=xrtValueArrayGet(Commands,J);char* Target=xrtFormat("%s/%s",Root,CliText(C,"entry",4096));
                Ok=Target&&CliMapAdd(Map,R,CliText(C,"name",64),Target,xrtValueObjectGet(C,XRT_STR_LITERAL("args")));xrtFree(Target);
            }
        }else Ok=Ok&&CliMapAdd(Map,R,CliText(R,"command",64),Relative,NULL);
        const xvalue* Aliases=xrtValueObjectGet(R,XRT_STR_LITERAL("aliases"));
        for(size_t J=0;Ok&&J<xrtValueCount(Aliases);J++){xstrview Name={0};xrtValueGetString(xrtValueArrayGet(Aliases,J),&Name);Ok=CliMapAdd(Map,R,Name.Data,Relative,NULL);}
        if(!Ok){xrtValueRelease(Map);return NULL;}
    }
    return Map;
}
static char* CliWrapper(const xvalue* Row)
{
    /* exec the real entry, rather than a raw symlink: portable Linux runtime
     * scripts derive their loader/library paths from their own $0. */
    cstr Header="#!/bin/sh\n# mdo managed command v1\ncase $0 in */*) self=$0;; *) self=$(command -v -- \"$0\") || exit 126;; esac\nbin=${self%/*}\nhome=$(CDPATH= cd -- \"$bin/../../..\" && pwd -P) || exit 126\nexec \"$home/\"";
    cstr Script=CliText(Row,"script",4096);
    const xvalue* Args=xrtValueObjectGet(Row,XRT_STR_LITERAL("args"));size_t Capacity=strlen(Script)*4+strlen(Header)+strlen(CliText(Row,"target",4096))*4+64;
    for(size_t I=0;I<xrtValueCount(Args);I++){xstrview V={0};xrtValueGetString(xrtValueArrayGet(Args,I),&V);Capacity+=V.Size*4+4;}
    char* Out=xrtMalloc(Capacity);if(!Out)return NULL;strcpy(Out,Header);size_t At=strlen(Out);
    for(size_t I=0;I<=xrtValueCount(Args)+(Script[0]?1u:0u);I++){
        xstrview V=xrtStrView(CliText(Row,"target",4096));
        if(I)Out[At++]=' ';
        if(I>xrtValueCount(Args)){memcpy(Out+At,"\"$home/\"",8);At+=8;V=xrtStrView(Script);}
        else if(I)xrtValueGetString(xrtValueArrayGet(Args,I-1),&V);
        Out[At++]='\'';
        for(size_t J=0;J<V.Size;J++){if(V.Data[J]=='\''){memcpy(Out+At,"'\\''",4);At+=4;}else Out[At++]=V.Data[J];}Out[At++]='\'';}
    memcpy(Out+At," \"$@\"\n",7);return Out;
}
static bool CliFileMatches(cstr Relative,const void* Bytes,size_t Length)
{
    if(!Bytes||!Length)return false;
    bool Exists=false;xfileinfo Info;if(!MdoHomeExternalStat(Relative,&Exists,&Info)||!Exists||Info.Type!=XFILE_TYPE_FILE||Info.Size!=Length)return false;
    xfile F=MdoHomeOpenRead(Relative);uint8 Buffer[32768];size_t At=0;bool Ok=F!=NULL;
    while(Ok&&At<Length){size_t N=0,Want=Length-At;if(Want>sizeof(Buffer))Want=sizeof(Buffer);Ok=xrtRead(F,Buffer,Want,&N)&&N==Want&&!memcmp(Buffer,(const uint8*)Bytes+At,N);At+=N;}xrtClose(F);return Ok;
}
static void CliAliasPath(char Out[128],xstrview Name)
{snprintf(Out,128,"data/external-tools/bin/%.*s%s",(int)Name.Size,Name.Data,
#if defined(_WIN32) || defined(_WIN64)
    ".exe"
#else
    ""
#endif
);}
/* Interpreter resolution is by logical ID + named native export. Never pass
 * script paths through a shell, user site-packages or process-wide PYTHONPATH. */
static char* CliInterpreterTarget(const xvalue* Provider,cstr Export)
{
    if(!CliBool(Provider,"valid",false)||!CliBool(Provider,"enabled",true)||
       xrtValueObjectHas(Provider,XRT_STR_LITERAL("interpreter")))return NULL;
    const xvalue* Commands=xrtValueObjectGet(Provider,XRT_STR_LITERAL("commands"));
    if(!xrtValueCount(Commands)&&!strcmp(CliText(Provider,"command",64),Export))
        return xrtStrDup(CliText(Provider,"relative_path",4096));
    for(size_t I=0;I<xrtValueCount(Commands);I++){
        const xvalue* Command=xrtValueArrayGet(Commands,I);
        if(!strcmp(CliText(Command,"name",64),Export)&&!xrtValueCount(xrtValueObjectGet(Command,XRT_STR_LITERAL("args"))))
            return xrtFormat("%s/%s",CliText(Provider,"managed_root",4096),CliText(Command,"entry",4096));
    }
    return NULL;
}
static bool CliPythonPrefix(const xvalue* Tool,xvalue* Args)
{
    const xvalue* Paths=xrtValueObjectGet(Tool,XRT_STR_LITERAL("python_paths"));
    if(!Paths)return true;
    /* The path list and script depth are separate argv values, never code.
     * Leave sys.path free of cwd, global pip targets, user site and .pth hooks. */
    const char* Flags[]={"-I","-B","-S","-X","utf8","-c",
        "import os,sys,runpy; depth=int(sys.argv[1]); n=int(sys.argv[2]); "
        "paths=sys.argv[3:3+n]; del sys.argv[:3+n]; "
        "root=os.path.abspath(os.path.join(sys.argv[0],*(['..']*depth))); "
        "sys.path[:0]=[os.path.join(root,p) for p in paths]+[os.path.dirname(sys.argv[0])]; "
        "runpy.run_path(sys.argv[0],run_name='__main__')"};
    for(size_t I=0;I<sizeof(Flags)/sizeof(*Flags);I++)
        if(!xrtValueArrayAppendNew(Args,xrtValueString(xrtStrView(Flags[I]))))return false;
    int Depth=1;for(cstr P=CliText(Tool,"entry",4096);*P;P++)if(*P=='/')Depth++;
    char Number[24];snprintf(Number,sizeof(Number),"%d",Depth);
    if(!xrtValueArrayAppendNew(Args,xrtValueString(xrtStrView(Number))))return false;
    snprintf(Number,sizeof(Number),"%u",(unsigned)xrtValueCount(Paths));
    if(!xrtValueArrayAppendNew(Args,xrtValueString(xrtStrView(Number))))return false;
    for(size_t I=0;I<xrtValueCount(Paths);I++){
        const xvalue* V=xrtValueArrayGet(Paths,I);xstrview P={0};
        if(!xrtValueGetString(V,&P))return false;
        char* Dir=xrtFormat("%s/%s",CliText(Tool,"managed_root",4096),P.Data);
        xfileinfo Info;bool Present=false;
        bool Ok=Dir&&MdoHomeExternalStat(Dir,&Present,&Info)&&Present&&Info.Type==XFILE_TYPE_DIRECTORY;
        xrtFree(Dir);if(!Ok||!xrtValueArrayAppend(Args,V))return false;
    }
    return true;
}
static bool CliBindInterpreters(xvalue* Items)
{
    for(size_t I=0;I<xrtValueCount(Items);I++){
        xvalue* R=xrtValueArrayGet(Items,I);
        const xvalue* Runtime=xrtValueObjectGet(R,XRT_STR_LITERAL("interpreter"));
        if(!Runtime||!CliBool(R,"enabled",true)||!CliBool(R,"valid",false))continue;
        const xvalue* Provider=NULL;
        for(size_t J=0;J<xrtValueCount(Items);J++){
            const xvalue* P=xrtValueArrayGet(Items,J);
            if(!strcmp(CliText(P,"id",160),CliText(Runtime,"ref",160))&&CliBool(P,"valid",false)){
                if(Provider){Provider=NULL;break;}
                Provider=P;
            }
        }
        char* Target=Provider?CliInterpreterTarget(Provider,CliText(Runtime,"export",64)):NULL;
        xvalue* Args=xrtValueArray();
        bool Valid=Target&&Args&&CliPythonPrefix(R,Args);
        char Name[128];CliAliasPath(Name,xrtStrView(CliText(R,"command",64)));
        char* Alias=Valid?MdoHomeExternalPath(Name):NULL;
        bool Ok=Valid?(Alias&&CliSet(R,"path",Alias)&&CliSet(R,"provider_target",Target)&&
            CliSet(R,"provider_id",CliText(Provider,"directory_id",96))&&xrtValueObjectSet(R,XRT_STR_LITERAL("prefix"),Args)):
            (CliSet(R,"error","Interpreter export or private package directory is unavailable")&&
             xrtValueObjectSetNew(R,XRT_STR_LITERAL("valid"),xrtValueBool(false))&&
             xrtValueObjectSetNew(R,XRT_STR_LITERAL("present"),xrtValueBool(false)));
        xrtFree(Alias);xrtFree(Target);xrtValueRelease(Args);
        if(!Ok)return false;
    }
    return true;
}
static bool CliOwnedAlias(cstr Path,const xvalue* Row,const void* Image,size_t Size)
{
    if(!Row)return false;
#if defined(__ANDROID__)
    (void)Image;(void)Size;char* Native=MdoAndroidForwarder();cstr Previous=CliText(Row,"launcher_path",4096);
    bool Ok=(Native&&MdoAndroidToolOwnedLink(Path,Native))||(Previous[0]&&MdoAndroidToolOwnedLink(Path,Previous));xrtFree(Native);return Ok;
#elif defined(_WIN32) || defined(_WIN64)
    if(CliFileMatches(Path,Image,Size))return true;
    cstr Expected=CliText(Row,"launcher_sha256",64);if(!MdoCliHashValid(Expected))return false;
    xfile F=MdoHomeOpenRead(Path);uint64 Length=0;bool Ok=F&&xrtFileSize(F,&Length)&&Length<=2097152;uint8 Buffer[32768],Digest[32];xsha256 Sha;xrtSha256Init(&Sha);
    while(Ok){size_t N=0;Ok=xrtRead(F,Buffer,sizeof(Buffer),&N);if(!Ok||!N)break;Ok=xrtSha256Update(&Sha,Buffer,N);}xrtClose(F);
    char Hash[65];if(Ok&&xrtSha256Final(&Sha,Digest)){CliHex(Digest,Hash);return !strcmp(Expected,Hash);}return false;
#else
    (void)Image;(void)Size;char* Script=CliWrapper(Row);bool Ok=Script&&CliFileMatches(Path,Script,strlen(Script));xrtFree(Script);return Ok;
#endif
}
#if defined(__ANDROID__)
/* Older APKs did not retain a launcher receipt. Only reclaim a registered
 * alias whose link names this same package's OS-installed forwarder. A user
 * file, another package, another library or any other link remains untouched. */
static bool CliPreviousAndroidAlias(cstr Path,const xvalue* Previous)
{
    if(!Previous||!CliRelativeValid(CliText(Previous,"target",4096)))return false;
    cstr Leaf=strrchr(Path,'/');char* Parent=xrtPathParent(Path);xroot Root=Parent?MdoHomeOpenStorageDirectory(Parent):NULL;
    char* Target=Root&&Leaf?xrtRootLinkRead(Root,Leaf+1):NULL,*Native=MdoAndroidForwarder();
    if(Root)xrtRootClose(Root);
    xrtFree(Parent);
    bool Ok=Target&&Native&&!strncmp(Target,"/data/app/",10)&&!strncmp(Native,"/data/app/",10)&&
        MdoExtensionRelativePath(Target+1)&&MdoExtensionRelativePath(Native+1);
    cstr Old=Ok?strstr(Target,"/lib/"):NULL,Now=Ok?strstr(Native,"/lib/"):NULL;
    Ok=Old&&Now&&!strcmp(Old,Now);cstr OldName=Old,Name=Now;
    if(Ok){while(OldName>Target&&OldName[-1]!='/')OldName--;while(Name>Native&&Name[-1]!='/')Name--;
        cstr Dash=memchr(Name,'-',(size_t)(Now-Name));size_t Prefix=Dash?(size_t)(Dash-Name)+1:0;
        Ok=Prefix&&(size_t)(Old-OldName)>Prefix&&!strncmp(OldName,Name,Prefix);}
    xrtFree(Target);xrtFree(Native);return Ok;
}
#endif
static bool CliPrepareBindings(xvalue* Map,const xvalue* Previous,const void* Image,size_t Size,bool Restore)
{
    xroot Root=MdoHomeOpenStorageDirectory("data/external-tools/bin");if(!Root)return false;xrtRootClose(Root);
    for(size_t I=0;I<xrtValueCount(Map);I++){
        xstrview Name;xvalue* Row=xrtValueObjectAt(Map,I,&Name);const xvalue* Old=xrtValueObjectGet(Previous,Name);if(!Old)Old=xrtValueObjectGet(xrtValueObjectGet(g_MdoCli.Published,XRT_STR_LITERAL("retired_commands")),Name);char Path[128];CliAliasPath(Path,Name);bool Exists=false;xfileinfo Info;
        if(!MdoHomeExternalStat(Path,&Exists,&Info))return false;
        bool Owned=!Exists||CliOwnedAlias(Path,Old,Image,Size)||CliOwnedAlias(Path,Row,Image,Size);
#if defined(__ANDROID__)
        if(!Owned)Owned=CliPreviousAndroidAlias(Path,Old);
#endif
        if(!Owned){if(Restore)continue;snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Command entry '%.*s' is occupied by an unrecognized file; original file retained",(int)Name.Size,Name.Data);return false;}
#if defined(__ANDROID__)
        char* Native=MdoAndroidForwarder();bool Linked=Native&&MdoAndroidToolLink(Path,Native)&&CliSet(Row,"launcher_path",Native);xrtFree(Native);if(!Linked)return false;
#elif defined(_WIN32) || defined(_WIN64)
        char Hash[65],Master[140];uint8 Digest[32];if(!xrtSha256(Image,Size,Digest))return false;CliHex(Digest,Hash);
        if(!Exists){snprintf(Master,sizeof(Master),"data/external-tools/forwarders/%s.exe",Hash);
            if(!CliFileMatches(Master,Image,Size)&&!MdoHomeAtomicWrite(Master,Image,Size,false))return false;
            Root=MdoHomeOpenStorageDirectory("data/external-tools");if(!Root)return false;bool Linked=xrtRootLinkHard(Root,Master+20,Path+20);xrtRootClose(Root);
            if(!Linked&&!MdoHomeAtomicWrite(Path,Image,Size,false))return false;}
        else if(!CliFileMatches(Path,Image,Size)&&!MdoHomeAtomicWrite(Path,Image,Size,false)){if(xrtValueObjectHas(Row,XRT_STR_LITERAL("script")))return false;/* Retain the known running launcher until its process releases the file. */snprintf(Hash,sizeof(Hash),"%s",CliText(Old,"launcher_sha256",64));}
        if(!CliSet(Row,"launcher_sha256",Hash))return false;
#else
        char* Script=CliWrapper(Row);bool Ok=Script&&((Exists&&CliFileMatches(Path,Script,strlen(Script)))||MdoHomeAtomicWrite(Path,Script,strlen(Script),false));xrtFree(Script);if(!Ok||!MdoHomeSetMode(Path,0755))return false;
#endif
    }return true;
}
static void CliRemoveBindings(const xvalue* Old,const xvalue* Keep,const void* Image,size_t Size)
{
    for(size_t I=0;I<xrtValueCount(Old);I++){xstrview Name;const xvalue* Row=xrtValueObjectAt(Old,I,&Name);if(!MdoCliCommandName(Name.Data)||xrtValueObjectGet(Keep,Name))continue;char Path[128];CliAliasPath(Path,Name);bool Owned=CliOwnedAlias(Path,Row,Image,Size);
#if defined(__ANDROID__)
        if(!Owned)Owned=CliPreviousAndroidAlias(Path,Row);
#endif
        if(Owned)(void)MdoHomeRemove(Path,false);}
}
static xvalue* CliRetiredBindings(const xvalue* Map,const xvalue* Previous)
{
    const xvalue* Retired=xrtValueObjectGet(g_MdoCli.Published,XRT_STR_LITERAL("retired_commands"));xvalue* Next=xrtValueObject();if(!Next)return NULL;
    for(size_t I=0;I<xrtValueCount(Retired);I++){xstrview Name;const xvalue* Row=xrtValueObjectAt(Retired,I,&Name);if(xrtValueObjectGet(Map,Name))continue;char Path[128];CliAliasPath(Path,Name);bool Exists=false;xfileinfo Info;if(!MdoHomeExternalStat(Path,&Exists,&Info)||Exists)xrtValueObjectSet(Next,Name,Row);}
    for(size_t I=0;I<xrtValueCount(Previous);I++){xstrview Name;const xvalue* Row=xrtValueObjectAt(Previous,I,&Name);if(!xrtValueObjectGet(Map,Name))xrtValueObjectSet(Next,Name,Row);}
    if(xrtValueCount(Next)>1024){xrtValueRelease(Next);return NULL;}return Next;
}
static bool CliSave(void)
{
    g_MdoCli.BindingError[0]=0;xvalue* Map=CliCommandMap();if(!Map)return false;
    xvalue* Old=xrtValueObjectGet(g_MdoCli.Published,XRT_STR_LITERAL("commands"));bytes Image=NULL;size_t Size=0;bool Ok=true;
#if defined(_WIN32) || defined(_WIN64)
    if(xrtValueCount(Map)||xrtValueCount(Old)){Image=xrtVfsReadAllLimit(MdoHomeApplicationVfs(),"/app/generated/native/windows/cli-forwarder.exe",2097152,&Size);if(!Image||Size<2||Image[0]!='M'||Image[1]!='Z'){snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Windows command forwarder is missing from the application VFS");Ok=false;}}
#endif
    if(Ok)Ok=CliPrepareBindings(Map,Old,Image,Size,false);
    xvalue* Saved=Ok?xrtValueDeepClone(g_MdoCli.State):NULL;if(!Saved)Ok=false;
    if(Ok){xvalue* Retired=CliRetiredBindings(Map,Old);Ok=Retired&&xrtValueObjectSetNew(Saved,XRT_STR_LITERAL("retired_commands"),Retired);}
    if(Ok){xrtValueObjectSet(Saved,XRT_STR_LITERAL("commands"),Map);xvalue* Items=xrtValueObjectGet(Saved,XRT_STR_LITERAL("items"));
        for(size_t I=0;I<xrtValueCount(Items);I++){xvalue* R=xrtValueArrayGet(Items,I);if(!CliRelativeValid(CliText(R,"relative_path",4096)))xrtValueObjectRemove(R,XRT_STR_LITERAL("relative_path"));xrtValueObjectRemove(R,XRT_STR_LITERAL("path"));}
        size_t Length=0;char* Json=xrtJsonStringify(Saved,false,&Length);xjsonreadconfig Check;xrtJsonReadConfigInit(&Check);Check.MaxInputBytes=1048576;Check.MaxValues=50000;Check.MaxDepth=24;Check.MaxStringBytes=65536;
        xvalue* Verified=Json&&Length<=1048576?xrtJsonRead(xrtStrViewN(Json,Length),&Check):NULL;Ok=Verified!=NULL;xrtFree(Json);xrtValueRelease(Verified);
        if(!Ok)snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Tool registry exceeds command index resource limits");
        if(Ok)Ok=MdoAndroidToolsEnvironment(CliItems())&&MdoDistSave("data/external-tools/state.json",Saved);}
    if(Ok){xrtValueObjectSet(g_MdoCli.State,XRT_STR_LITERAL("commands"),Map);xrtValueObjectSet(g_MdoCli.State,XRT_STR_LITERAL("retired_commands"),xrtValueObjectGet(Saved,XRT_STR_LITERAL("retired_commands")));CliRemoveBindings(xrtValueObjectGet(Saved,XRT_STR_LITERAL("retired_commands")),Map,Image,Size);xrtValueRelease(g_MdoCli.Published);g_MdoCli.Published=Saved;Saved=NULL;}
    else{
#if !defined(_WIN32) && !defined(_WIN64)
        if(!CliPrepareBindings(Old,Map,Image,Size,true))g_MdoCli.Writable=false;
#endif
        CliRemoveBindings(Map,Old,Image,Size);if(!g_MdoCli.BindingError[0])snprintf(g_MdoCli.BindingError,sizeof(g_MdoCli.BindingError),"Cannot publish portable command entries; check file permissions and storage");}
    xrtValueRelease(Saved);xrtValueRelease(Map);xrtFree(Image);return Ok;
}
static bool CliPathInit(void)
{
    g_MdoCli.OriginalPath=xrtEnvGet("PATH");char* Bin=MdoHomeExternalPath("data/external-tools/bin");if(!Bin)return false;
    size_t N=strlen(Bin)+(g_MdoCli.OriginalPath?strlen(g_MdoCli.OriginalPath):0)+2;g_MdoCli.ProcessPath=xrtMalloc(N);
    if(g_MdoCli.ProcessPath)snprintf(g_MdoCli.ProcessPath,N,"%s%c%s",Bin,
#if defined(_WIN32) || defined(_WIN64)
        ';',
#else
        ':',
#endif
        g_MdoCli.OriginalPath?g_MdoCli.OriginalPath:"");xrtFree(Bin);return g_MdoCli.ProcessPath&&xrtEnvSet("PATH",g_MdoCli.ProcessPath);
}
static void CliPathUnit(void)
{
    char* Current=xrtEnvGet("PATH");if(Current&&g_MdoCli.ProcessPath&&!strcmp(Current,g_MdoCli.ProcessPath)){if(g_MdoCli.OriginalPath)xrtEnvSet("PATH",g_MdoCli.OriginalPath);else xrtEnvRemove("PATH");}xrtFree(Current);xrtFree(g_MdoCli.ProcessPath);xrtFree(g_MdoCli.OriginalPath);
}

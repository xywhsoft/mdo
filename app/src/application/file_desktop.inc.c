/* All paths reaching the desktop are absolute, never command strings. */
#if defined(_WIN32) || defined(_WIN64)
#define MDO_FILE_PLATFORM "windows"
/* The embedded TCC host provides kernel32, but not the full shell headers. */
typedef intptr_t (__stdcall* MdoFileWinProc)(void);
__declspec(dllimport) void* __stdcall LoadLibraryExA(const char*,void*,unsigned long);
__declspec(dllimport) MdoFileWinProc __stdcall GetProcAddress(void*,const char*);
__declspec(dllimport) int __stdcall FreeLibrary(void*);
#define MDO_FILE_PROC(Variable,Module,Symbol) do { MdoFileWinProc Proc=GetProcAddress(Module,Symbol); memcpy(&Variable,&Proc,sizeof(Variable)); } while(0)

static bool SdkDesktopFile(cstr Path,cstr Action,bool Parent)
{
    typedef struct {const uint16* File;const uint16* Class;unsigned Flags;} OpenAs;
    void* Shell=LoadLibraryExA("shell32.dll",NULL,0x800);
    void* Ole=LoadLibraryExA("ole32.dll",NULL,0x800);
    uint16* Name=xrtUtf8To16(Path,NULL);
    bool Ok=false;
    if (!Name || !Shell || !Ole) goto done;
    int (__stdcall *Init)(void*,unsigned);
    void (__stdcall *Unit)(void);
    MDO_FILE_PROC(Init,Ole,"CoInitializeEx");
    MDO_FILE_PROC(Unit,Ole,"CoUninitialize");
    if (!Init || !Unit) goto done;
    int Initialized=Init(NULL,2);
    if (Initialized<0 && (unsigned)Initialized!=0x80010106u) goto done;
    if (!strcmp(Action,"reveal") && !Parent) {
        void* (__stdcall *Create)(const uint16*);
        int (__stdcall *Select)(const void*,unsigned,const void*,unsigned);
        void (__stdcall *Release)(void*);
        MDO_FILE_PROC(Create,Shell,"ILCreateFromPathW");
        MDO_FILE_PROC(Select,Shell,"SHOpenFolderAndSelectItems");
        MDO_FILE_PROC(Release,Shell,"ILFree");
        if (Create && Select && Release) {
            void* Item=Create(Name);
            if (Item) { Ok=Select(Item,0,NULL,0)>=0; Release(Item); }
        }
    } else {
        intptr_t (__stdcall *Execute)(void*,const uint16*,const uint16*,const uint16*,const uint16*,int);
        int (__stdcall *Choose)(void*,const OpenAs*);
        MDO_FILE_PROC(Execute,Shell,"ShellExecuteW");
        MDO_FILE_PROC(Choose,Shell,"SHOpenWithDialog");
        static const uint16 Edit[]={'e','d','i','t',0};
        /* A null verb honours the user's default, even if it isn't "open". */
        const uint16* Verb=!strcmp(Action,"edit")?Edit:NULL;
        intptr_t Code=Execute?Execute(NULL,Verb,Name,NULL,NULL,1):0;
        Ok=Code>32;
        if (!Parent && !Ok && Choose && (Code==31 || Code==27)) {
            /* OAIF_EXEC opens this file only. Never substitute "open" for a
             * missing edit verb: that can execute a script instead of editing it. */
            OpenAs Request={Name,NULL,4};
            Ok=Choose(NULL,&Request)==0;
        }
    }
    if (Initialized>=0) Unit();
done:
    xrtFree(Name);
    if (Ole) FreeLibrary(Ole);
    if (Shell) FreeLibrary(Shell);
    return Ok;
}
#undef MDO_FILE_PROC
#elif defined(__ANDROID__)
#define MDO_FILE_PLATFORM "android"
/* A foreground Activity must grant a content URI to the chosen app. */
static bool SdkDesktopFile(cstr Path,cstr Action,bool Parent) { return false; }
#else
#define MDO_FILE_PLATFORM "linux"
#include <dlfcn.h>
static bool SdkDesktopFile(cstr Path,cstr Action,bool Parent)
{
    if (Parent || !strcmp(Action,"open")) return xrtProcessOpen(Path);
    if (!strcmp(Action,"reveal")) {
        char* Directory=xrtPathParent(Path);
        bool Ok=Directory && xrtProcessOpen(Directory);
        xrtFree(Directory);
        return Ok;
    }
    /* Use the desktop's text editor association, not a command parsed from
     * EDITOR and not the viewer for the original MIME type. */
    void* Gio=dlopen("libgio-2.0.so.0",RTLD_NOW);
    if (!Gio) return false;
    typedef struct FileList {void *File,*Next,*Prev;} FileList;
    void* (*DefaultApp)(cstr,int)=dlsym(Gio,"g_app_info_get_default_for_type");
    void* (*NewFile)(cstr)=dlsym(Gio,"g_file_new_for_path");
    int (*Launch)(void*,FileList*,void*,void*)=dlsym(Gio,"g_app_info_launch");
    void (*Unref)(void*)=dlsym(Gio,"g_object_unref");
    bool Ok=false;
    if (DefaultApp && NewFile && Launch && Unref) {
        void* App=DefaultApp("text/plain",0);
        FileList Files={NewFile(Path),NULL,NULL};
        if (App && Files.File) Ok=Launch(App,&Files,NULL,NULL)!=0;
        if (Files.File) Unref(Files.File);
        if (App) Unref(App);
    }
    dlclose(Gio);
    return Ok;
}
#endif

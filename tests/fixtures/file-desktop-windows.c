/* Compile with MinGW. Exercise the real shell object and COM lifetimes while
 * intercepting all three calls that would put windows on the user's desktop. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef const char* cstr;
typedef uint16_t uint16;
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned,unsigned,cstr,int,wchar_t*,int);

static uint16* xrtUtf8To16(cstr path,void* unused) {
    int count=MultiByteToWideChar(65001,0,path,-1,NULL,0);
    wchar_t* result=calloc(count,sizeof(wchar_t));
    assert(count && MultiByteToWideChar(65001,0,path,-1,result,count)==count);
    return (uint16*)result;
}
#define xrtFree free
#pragma push_macro("__declspec")
#undef __declspec
#define __declspec(attribute)
#define GetProcAddress probeProc
#include "../../app/src/application/file_desktop.inc.c"
#undef GetProcAddress
#pragma pop_macro("__declspec")

__declspec(dllimport) MdoFileWinProc __stdcall GetProcAddress(void*,const char*);
static int code=33, opens, edits, choices, reveals;
static const wchar_t* expected;
static intptr_t __stdcall execute(void* window,const uint16* verb,const uint16* file,
                                 const uint16* args,const uint16* cwd,int show) {
    assert(!window && !args && !cwd && show==1 && !wcscmp((const wchar_t*)file,expected));
    if (verb) { assert(!wcscmp((const wchar_t*)verb,L"edit")); ++edits; }
    else ++opens;
    return code;
}
static int __stdcall choose(void* window,const void* input) {
    struct {const wchar_t* file; const wchar_t* type; unsigned flags;} request;
    memcpy(&request,input,sizeof request);
    assert(!window && !wcscmp(request.file,expected) && !request.type && request.flags==4);
    ++choices;
    return 0;
}
static int __stdcall selectFile(const void* item,unsigned count,const void* children,unsigned flags) {
    assert(item && count==0 && !children && !flags);
    ++reveals;
    return 0;
}
MdoFileWinProc __stdcall probeProc(void* module,cstr name) {
    MdoFileWinProc proc=GetProcAddress(module,name);
    assert(proc);
    if (!strcmp(name,"ShellExecuteW")) return (MdoFileWinProc)execute;
    if (!strcmp(name,"SHOpenWithDialog")) return (MdoFileWinProc)choose;
    if (!strcmp(name,"SHOpenFolderAndSelectItems")) return (MdoFileWinProc)selectFile;
    return proc;
}
int main(void) {
    cstr path="C:\\work & space\\中文.cmd";
    expected=L"C:\\work & space\\中文.cmd";
    assert(SdkDesktopFile(path,"open",false));
    assert(SdkDesktopFile(path,"edit",false));
    code=31;
    assert(SdkDesktopFile(path,"edit",false));
    code=5;
    assert(!SdkDesktopFile(path,"edit",false));
    assert(opens==1 && edits==3 && choices==1);
    char* real=_fullpath(NULL,".",0);
    assert(real && SdkDesktopFile(real,"reveal",false) && reveals==1);
    code=33;
    uint16* dir=xrtUtf8To16(real,NULL);
    expected=(const wchar_t*)dir;
    assert(SdkDesktopFile(real,"reveal",true));
    assert(opens==2 && reveals==1);
    free(dir); free(real);
    puts("PASS Windows default verb, edit, no-association chooser, PIDL selection and parent");
    return 0;
}

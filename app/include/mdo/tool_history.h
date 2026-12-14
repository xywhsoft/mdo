#ifndef MDO_TOOL_HISTORY_H
#define MDO_TOOL_HISTORY_H
#include "modules.h"
#include "extension_files.h"
#include "agent_config_format.h"

/* No tool arguments, paths or result text in file names. A result from a
 * different implementation, call or response cannot select this record. */
static inline bool MdoToolHistoryKey(cstr Source,cstr Name,cstr Call,cstr Args,cstr Text,char Key[65])
{
    char Parts[5][65];
    return Source && Name && Call && *Call && Args && Text &&
        MdoExtensionHash(Source,Parts[0]) && MdoExtensionHash(Name,Parts[1]) &&
        MdoExtensionHash(Call,Parts[2]) && MdoExtensionHash(Args,Parts[3]) &&
        MdoExtensionHash(Text,Parts[4]) && MdoExtensionHashBytes(Parts,sizeof(Parts),Key);
}

static inline char* MdoToolHistoryPath(cstr Project,cstr Session,cstr Key)
{
    if(!Project || !*Project || !Session || !*Session || strpbrk(Project,"/\\:") || strpbrk(Session,"/\\:"))return NULL;
    return xrtFormat("sessions/%s/%s/tool-context/%s.json",Project,Session,Key);
}

char* MdoToolHistoryMerge(const mdo_tool_context_policy_v1*,cstr,const xvalue*,cstr,const xvalue*);
#endif

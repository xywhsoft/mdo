#include <stdio.h>
#include <string.h>
#include "mdo/sdk.h"

/* Count Unicode scalar values, rejecting malformed UTF-8 before publishing
 * a successful result to the session plan projection. */
static bool TodoTextValid(const char* Text)
{
    size_t Count = 0u;
    const unsigned char* P = (const unsigned char*)Text;
    if ( P == NULL || *P == 0u ) return false;
    while ( *P != 0u ) {
        unsigned char Lead = *P++;
        uint32_t Code;
        size_t More;
        if ( Lead < 0x80u ) { Code = Lead; More = 0u; }
        else if ( Lead >= 0xc2u && Lead <= 0xdfu ) { Code = Lead & 0x1fu; More = 1u; }
        else if ( Lead >= 0xe0u && Lead <= 0xefu ) { Code = Lead & 0x0fu; More = 2u; }
        else if ( Lead >= 0xf0u && Lead <= 0xf4u ) { Code = Lead & 0x07u; More = 3u; }
        else return false;
        for ( size_t I = 0u; I < More; ++I ) {
            if ( (*P & 0xc0u) != 0x80u ) return false;
            Code = (Code << 6u) | (*P++ & 0x3fu);
        }
        if ( (More == 2u && Code < 0x800u) ||
             (More == 3u && Code < 0x10000u) ||
             (Code >= 0xd800u && Code <= 0xdfffu) || Code > 0x10ffffu ||
             ++Count > 240u ) return false;
    }
    return true;
}

/* The strict JSON parser rejects duplicate keys before it can expose an
 * object. Inspect only known keys for diagnostics, never accept recovered
 * input or copy plan content into a failure message. */
static const char* TodoParseReason(const mdo_values_v1* V, const char* Json, size_t* Index)
{
    size_t Depth=0, Item=0;
    unsigned Seen=0;
    bool Items=false;
    for (const char* P=Json; *P; ++P) {
        if (*P=='{' || *P=='[') {
            if (++Depth==3 && *P=='{') { ++Item; Seen=0; }
        } else if (*P=='}' || *P==']') {
            if (!Depth) break;
            --Depth;
        } else if (*P=='"') {
            const char* Start=P++;
            while (*P && *P!='"') { if (*P=='\\' && P[1]) ++P; ++P; }
            if (!*P) break;
            const char* Next=P+1;
            while (*Next && strchr(" \r\n\t",*Next)) ++Next;
            size_t Length=(size_t)(P-Start)+1u;
            if (*Next!=':' || Length>32u || (Depth!=1 && Depth!=3)) continue;
            char Key[33];
            memcpy(Key,Start,Length); Key[Length]=0;
            xvalue* Parsed=V->Parse(Key);
            const char* Name=Parsed ? V->Text(Parsed) : NULL;
            unsigned Field=!Name ? 0 : !strcmp(Name,"items") ? 1 :
                !strcmp(Name,"text") ? 2 : !strcmp(Name,"done") ? 4 : 0;
            V->Release(Parsed);
            if (Depth==1 && Field==1) {
                if (Items) return "duplicate 'items' field";
                Items=true;
            } else if (Items && Depth==3 && Item && (Field==2 || Field==4)) {
                if (Seen & Field) {
                    *Index=Item;
                    return Field==2 ? "duplicate 'text' field" : "duplicate 'done' field";
                }
                Seen|=Field;
            }
        }
    }
    return "invalid JSON, check syntax and duplicate keys";
}

static const char* TodoArgumentsError(const mdo_values_v1* V, const xvalue* Root, size_t* Index)
{
    const xvalue* Items = V->Get(Root, "items");
    if ( V->Kind(Root) != MDO_VALUE_OBJECT || V->Count(Root) != 1u ||
         V->Kind(Items) != MDO_VALUE_ARRAY ) return "expected only the 'items' array";
    if ( V->Count(Items) > 24u ) return "more than 24 items";
    for ( size_t I = 0u; I < V->Count(Items); ++I ) {
        const xvalue* Item = V->At(Items, I);
        bool Done;
        *Index=I+1u;
        if ( V->Kind(Item) != MDO_VALUE_OBJECT ) return "expected an object";
        if ( !TodoTextValid(V->Text(V->Get(Item, "text"))) ) return "'text' must be a string of 1-240 characters";
        if ( !V->Boolean(V->Get(Item, "done"), &Done) ) return "'done' must be true or false";
        if ( V->Count(Item) != 2u ) return "unexpected field, keep only 'text' and 'done'";
    }
    return NULL;
}

static mdo_result TodoExecute(void* UserData,
    const mdo_tool_context_v1* Context, const char* ArgumentsJson,
    mdo_result_writer_v1* Writer, char* ErrorMessage, size_t ErrorCapacity)
{
    const mdo_values_v1* V;
    xvalue* Root = NULL;
    size_t Size = 0u;
    bool Valid, Written;
    (void)UserData; (void)ErrorMessage; (void)ErrorCapacity;
    if ( Context == NULL || Context->Application == NULL ||
         Context->Application->Api == NULL ||
         (V = Context->Application->Api->Values) == NULL ||
         Writer == NULL || Writer->Write == NULL ||
         Writer->SetSuccess == NULL ) return MDO_RESULT_ERROR;
    if ( ArgumentsJson != NULL )
        while ( Size <= 12288u && ArgumentsJson[Size] != '\0' ) ++Size;
    if ( Size > 0u && Size <= 12288u ) Root = V->Parse(ArgumentsJson);
    size_t Index=0;
    const char* Reason=Root ? TodoArgumentsError(V,Root,&Index) :
        !Size ? "empty arguments" : Size>12288u ? "JSON exceeds 12288 bytes" :
        TodoParseReason(V,ArgumentsJson,&Index);
    Valid = Reason == NULL;
    V->Release(Root);
    if ( Valid ) Written = Writer->Write(Writer->Context, ArgumentsJson, Size);
    else {
        char Correction[512], Where[48]={0};
        if (Index) snprintf(Where,sizeof(Where)," at item %u",(unsigned)Index);
        snprintf(Correction,sizeof(Correction),"Invalid todo arguments%s. %s. "
            "Send {\"items\":[{\"text\":\"Task\",\"done\":false}]} with the complete plan "
            "(at most 24 items, each text 1-240 characters, done a boolean, each key once, no extra fields, "
            "maximum JSON size 12288 bytes). Use {\"items\":[]} to clear it.",Where,Reason);
        Written = Writer->Write(Writer->Context, Correction, strlen(Correction));
    }
    /* Invalid input is a correctable tool failure, never a successful malformed
     * plan that could make session persistence abort the Agent run. */
    return Written && Writer->SetSuccess(Writer->Context, Valid) ?
        MDO_RESULT_OK : MDO_RESULT_LIMIT;
}

static const mdo_tool_v1 TODO_TOOL = {
    MDO_V1_HEADER(mdo_tool_v1),
    .Id = "todo",
    .Name = "todo",
    .Description = "Maintain a concise plan for multi-step work and update progress as tasks finish. Send the complete list on each update; an empty list clears it.",
    .ParametersJson = "{\"type\":\"object\",\"properties\":{\"items\":{\"type\":\"array\",\"maxItems\":24,\"items\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":240},\"done\":{\"type\":\"boolean\"}},\"required\":[\"text\",\"done\"],\"additionalProperties\":false}}},\"required\":[\"items\"],\"additionalProperties\":false}",
    .Effects = MDO_TOOL_EFFECT_READ,
    .Flags = MDO_TOOL_STRICT,
    .SerialGroup = "todo",
    .MaxResultBytes = 12288u,
    .Execute = TodoExecute
};

static mdo_result TodoRegister(const mdo_host_services_v1* Host,
    const mdo_registrar_v1* Registrar, void** ModuleData,
    char* ErrorMessage, size_t ErrorCapacity)
{
    (void)Host; (void)ModuleData;
    if ( Registrar == NULL || Registrar->AddTool == NULL ) return MDO_RESULT_ERROR;
    return Registrar->AddTool(Registrar->Context, &TODO_TOOL, ErrorMessage, ErrorCapacity);
}

static const mdo_module_v1 TODO_MODULE = {
    MDO_V1_HEADER(mdo_module_v1),
    .Id = "todo",
    .Name = "todo",
    .Description = "Maintain the conversation task plan.",
    .Version = "1.0.0",
    .Register = TodoRegister
};

MDO_EXPORT const mdo_module_v1* mdoModuleEntry(void)
{
    return &TODO_MODULE;
}

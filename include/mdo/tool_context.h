#ifndef MDO_PUBLIC_TOOL_CONTEXT_H
#define MDO_PUBLIC_TOOL_CONTEXT_H

#include "module.h"

/* Optional tail interfaces. All pointers are borrowed for the duration of
 * the callback. Writers copy input immediately. No xrt dependency. */
#define MDO_HAS_TOOL_CONTEXT(r) ((r) && (r)->Size >= offsetof(mdo_registrar_v1, AddToolContextPolicy) + sizeof((r)->AddToolContextPolicy) && (r)->AddToolContextPolicy)
#define MDO_TOOL_HISTORY(w) ((w) && (w)->Size >= offsetof(mdo_result_writer_v1, History) + sizeof((w)->History) ? (w)->History : NULL)

typedef enum mdo_context_level {
    MDO_CONTEXT_FULL, MDO_CONTEXT_COMPACT, MDO_CONTEXT_SUMMARY, MDO_CONTEXT_REFERENCE
} mdo_context_level;

typedef enum mdo_context_strategy {
    MDO_CONTEXT_DEFAULT, MDO_CONTEXT_EXCERPT, MDO_CONTEXT_STRUCTURED,
    MDO_CONTEXT_DEDUP, MDO_CONTEXT_LATEST, MDO_CONTEXT_DELTA,
    MDO_CONTEXT_PROGRESS, MDO_CONTEXT_CUSTOM
} mdo_context_strategy;

typedef enum mdo_context_retention {
    MDO_CONTEXT_NORMAL, MDO_CONTEXT_PIN, MDO_CONTEXT_NO_ARTIFACT
} mdo_context_retention;

typedef struct mdo_context_writer_v1 {
    uint32_t Size;
    uint32_t AbiVersion;
    void* Context;
    bool (*SetResourceKey)(void*, const char*);
    bool (*SetRevision)(void*, const char*);
    bool (*SetMetadataJson)(void*, const char*);
    bool (*SetImportance)(void*, unsigned); /* 0..100 */
    bool (*SetRetention)(void*, mdo_context_retention);
    bool (*SetArgumentsJson)(void*, const char*);
    bool (*SetResultText)(void*, const char*);
    bool (*SetSummary)(void*, const char*);
} mdo_context_writer_v1;

typedef struct mdo_context_record_v1 {
    uint32_t Size;
    uint32_t AbiVersion;
    const char* ToolId;
    const char* ToolCallId;
    const char* ArgumentsJson;
    const char* ResultText;
    const char* ResourceKey;
    const char* Revision;
    const char* MetadataJson;
    const char* Summary;
} mdo_context_record_v1;

/* Capture/Render run synchronously after a successful text execution.
 * Compare/Merge receive only frozen metadata, never the old raw arguments
 * or output. Zero means equivalent, positive means related, negative skips.
 * Merge describes the older record relative to the newer one. */
typedef struct mdo_tool_context_policy_v1 {
    uint32_t Size;
    uint32_t AbiVersion;
    const char* ToolId;
    mdo_context_strategy Strategy;
    unsigned KeepRecent;
    unsigned CompactAfterTokens;
    unsigned Importance;
    void* UserData;
    mdo_result (*Capture)(void*, const mdo_context_record_v1*, mdo_context_writer_v1*);
    mdo_result (*Render)(void*, const mdo_context_record_v1*, mdo_context_level, mdo_context_writer_v1*);
    int (*Compare)(void*, const mdo_context_record_v1*, const mdo_context_record_v1*);
    mdo_result (*Merge)(void*, const mdo_context_record_v1*, const mdo_context_record_v1*, mdo_context_writer_v1*);
} mdo_tool_context_policy_v1;
#endif

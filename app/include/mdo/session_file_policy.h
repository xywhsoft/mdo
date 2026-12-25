#ifndef MDO_SESSION_FILE_POLICY_H
#define MDO_SESSION_FILE_POLICY_H

#include <xsbase.h>
#include <string.h>

/* Capture, restore staging and private recovery must agree on these budgets.
 * These refer to uncompressed bytes. The transport has a separate limit. */
#define MDO_SESSION_PORTABLE_FILES 8192u
#define MDO_SESSION_PORTABLE_NODES (MDO_SESSION_PORTABLE_FILES * 2u + 64u)
#define MDO_SESSION_PORTABLE_BYTES (512u * 1024u * 1024u)
#define MDO_SESSION_PORTABLE_HISTORY (320u * 1024u * 1024u)
#define MDO_GOAL_FILE_LIMIT (128u * 1024u)

/* Shared portable backup/private-restore inventory policy. No filesystem or
 * runtime dependency: bootstrap recovery must use the same whitelist before
 * session managers exist. Runtime lock/temp/backup files are never payload. */
static inline bool MdoSessionFileDigits(const char* Text, size_t Size, bool Hex)
{
    size_t i;
    if ( Size == 0u ) return false;
    for ( i = 0u; i < Size; ++i ) {
        char Ch = Text[i];
        if ( !(Ch >= '0' && Ch <= '9') &&
             !(Hex && Ch >= 'a' && Ch <= 'f') ) return false;
    }
    return true;
}

static inline bool MdoSessionFileDecimal(const char* Text, size_t Size)
{
    uint64 Value = 0u;
    size_t i;
    if ( Size > 20u || !MdoSessionFileDigits(Text, Size, false) ) return false;
    for ( i = 0u; i < Size; ++i ) {
        unsigned Digit = (unsigned)(Text[i] - '0');
        if ( Value > (UINT64_MAX - Digit) / 10u ) return false;
        Value = Value * 10u + Digit;
    }
    return Value != 0u;
}

static inline bool MdoSessionFileSuffix(const char* Text, const char* Suffix)
{
    size_t Size = strlen(Text), Tail = strlen(Suffix);
    return Size >= Tail && strcmp(Text + Size - Tail, Suffix) == 0;
}

/* Generated upload leaves retain only a short extension, never a user path. */
static inline bool MdoSessionUploadName(const char* Name)
{
    size_t Size = Name ? strlen(Name) : 0u;
    if (Size < 34u || Size > 49u || Name[32] != '.' ||
        !MdoSessionFileDigits(Name, 32u, true)) return false;
    for (size_t i = 33u; i < Size; ++i)
        if (!((Name[i] >= 'a' && Name[i] <= 'z') ||
              (Name[i] >= '0' && Name[i] <= '9'))) return false;
    return true;
}

/* Whitelist the current logical files; unknown content fails rather than
 * silently creating an allegedly complete bundle. No native path is exported. */
static inline size_t MdoSessionFileLimit(const char* Path, bool Directory)
{
    const char* Name;
    size_t Size, i;
    if ( Directory ) {
        if ( strcmp(Path, "") == 0 || strcmp(Path, "attachments") == 0 ||
             strcmp(Path, "attachments/events") == 0 ||
             strcmp(Path, "attachments/runs") == 0 ||
             strcmp(Path, "queue-receipts") == 0 || strcmp(Path, "queue-withdrawn") == 0 ||
             strcmp(Path, "queue-cancellations") == 0 ||
             strcmp(Path, "artifacts") == 0 || strcmp(Path, "uploads") == 0 )
            return 1u;
        if (!strcmp(Path,"artifacts/process")) return 1u;
        if (!strncmp(Path,"artifacts/process/",18u))
            return strlen(Path)==50u && MdoSessionFileDigits(Path+18u,32u,true) ? 1u : 0u;
        return strncmp(Path, "artifacts/run-", 14u) == 0 && strlen(Path) == 34u &&
            MdoSessionFileDecimal(Path + 14u, 20u) ? 1u : 0u;
    }
    if (!strcmp(Path, "mcp-selection.json")) return 32768u;
    if ( strcmp(Path, "meta.json") == 0 ) return 64u * 1024u;
    if ( strcmp(Path, "turn-recovery.json") == 0 ) return 1023u;
    /* Private rollback must retain the declaration. Portable capture/decoding
     * explicitly rejects it instead of treating these files as a full backup. */
    if ( strcmp(Path, "external-state.json") == 0 ) return 1024u;
    if ( strcmp(Path, "snapshot.json") == 0 || strcmp(Path, "journal.jsonl") == 0 ||
         strcmp(Path, "ui-events.jsonl") == 0 ) return MDO_SESSION_PORTABLE_HISTORY;
    if ( strcmp(Path, "goal.json") == 0 ) return MDO_GOAL_FILE_LIMIT;
    if ( strcmp(Path, "todo.json") == 0 ) return 16u * 1024u;
    if ( strcmp(Path, "draft.json") == 0 || strcmp(Path, "queue.json") == 0 )
        return 256u * 1024u;
    /* Retired sidecar: bounded legacy inventory/import only. Live writers,
     * capture and restored sessions no longer retain message ratings. */
    if ( strcmp(Path, "feedback.json") == 0 ) return 32u * 1024u;
    if ( strcmp(Path, "restore-inputs.json") == 0 ) return 8u * 1024u * 1024u;
    if ( strcmp(Path, "restore-origin.json") == 0 ) return 8u * 1024u * 1024u;
    if ( strncmp(Path, "uploads/", 8u) == 0 )
        return MdoSessionUploadName(Path + 8u) ? 8u * 1024u * 1024u : 0u;
    if ( strncmp(Path, "attachments/", 12u) == 0 ) {
        Name = Path + 12u; Size = strlen(Name);
        if ( Size == 36u && MdoSessionFileDigits(Name, 32u, true) &&
             strcmp(Name + 32u, ".bin") == 0 ) return 8u * 1024u * 1024u;
        if ( Size == 37u && MdoSessionFileDigits(Name, 32u, true) &&
             strcmp(Name + 32u, ".json") == 0 ) return 4096u;
        if ( strncmp(Name, "events/", 7u) != 0 && strncmp(Name, "runs/", 5u) != 0 )
            return 0u;
        Name += strncmp(Name, "events/", 7u) == 0 ? 7u : 5u;
        Size = strlen(Name);
        return Size > 5u && strcmp(Name + Size - 5u, ".json") == 0 &&
            MdoSessionFileDecimal(Name, Size - 5u) ? 320u : 0u;
    }
    if ( strncmp(Path, "queue-receipts/", 15u) == 0 ) {
        Name = Path + 15u;
        return strlen(Name) == 37u && MdoSessionFileDigits(Name, 32u, true) &&
            strcmp(Name + 32u, ".json") == 0 ? 512u : 0u;
    }
    if ( strncmp(Path, "queue-cancellations/", 20u) == 0 ) {
        Name = Path + 20u;
        return strlen(Name) == 37u && MdoSessionFileDigits(Name, 32u, true) &&
            strcmp(Name + 32u, ".json") == 0 ? 160u : 0u;
    }
    if ( strncmp(Path, "queue-withdrawn/", 16u) == 0 ) {
        Name = Path + 16u;
        return strlen(Name) == 37u && MdoSessionFileDigits(Name, 32u, true) &&
            strcmp(Name + 32u, ".json") == 0 ? 1024u : 0u;
    }
    if (!strncmp(Path,"artifacts/process/",18u)) {
        if (strlen(Path)!=61u || Path[50]!='/' || !MdoSessionFileDigits(Path+18u,32u,true) ||
            (strcmp(Path+51u,"stdout.log") && strcmp(Path+51u,"stderr.log"))) return 0u;
        return MDO_SESSION_PORTABLE_BYTES;
    }
    if ( strncmp(Path, "artifacts/run-", 14u) != 0 || strlen(Path) < 60u ||
         Path[34] != '/' || !MdoSessionFileDecimal(Path + 14u, 20u) ) return 0u;
    Name = Path + 35u; Size = strlen(Name);
    if ( Size < 25u || Size > 153u || Name[20] != '-' ||
         !MdoSessionFileDecimal(Name, 20u) ) return 0u;
    /* Same two published formats and strict leaf grammar as the artifact API. */
    if ( Size >= 26u && MdoSessionFileSuffix(Name, ".txt") ) Size -= 4u;
    else if ( MdoSessionFileSuffix(Name, ".md") ) Size -= 3u;
    else return 0u;
    for ( i = 21u; i < Size; ++i ) {
        char Ch = Name[i];
        if ( !((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
               (Ch >= '0' && Ch <= '9') || Ch == '-' || Ch == '_') ) return 0u;
    }
    return (32u * 1024u * 1024u);
}

#endif

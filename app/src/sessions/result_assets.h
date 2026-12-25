#ifndef MDO_SESSION_RESULT_ASSETS_H
#define MDO_SESSION_RESULT_ASSETS_H

#include <xllm-session.h>
#include "../../include/mdo/time.h"
#include "../../include/mdo/session_file_policy.h"
#include "../../include/mdo/session_backup.h"

/* Model text and UI paths never authorize file lookup. These names come
 * from the retained ledger and are resolved under this session only. */
static inline bool MdoResultAssetPath(const xllm_session_asset* Asset,
    char Path[MDO_SESSION_BACKUP_PATH_CAPACITY])
{
    int Length = snprintf(Path, MDO_SESSION_BACKUP_PATH_CAPACITY, "artifacts/%s", Asset->sKey);
    size_t Limit;
    if (Length <= 0 || Length >= MDO_SESSION_BACKUP_PATH_CAPACITY) return false;
    Limit = MdoSessionFileLimit(Path,false);
    return Limit && Asset->uBytes <= Limit;
}

static inline bool MdoResultAssetMatches(const xllm_session_asset* Asset, const char* Data,
    size_t Size, const xcancel* Cancel, uint64 Deadline)
{
    xsha256 Hash;
    uint8 Digest[32];
    char Hex[65];
    if (Asset->uBytes != Size || !Data) return false;
    xrtSha256Init(&Hash);
    for (size_t Offset=0; Offset<Size;) {
        size_t Chunk=Size-Offset;
        if (Chunk>65536u) Chunk=65536u;
        if ((Cancel && xrtCancelRequested(Cancel)) ||
            (Deadline && MdoDeadlineExpired(Deadline)) ||
            !xrtSha256Update(&Hash,Data+Offset,Chunk)) return false;
        Offset+=Chunk;
    }
    if (!xrtSha256Final(&Hash,Digest)) return false;
    for (size_t i=0; i<32u; ++i) snprintf(Hex+2u*i,3u,"%02x",Digest[i]);
    return !strcmp(Hex,Asset->sSha256);
}

#endif

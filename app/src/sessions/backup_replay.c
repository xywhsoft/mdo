#include <xllm-session.h>

#include "backup_internal.h"
#include "result_assets.h"

/* Public inspection and archive admission share the same bounded, detached
 * restore. Only xllm-session parses model entries, journals and checksums. */
xllm_session* MdoBackupRestoreModel(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error)
{
    MdoSessionBackupLimits Budget;
    const MdoBackupOwnedFile *Snapshot, *Journal;
    xllm_session_restore_options Options;
    xllm_error Cause;
    xllm_session* Session;
    size_t i;
    if ( Error != NULL ) xworkErrorInit(Error);
    if ( !MdoBackupLimits(Limits, &Budget, 30000000u, Error) ||
         !MdoBackupCheck(&Budget, Cancel, Error) ) return NULL;
    if ( Backup->Count > Budget.Files || Backup->Bytes > Budget.TotalBytes ) goto limit;
    for ( i = 0u; i < Backup->Count; ++i ) if ( Backup->Files[i].Bytes > Budget.FileBytes ) goto limit;
    Snapshot = MdoBackupFind(Backup, "snapshot.json");
    Journal = MdoBackupFind(Backup, "journal.jsonl");
    if ( Snapshot == NULL || Snapshot->Bytes == 0u ) {
        (void)MdoBackupError(Error, XWORK_ERROR_IO, "model snapshot is missing", NULL);
        return NULL;
    }
    xllmSessionRestoreOptionsInit(&Options);
    Options.iMaxSnapshotBytes = Budget.FileBytes;
    Options.iMaxJournalBytes = Budget.FileBytes;
    Options.iMaxValues = MDO_BACKUP_JSON_VALUES;
    Options.uMaxDepth = 32u;
    Options.uDeadline = Budget.Deadline; Options.pCancel = Cancel;
    Session = xllmSessionRestore(Snapshot->Data, Snapshot->Bytes,
        Journal != NULL ? Journal->Data : NULL, Journal != NULL ? Journal->Bytes : 0u,
        &Options, &Cause);
    if ( Session != NULL && !MdoBackupCheck(&Budget, Cancel, Error) ) {
        xllmSessionDestroy(Session);
        return NULL;
    }
    if ( Session == NULL ) {
        xwork_error_code Code = XWORK_ERROR_IO;
        if ( Cause.eCode == XLLM_ERROR_CANCELLED ) Code = XWORK_ERROR_CANCELLED;
        else if ( Cause.eCode == XLLM_ERROR_TIMEOUT || Cause.eCode == XLLM_ERROR_LIMIT ) Code = XWORK_ERROR_LIMIT;
        else if ( Cause.eCode == XLLM_ERROR_OUT_OF_MEMORY ) Code = XWORK_ERROR_OUT_OF_MEMORY;
        (void)MdoBackupError(Error, Code, "cannot replay model context", Cause.sMessage);
    }
    return Session;
limit:
    (void)MdoBackupError(Error, XWORK_ERROR_LIMIT, "decoded backup exceeds model replay budget", NULL);
    return NULL;
}

bool MdoBackupModelValidate(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error)
{
    xllm_session* Model = MdoBackupRestoreModel(Backup, Limits, Cancel, Error);
    if ( Model == NULL ) return false;
    xllm_session_entry_view View = {0};
    bool* Matched = xrtCalloc(Backup->Count,sizeof(*Matched));
    bool Ok = false;
    View.iSize = sizeof(View);
    if (!Matched) {
        MdoBackupError(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot reserve backup result index",NULL);
        goto done;
    }
    for (size_t i=0; i<xllmSessionEntryCount(Model); ++i) {
        if (!MdoBackupCheck(Limits,Cancel,Error)) goto done;
        if (!xllmSessionEntryAt(Model,i,&View)) goto invalid;
        if (!View.pResultRef) continue;
        for (size_t j=0; j<View.pResultRef->iAssetCount; ++j) {
            const xllm_session_asset* Asset=&View.pResultRef->pAssets[j];
            char Path[MDO_SESSION_BACKUP_PATH_CAPACITY];
            if (!MdoResultAssetPath(Asset,Path)) goto invalid;
            const MdoBackupOwnedFile* File=MdoBackupFind(Backup,Path);
            if (!File || Matched[File-Backup->Files] ||
                !MdoResultAssetMatches(Asset,File->Data,File->Bytes,Cancel,Limits->Deadline)) goto invalid;
            Matched[File-Backup->Files]=true;
        }
    }
    for (size_t i=0; i<Backup->Count; ++i)
        if (!strncmp(Backup->Files[i].Path,"artifacts/process/",18u) && !Matched[i]) goto invalid;
    Ok=true;
    goto done;
invalid:
    if (MdoBackupCheck(Limits,Cancel,Error))
        MdoBackupError(Error,XWORK_ERROR_IO,"missing, damaged or unrelated session result",NULL);
done:
    xrtFree(Matched);
    xllmSessionDestroy(Model);
    return Ok;
}

xllm_session* MdoSessionBackupReplayModel(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error)
{
    if ( Backup == NULL || !Backup->Decoded ) {
        (void)MdoBackupError(Error, XWORK_ERROR_INVALID_ARGUMENT,
            "model replay requires a decoded session backup", NULL);
        return NULL;
    }
    return MdoBackupRestoreModel(Backup, Limits, Cancel, Error);
}

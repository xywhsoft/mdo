#include "time.h"
#ifndef MDO_SESSION_BACKUP_H
#define MDO_SESSION_BACKUP_H

#include "sessions.h"
#include "session_file_policy.h"

#define MDO_SESSION_BACKUP_SCHEMA 2u
#define MDO_SESSION_BACKUP_MAX_FILES MDO_SESSION_PORTABLE_FILES
#define MDO_SESSION_BACKUP_MAX_FILE_BYTES MDO_SESSION_PORTABLE_HISTORY
#define MDO_SESSION_BACKUP_MAX_TOTAL_BYTES MDO_SESSION_PORTABLE_BYTES
#define MDO_SESSION_BACKUP_MAX_DOCUMENT_BYTES (96u * 1024u * 1024u)
#define MDO_SESSION_BACKUP_PATH_CAPACITY 256u

typedef struct MdoSessionBackup MdoSessionBackup;

/* A caller may lower, but never raise, these budgets. Deadline is monotonic;
 * zero selects five seconds for capture and thirty seconds for encoding.
 * A later deadline is clamped to those defaults. Checked between bounded
 * operations; it cannot interrupt a native file read or checkpoint.
 * Initialize with MdoSessionBackupLimitsInit before overriding fields. */
typedef struct MdoSessionBackupLimits {
    uint32 Size;
    size_t Files;
    size_t FileBytes;
    size_t TotalBytes;
    size_t DocumentBytes;
    uint64 Deadline;
} MdoSessionBackupLimits;

typedef struct MdoSessionBackupFile {
    const char* Path;            /* portable, relative to the session directory */
    const void* Data;            /* owned by the immutable backup, binary safe */
    size_t Bytes;
} MdoSessionBackupFile;

/* Facts from an offline-decoded document. ExportSchema == 1 means ONLY meta
 * and a model snapshot; it must never be advertised as a full backup. */
typedef struct MdoSessionBackupPreview {
    uint32 Size;
    uint32 ExportSchema;
    MdoSessionInfo Info;
    int64 CapturedAt;
    size_t Files, Bytes;
    uint64 UiFirstEventId, UiLastEventId, UiRecords;
    /* Old retained sidecars without surviving UI evidence, and sidecars
     * covered by durable history removal markers. Neither is silently
     * repaired; restore must reconcile removed projections in staging. */
    size_t UnverifiedHistoryReferences, RemovedHistoryReferences;
} MdoSessionBackupPreview;

void MdoSessionBackupLimitsInit(MdoSessionBackupLimits* Limits);
/* Copies only through MdoSessionWithCapture. Callers sharing a process with
 * active API storage managers must additionally hold MdoApiSessionCaptureGuard
 * throughout this call (even from a non-HTTP thread). No network/encoding is
 * performed under that boundary. Returned ownership is independent of Home
 * and the session handle. Close/release the handle and API guard before encode.
 * This is a file capture, not authorization to restore or run a session. */
MdoSessionBackup* MdoSessionBackupCapture(MdoSession* Session,
    const MdoSessionBackupLimits* Limits, xwork_error* Error);
MdoSessionBackup* MdoSessionBackupCaptureStored(cstr ProjectId, cstr SessionId,
    struct MdoProjectLease* Owner, const MdoSessionBackupLimits* Limits, xwork_error* Error);
void MdoSessionBackupRelease(MdoSessionBackup* Backup);
size_t MdoSessionBackupFileCount(const MdoSessionBackup* Backup);
bool MdoSessionBackupFileGet(const MdoSessionBackup* Backup, size_t Index,
    MdoSessionBackupFile* File);
/* Checks model snapshot/journal fields and CRC, captured JSON syntax, image
 * pairs and attachment/artifact references,
 * then encodes exact bytes with per-file SHA-256. It does not reload Home or
 * validate every product schema/xllm replay (the offline restore validator is
 * a separate stage). The manifest explicitly declares restore_ready:false.
 * Returns xrtFree-owned JSON; failure always leaves Size zero. */
str MdoSessionBackupEncode(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, size_t* Size, xwork_error* Error);

/* Filesystem-free, owning decode of v2 or legacy v1. Checks the envelope,
 * whitelist, budgets, base64/SHA-256, metadata identity, declared retention and
 * resource references using the same rules as encode. Duplicate JSON keys,
 * duplicate paths and unsupported format fields fail. Input/Cancel are only
 * borrowed synchronously and may be released after return. No Home/catalog,
 * Agent/model/tool or queue operation is performed. Use a bounded worker, not
 * a network callback. Deadline/cancel checks are cooperative between bounded
 * operations; a single JSON token/hash/codec operation cannot be interrupted.
 *
 * Metadata/UI/todo and draft/queue/receipts/image bindings reuse live
 * readers. Image metadata shares the export checker. Retained UI evidence is
 * checked against todo/bindings/queue receipts. Older or explicitly
 * removed references are reported separately. Model snapshot/journal schemas,
 * exact-byte CRC and checkpoint/tail record numbering are checked. Actual
 * model context replay and pending projection repair remain separate stages.
 * Success is NOT complete schema validation, image decoding or xllm/UI replay
 * and does not authorize restoration. Legacy v1 cannot be encoded as v2. */
MdoSessionBackup* MdoSessionBackupDecode(const void* Document, size_t Bytes,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error);
/* Only decoded objects supply preview facts. Initialize Preview.Size. A size
 * mismatch leaves the caller's object untouched; other failures clear fields
 * except Size. All returned metadata is copied. */
bool MdoSessionBackupPreviewGet(const MdoSessionBackup* Backup,
    MdoSessionBackupPreview* Preview);

/* Separate semantic gate for a successfully decoded backup. Replays its model
 * snapshot and optional journal through xllm-session's byte restore core.
 * Returns an independently owned, unbound session; the backup may be released
 * immediately. Destroy the result with xllmSessionDestroy(). No Home/catalog,
 * driver, tool, queue or persistence attachment is accessed. NULL Limits starts
 * a fresh bounded thirty-second operation; it does not reuse decode's deadline.
 * Failure never changes the decoded bytes. Use a bounded worker: cancellation
 * is cooperative between bounded parse/copy/replay operations. Success proves
 * model replay only, not UI consistency, image decoding or full restore readiness. */
xllm_session* MdoSessionBackupReplayModel(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error);

typedef struct MdoSessionBackupModelHistory {
    uint32 Size;
    size_t MatchedUiRecords;
    size_t UnverifiedUiRecords;
    size_t UnprojectedModelMessages;
} MdoSessionBackupModelHistory;

/* Separate filesystem-free relation gate: replays the owned model, then
 * checks retained main-Agent user sequences, assistant turns/text and tool
 * turn/ID/name/arguments against its raw ledger. Tool display output differs
 * from model framing, so only call identity and durable result presence are
 * compared. Legacy/resume starts without sequences, ambiguous old assistant
 * turns, bounded text, old lost multimodal parts and tool completion before
 * result persistence are reported as unverified; absent UI projections are
 * reported separately.
 * No source bytes are repaired. A true result means no proven contradiction,
 * NOT complete restoration eligibility. Initialize History.Size. Size
 * mismatch leaves it untouched; other failures clear it except Size. A fresh
 * bounded operation uses the same cancellation/deadline as model replay. */
bool MdoSessionBackupCheckModelHistory(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel,
    MdoSessionBackupModelHistory* History, xwork_error* Error);

typedef struct MdoSessionBackupImages {
    uint32 Size;
    size_t Attachments, InlineImages, UnverifiedImages;
    size_t RgbaBytes, PeakDecoderMemoryBytes;
} MdoSessionBackupImages;

/* Separate offline pixel gate. Replays an owned, unbound model to inspect ALL
 * retained IMAGE parts, including entries hidden by compaction/pruning. Decodes
 * static PNG/JPEG/WebP attachments and inline image bytes one at a time through
 * the optional native xs image extension. URL-only/empty references are counted
 * as unverified; no remote resource is fetched. Animated PNG/WebP are unsupported.
 * Per image: at most 8 MiB encoded, 16M pixels, 128 MiB decoder heap; aggregate:
 * at most 1024 image operations, 64 MiB encoded and 256 MiB RGBA. Caller's backup
 * file/total/count budgets only lower these limits. A fresh thirty-second bound
 * also covers model replay. Cancellation/deadline cannot preempt CPU-only codec
 * loops; run on a bounded worker. Decoded RGBA is discarded, backup bytes remain
 * unchanged. Success does not authorize full restoration. Initialize Images.Size;
 * mismatch leaves it untouched, other failures clear all facts except Size. */
bool MdoSessionBackupCheckImages(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel,
    MdoSessionBackupImages* Images, xwork_error* Error);

typedef struct MdoSessionBackupStage MdoSessionBackupStage;
typedef struct MdoSessionBackupProjectionRepair {
    uint32 Size;
    size_t RemovedImageBindings;
    bool TodoRebuilt;
    size_t UnverifiedHistoryReferences;
} MdoSessionBackupProjectionRepair;

/* Owns a new decoded v2 backup with reconciled history projections. Removes
 * only event image bindings covered by positive removal ranges.
 * Rebuilds todo from the latest retained successful main-Agent todo event, or
 * resets it when an explicit removal/legacy clear invalidates its source.
 * Unknown pruned-prefix references and legacy run bindings remain reported.
 * Model/UI ledgers, image/artifact bytes, draft/queue/receipts and metadata
 * stay exact. Original ownership/bytes are unchanged and can be released on
 * return. Free the new backup with MdoSessionBackupRelease().
 *
 * Filesystem-free, single thirty-second cooperative budget; a bounded worker
 * is required. Size mismatch leaves Facts untouched; other failure clears it
 * except Size and returns NULL. Success is only projection reconciliation,
 * not model/image validation, identity rebinding or publication permission. */
MdoSessionBackup* MdoSessionBackupReconcileHistory(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel,
    MdoSessionBackupProjectionRepair* Facts, xwork_error* Error);

#define MDO_SESSION_BACKUP_MAX_INPUTS 276u
typedef enum MdoSessionBackupInputDisposition {
    MDO_SESSION_BACKUP_INPUT_ACCEPTED = 1,
    MDO_SESSION_BACKUP_INPUT_QUEUE_REVIEW,
    MDO_SESSION_BACKUP_INPUT_DRAFT_REVIEW
} MdoSessionBackupInputDisposition;

typedef struct MdoSessionBackupInputReview {
    char SourceId[33];
    char ReviewId[33]; /* empty for already accepted input */
    MdoSessionBackupInputDisposition Disposition;
    bool AdmissionUncertain;
} MdoSessionBackupInputReview;

typedef struct MdoSessionBackupInputs {
    uint32 Size;
    size_t Count, AcceptedQueue, AcceptedDraft, DuplicateDraft;
    size_t QueueReview, DraftReview, ClearedDiscardImages;
    size_t ProvenanceEntries;
    bool DirectRunAdmissionUncertain;
    MdoSessionBackupInputReview Items[MDO_SESSION_BACKUP_MAX_INPUTS];
} MdoSessionBackupInputs;

/* Returns an independently owned decoded v2 copy. Keeps durable receipts and
 * UI/model/resource bytes exact. Queue inputs with accepted receipts or a
 * retained queue-bound Agent start do not re-enter the queue. Others receive
 * fresh IDs and staged state. Draft submission intents receive fresh IDs and
 * rejected state (the live UI's explicit review state); matching queue/draft
 * duplicates are represented once. Conflicting same-ID payloads fail.
 * Clears resumed discard work and direct-run admission tracking, preserving
 * composer text/images/profile. No model/tool, queue manager, Home or catalog
 * is accessed. Facts records source/review IDs and uncertain admission; the
 * copy preserves those facts and exact source metadata/intent bytes in
 * restore-inputs.json, with bounded append-only import history. This is
 * descriptive provenance, never execution authorization. This function alone is NOT
 * publication permission or identity rebinding. Free with BackupRelease.
 * Fresh thirty-second cooperative budget. Initialize Facts.Size; wrong size
 * leaves memory untouched, other failure clears facts except Size. */
MdoSessionBackup* MdoSessionBackupReviewInputs(const MdoSessionBackup* Backup,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel,
    MdoSessionBackupInputs* Facts, xwork_error* Error);

typedef struct MdoSessionBackupRestoreTarget {
    uint32 Size;
    const char* ProjectId;
    const char* SessionId;       /* caller-reserved fresh 32-character hex ID */
    const char* WorkspaceRoot;   /* explicit absolute target, never inferred */
    int64 RestoredAt;            /* positive UTC microseconds */
    bool PreserveLifecycle;     /* trusted device transfer retains trash/archive/pin */
    const char* ParentSessionId; /* rebound only within the transferred project */
} MdoSessionBackupRestoreTarget;

typedef struct MdoSessionBackupRestoreInfo {
    uint32 Size;
    MdoSessionInfo Source, Target;
    MdoSessionBackupProjectionRepair Projections;
    MdoSessionBackupInputs Inputs;
    size_t UiRecords, ArtifactReferences, ProvenanceEntries;
} MdoSessionBackupRestoreInfo;

/* Owns a new decoded v2 preparation: reconciles projections, reviews input
 * intents, then rebinds metadata and retained UI to the explicit target.
 * Artifact display paths become validated session-relative manifest paths;
 * IDs, model ledger/resource bytes and other event fields stay unchanged.
 * Exact source/target metadata and old artifact paths are preserved in bounded
 * restore-origin.json history. The new metadata has revision 1, active status,
 * no pin/fork link or stale configuration generation; source profile fields
 * remain descriptive until the live runtime validates them.
 *
 * Filesystem-free, one thirty-second cooperative budget. Target strings are
 * copied synchronously. The caller must validate/reserve the target project,
 * ID and canonical workspace under its real publication transaction; this
 * function cannot check existence or collisions in Home/catalog. No model,
 * tool, live queue or filesystem is opened. Still NOT publication permission.
 * StagePrepare subsequently checks real model/UI replay and image pixels.
 * Initialize Facts.Size; mismatch leaves it untouched, other failures clear
 * it except Size. Source ownership/bytes remain unchanged. */
MdoSessionBackup* MdoSessionBackupPrepareRestore(const MdoSessionBackup* Backup,
    const MdoSessionBackupRestoreTarget* Target, const MdoSessionBackupLimits* Limits,
    const xcancel* Cancel, MdoSessionBackupRestoreInfo* Facts, xwork_error* Error);

typedef struct MdoSessionBackupStageInfo {
    uint32 Size;
    bool Verified;
    char DirectoryName[64]; /* relative to the supplied parent; never a Home path */
    xfileinfo DirectoryIdentity; /* publication identity, supplied only when Verified */
    MdoSessionBackupPreview Source;
    MdoSessionBackupModelHistory ModelHistory;
    MdoSessionBackupImages Images;
} MdoSessionBackupStageInfo;

/* Materializes a decoded v2 backup into a new exclusive private directory
 * below an existing anchor. Clones Parent; its caller may close Parent on
 * return. Reopens every file, checks exact bytes/identity and inventory, then
 * runs the real model/UI relation and pixel gates with one thirty-second
 * cooperative budget. All retained bytes/facts are independently owned.
 * Run on a bounded worker, never a network callback. One caller at a time.
 *
 * Parent must be an application-owned private staging area on the eventual
 * target filesystem, outside the live session catalog. No Home, catalog,
 * executable profile, driver or queue manager is accessed. All supplied bytes
 * are retained exactly, including any offline target preparation. Source.Info
 * identifies these supplied bytes; original identity is separate provenance.
 * Unprepared bytes still require rebinding and input review. This stage alone
 * is NOT publication permission or a complete restoration transaction.
 *
 * Output must point to NULL. Failure cleans only tracked, identity-matching
 * owned paths. If cleanup cannot finish, Output retains the stage for explicit
 * retry/diagnosis; never lose that handle. Preflight failure leaves it NULL. */
bool MdoSessionBackupStagePrepare(const MdoSessionBackup* Backup, xroot Parent,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel,
    MdoSessionBackupStage** Output, xwork_error* Error);
bool MdoSessionBackupStageInfoGet(const MdoSessionBackupStage* Stage,
    MdoSessionBackupStageInfo* Info);
/* Reopens and verifies the current staged bytes/inventory again. A failed
 * check revokes Verified and clears semantic facts. Never repairs source data. */
bool MdoSessionBackupStageCheck(MdoSessionBackupStage* Stage,
    const MdoSessionBackupLimits* Limits, const xcancel* Cancel, xwork_error* Error);
/* Cancelling the operation never cancels cleanup. Removes only known owned
 * files and empty directories, with identity checks and no recursive delete.
 * Retains *Stage on an obstruction; caller can remove its own obstruction and
 * retry. Successful discard closes anchors/frees bytes and sets *Stage=NULL. */
bool MdoSessionBackupStageDiscard(MdoSessionBackupStage** Stage, xwork_error* Error);
/* Closes all Stage anchors and releases owned memory without deleting files.
 * Consumes *Stage even on a native close error. Use only when a durable private
 * storage transaction already owns recovery/cleanup of its payload (for
 * example HomeSessionRestore); always end that transaction after this call.
 * Standalone staging must use Discard, otherwise it leaves orphaned files.
 * A saved verified StageInfo carries the exact directory identity required
 * by Home's no-replace publication boundary. This is never authorization. */
bool MdoSessionBackupStageRelease(MdoSessionBackupStage** Stage, xwork_error* Error);

#endif

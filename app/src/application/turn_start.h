#ifndef MDO_APPLICATION_TURN_START_H
#define MDO_APPLICATION_TURN_START_H

#include "operation.h"
#include "../sessions/sidecars/profile.h"

/* Input is borrowed until return. The caller holds writer admission and
 * a shared project lease. The queue mutex must be released before entry. */
typedef struct MdoAcceptedTurn {
    cstr ProjectId;
    cstr SessionId;
    cstr Prompt;
    uint32 Origin;
    uint32 TimeoutMilliseconds;
    char QueueItemId[33];
    char AttachmentIds[4][33];
    size_t AttachmentCount;
} MdoAcceptedTurn;

bool MdoStartAcceptedTurn(const MdoAcceptedTurn* Turn, MdoRunInfo* Info,
    MdoOperationFailure* Failure);

/* Queue storage and image lifetime ports. These are host operations and
 * do not require request headers, a page, or a response sink. */
bool MdoApiQueueRunRecordReserved(const char* ProjectId,
    const char* SessionId, const char* Id, const char* RunId, xwork_error* Error);
typedef enum MdoApiQueueRunStatus {
    MDO_API_QUEUE_RUN_READY,
    MDO_API_QUEUE_RUN_CONFLICT,
    MDO_API_QUEUE_RUN_ACCEPTED,
    MDO_API_QUEUE_RUN_STARTING,
    MDO_API_QUEUE_RUN_UNAVAILABLE
} MdoApiQueueRunStatus;
MdoApiQueueRunStatus MdoApiQueueRunPrepare(const char* ProjectId,
    const char* SessionId, const char* Id, xstrview Prompt,
    const char Attachments[4][33], size_t AttachmentCount,
    MdoComposerProfile* Profile);
MdoApiQueueRunStatus MdoApiQueueRunClaim(const char* ProjectId,
    const char* SessionId, const char* Id, xstrview Prompt,
    const char Attachments[4][33], size_t AttachmentCount,
    const MdoComposerProfile* ExpectedProfile);
bool MdoApiQueueRunReleaseClaim(const char* ProjectId,
    const char* SessionId, const char* Id);
bool MdoApiQueueRunRecordPrepared(const char* ProjectId,
    const char* SessionId, const char* Id, const char* RunId,
    uint64 AgentRunId);
bool MdoApiQueueRunBind(const char* ProjectId, const char* SessionId,
    const char* Id, xstrview Prompt, const char Attachments[4][33],
    size_t AttachmentCount, const char* RunId);
bool MdoApiAttachmentLock(void);
void MdoApiAttachmentUnlock(void);

#endif

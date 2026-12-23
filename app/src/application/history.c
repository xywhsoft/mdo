#include <string.h>
#include "history.h"

static MdoSession* MdoHistorySession(cstr Project, cstr Session, MdoOperationFailure* Failure)
{
    xwork_error Error = {0};
    MdoSession* Loaded = MdoSessionLoad(Project, Session, &Error);
    if (!Loaded) MdoOperationFail(Failure, 404u, "session_not_found", "The requested session does not exist");
    return Loaded;
}

MdoSessionEventSnapshot* MdoReadMessages(cstr Project, cstr Session, const MdoHistoryWindow* Window,
    MdoConversationPageInfo* Page, MdoOperationFailure* Failure)
{
    if (!Window->Limit || Window->Limit > 4u || (Window->Before && Window->After) ||
        (Window->HasScanBefore && (Window->After || !Window->Epoch || !Window->Epoch[0]))) {
        MdoOperationFail(Failure, 400u, "invalid_query", "Invalid conversation page");
        return NULL;
    }
    MdoSession* Loaded = MdoHistorySession(Project, Session, Failure);
    if (!Loaded) return NULL;
    xwork_error Error = {0};
    MdoSessionEventSnapshot* Snapshot = (Window->WholeTurns ? MdoSessionConversationTurnPageAt :
        MdoSessionConversationReplyPageAt)(Project, Session,
        Window->Before, Window->After, Window->Epoch ? Window->Epoch : "", Window->Limit,
        Window->HasScanBefore, Window->ScanBefore, Page, &Error);
    MdoSessionRelease(Loaded);
    if (!Snapshot) MdoOperationFail(Failure, Error.eCode == XWORK_ERROR_CONTEXT ? 409u : 503u,
        "conversation_changed", "Conversation changed while reading; retry the snapshot");
    return Snapshot;
}

MdoSessionEventSnapshot* MdoReadEvents(cstr Project, cstr Session, const MdoHistoryWindow* Window,
    MdoOperationFailure* Failure)
{
    if (!Window->Limit || Window->Limit > 32u || Window->Before || Window->HasScanBefore) {
        MdoOperationFail(Failure, 400u, "invalid_query", "Only bounded event queries are accepted");
        return NULL;
    }
    MdoSession* Loaded = MdoHistorySession(Project, Session, Failure);
    if (!Loaded) return NULL;
    MdoSessionRelease(Loaded);
    xwork_error Error = {0};
    MdoSessionEventSnapshot* Snapshot = MdoSessionEventReplay(Project, Session,
        Window->After, Window->Limit, &Error);
    if (!Snapshot) MdoOperationFail(Failure, 404u, "session_events_unavailable",
        "The session event stream does not exist or cannot be read");
    else if (Window->Epoch && Window->Epoch[0] &&
        strcmp(Window->Epoch, MdoSessionEventSnapshotEpoch(Snapshot))) {
        MdoSessionEventSnapshotRelease(Snapshot);
        MdoOperationFail(Failure, 409u, "conversation_changed", "Conversation history changed");
        return NULL;
    }
    return Snapshot;
}

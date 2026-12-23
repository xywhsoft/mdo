#ifndef MDO_APPLICATION_HISTORY_H
#define MDO_APPLICATION_HISTORY_H

#include "operation.h"

typedef struct MdoHistoryWindow {
    uint64 Before;
    uint64 After;
    cstr Epoch;
    size_t Limit;
    bool HasScanBefore;
    uint64 ScanBefore;
    bool WholeTurns;
} MdoHistoryWindow;

/* The caller holds a shared project lease, enforces visibility and projects
 * only fields visible to its principal. Release the owned page after use. */
MdoSessionEventSnapshot* MdoReadMessages(cstr Project, cstr Session, const MdoHistoryWindow* Window,
    MdoConversationPageInfo* Page, MdoOperationFailure* Failure);
MdoSessionEventSnapshot* MdoReadEvents(cstr Project, cstr Session, const MdoHistoryWindow* Window,
    MdoOperationFailure* Failure);

#endif

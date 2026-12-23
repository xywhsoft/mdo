#ifndef MDO_APPLICATION_RUN_CONTROL_H
#define MDO_APPLICATION_RUN_CONTROL_H

#include "operation.h"

/* The final text is borrowed from Owner. Release on every successful read. */
typedef struct MdoRunObservation {
    MdoRunSnapshot* Owner;
    MdoRunInfo Info;
    cstr FinalText;
    size_t FinalTextSize;
} MdoRunObservation;

bool MdoReadRun(cstr RunId, MdoRunObservation* Observation, MdoOperationFailure* Failure);
void MdoRunObservationRelease(MdoRunObservation* Observation);
/* Caller holds writer admission. Never substitutes the active run of a session. */
bool MdoCancelRun(cstr RunId, MdoRunInfo* Info, MdoOperationFailure* Failure);

#endif

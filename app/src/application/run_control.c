#include <string.h>
#include "run_control.h"
#include "../../include/mdo/goals.h"

static bool MdoRunControlMissing(MdoOperationFailure* Failure)
{
    return MdoOperationFail(Failure, 404u, "run_not_found",
        "The requested interactive run does not exist");
}

void MdoRunObservationRelease(MdoRunObservation* Observation)
{
    MdoRunSnapshotRelease(Observation->Owner);
    memset(Observation, 0, sizeof(*Observation));
}

bool MdoReadRun(cstr RunId, MdoRunObservation* Observation, MdoOperationFailure* Failure)
{
    xwork_error Error = {0};
    memset(Observation, 0, sizeof(*Observation));
    Observation->Info.Size = sizeof(Observation->Info);
    if (!MdoRunManagerPump(NULL, &Error) ||
        !(Observation->Owner = MdoRunSnapshotCreate(&Error)))
        return MdoOperationFail(Failure, 503u, "run_service_unavailable",
            "The interactive run service is unavailable");
    if (!MdoRunSnapshotFind(Observation->Owner, RunId, &Observation->Info)) {
        MdoRunObservationRelease(Observation);
        return MdoRunControlMissing(Failure);
    }
    if (!MdoRunSnapshotResult(Observation->Owner, RunId,
        &Observation->FinalText, &Observation->FinalTextSize)) {
        MdoRunObservationRelease(Observation);
        return MdoOperationFail(Failure, 500u, "run_result_unavailable",
            "The interactive run result could not be created");
    }
    return true;
}

bool MdoCancelRun(cstr RunId, MdoRunInfo* Info, MdoOperationFailure* Failure)
{
    xwork_error Error = {0};
    memset(Info, 0, sizeof(*Info));
    Info->Size = sizeof(*Info);
    if (!MdoRunGetInfo(RunId, Info)) return MdoRunControlMissing(Failure);
    if (!Info->Terminal && !Info->CancelRequested && !Info->Finishing) {
        if (!MdoGoalPauseForStop(Info->ProjectId, Info->SessionId, RunId))
            xrtClearError(); /* Goal persistence must not block cancellation. */
        Failure->MayHaveExecuted = true;
    }
    return MdoRunStop(RunId, Info, &Error) || MdoRunControlMissing(Failure);
}

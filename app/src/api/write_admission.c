#include "write_admission.h"

bool MdoApiWriteRetainBackground(void)
{
    return MdoWriteAcquire(false, NULL) == MDO_WRITE_OK;
}

void MdoApiWriteReleaseBackground(void)
{
    MdoWriteRelease(false);
}

static void MdoWriteReadProof(const MdoApiContext* Context, MdoWriteProof* Proof)
{
    const xhttpfield* Field = NULL;
    xhttpnext Next = xrtHttpFieldGetUnique(Context->Request->head->Fields,
        Context->Request->head->FieldCount, XRT_STR_LITERAL("X-Mdo-Write-Token"), &Field);
    if (Next == XHTTP_NEXT_END) Proof->Status = MDO_WRITE_REQUIRED;
    else if (Next != XHTTP_NEXT_ITEM || !Field) Proof->Status = MDO_WRITE_INVALID;
    else {
        Proof->Token = Field->Value;
        Proof->Status = MDO_WRITE_OK;
    }
}

static bool MdoWriteReject(MdoApiContext* Context, MdoWriteStatus Result)
{
    MdoOperationFailure Failure = {0};
    MdoWriteFailure(Result, &Failure);
    (void)MdoApiReplyError(Context, Failure.Status, Failure.Code, Failure.Message, NULL);
    return false;
}

bool MdoApiWriteEnter(MdoApiContext* Context, bool Exclusive, bool Stop)
{
    MdoWriteProof Proof = {0};
    bool Check = !Exclusive && !Stop;
    if (Check) MdoWriteReadProof(Context, &Proof);
    MdoWriteStatus Result = MdoWriteAcquire(Exclusive, Check ? &Proof : NULL);
    if (Result != MDO_WRITE_OK) return MdoWriteReject(Context, Result);
    Context->WriteExclusive = Exclusive;
    Context->WriteShared = !Exclusive;
    return true;
}

void MdoApiWriteLeave(MdoApiContext* Context)
{
    if (!Context->WriteShared && !Context->WriteExclusive) return;
    MdoWriteRelease(Context->WriteExclusive);
    Context->WriteExclusive = false;
    Context->WriteShared = false;
}

bool MdoApiWriteInvalidate(MdoApiContext* Context)
{
    if (!Context->WriteExclusive) return MdoWriteReject(Context, MDO_WRITE_UNAVAILABLE);
    MdoWriteProof Proof = {0};
    MdoWriteReadProof(Context, &Proof);
    MdoWriteStatus Result = MdoWriteAdvance(&Proof);
    return Result == MDO_WRITE_OK || MdoWriteReject(Context, Result);
}

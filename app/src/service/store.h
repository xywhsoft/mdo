#ifndef MDO_SERVICE_STORE_H
#define MDO_SERVICE_STORE_H

#include "../application/internal.h"
#include "../application/operation.h"
#include "../../include/mdo/home.h"
#include "../../include/mdo/time.h"

/* Only used for read-only binding lookups under the application's stripe. */
typedef struct MdoBindingCache {
    xallocationbudget* Budget;
    char Path[144];
    char* Raw;
    size_t Length;
    xvalue* Parsed;
} MdoBindingCache;

void MdoBindingCacheClear(MdoBindingCache* Cache);
/* The caller supplies a host-owned relative path, never a user path. */
bool MdoServiceRead(cstr Path, size_t Limit, xvalue** Document);
bool MdoServiceReadSized(cstr Path, size_t Limit, xvalue** Document, size_t* Size, MdoBindingCache* Cache);
bool MdoServiceWrite(cstr Path, size_t Limit, const xvalue* Document);
bool MdoServiceRandom(char* Out, size_t Bytes);
bool MdoServiceDigest(const void* Bytes, size_t Size, char Out[65]);
bool MdoServiceHexId(cstr Text, size_t Length);
bool MdoServiceText(cstr Text, size_t MaxBytes);
bool MdoServiceFields(const xvalue* Doc, cstr Allowed);
bool MdoServiceBool(const xvalue* Doc, cstr Field);
uint64 MdoServiceNumber(const xvalue* Doc, cstr Field);
bool MdoServicePutBool(xvalue* Doc, cstr Field, bool Value);
bool MdoServiceInvalid(MdoOperationFailure* Failure, cstr Message);
bool MdoServiceUnavailable(MdoOperationFailure* Failure);

#endif

#ifndef MDO_APPLICATION_IMAGE_H
#define MDO_APPLICATION_IMAGE_H

#include "operation.h"
#include "../../include/mdo/sessions.h"

typedef struct MdoStoredImage {
    char Id[33]; /* optional fixed identity on entry */
    cstr Mime;
    bool Replay;
} MdoStoredImage;

/* Caller owns the validated active session and its project lease. Bytes are
 * borrowed. The same fixed ID never replaces a different or partial upload. */
bool MdoStoreImage(cstr Project, cstr Session, cstr FileName, xstrview Type,
    cstr Data, size_t Size, MdoStoredImage* Image, MdoOperationFailure* Failure);
bool MdoImageModelSupported(cstr ModelId);
bool MdoAttachmentIdsRead(const xvalue* Array, char Ids[4][33], size_t* Count);

#endif

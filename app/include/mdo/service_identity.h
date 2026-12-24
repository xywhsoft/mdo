#ifndef MDO_SERVICE_IDENTITY_H
#define MDO_SERVICE_IDENTITY_H

#include <string.h>

/* Reserved namespace, not proof of ownership. It only removes privileges:
 * a missing private ledger cannot promote a restored session to local trust. */
#define MDO_SERVICE_SESSION_PREFIX "5e7a1ce0"
static inline bool MdoServiceReservedSession(const char* Id)
{
    return Id && strlen(Id) == 32u &&
        !memcmp(Id, MDO_SERVICE_SESSION_PREFIX, sizeof(MDO_SERVICE_SESSION_PREFIX)-1u);
}

#define MDO_SERVICE_RUN_PREFIX "5e7a1ce1"
static inline bool MdoServiceReservedRun(const char* Id)
{
    return Id && strlen(Id) == 32u &&
        !memcmp(Id, MDO_SERVICE_RUN_PREFIX, sizeof(MDO_SERVICE_RUN_PREFIX)-1u);
}

/* Only the pre-send model guard can wait for storage. All other callers
 * deny immediately if the grant cannot be confirmed. */
bool MdoServiceWorkActive(const char* Id, bool* Storage);
bool MdoServiceExecutionActive(const char* Id, const char* Project, const char* Session, const char* Agent);
#endif

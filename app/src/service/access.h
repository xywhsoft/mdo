#ifndef MDO_SERVICE_ACCESS_H
#define MDO_SERVICE_ACCESS_H

#include "store.h"

#define MDO_SERVICE_READ    1u
#define MDO_SERVICE_SUBMIT  2u
#define MDO_SERVICE_ANSWER  4u
#define MDO_SERVICE_CANCEL  8u
#define MDO_SERVICE_FILES   16u
#define MDO_SERVICE_EXECUTE 32u
#define MDO_SERVICE_SCOPES  63u
#define MDO_SERVICE_AGENT_LIMIT 16u

typedef struct MdoServicePrincipal {
    char Application[33];
    char Key[33], Webhook[33];
    uint64 Owner;
    uint64 Policy, Dispatch;
    uint32 Scopes;
    char Project[MDO_PROJECT_ID_CAPACITY];
    uint64 ProjectCreated;
    char Model[MDO_SESSION_IDENTITY_CAPACITY];
    char Agent[MDO_SESSION_IDENTITY_CAPACITY];
    uint32 AgentCount;
    char Agents[MDO_SERVICE_AGENT_LIMIT][MDO_SESSION_IDENTITY_CAPACITY];
    uint32 ActiveLimit, QueueLimit, Rate;
} MdoServicePrincipal;

bool MdoServiceAgentAllowed(const MdoServicePrincipal* P, cstr Id);
bool MdoServiceAgentAvailable(cstr Id);
bool MdoServiceHookRegister(const xvalue* Job, MdoOperationFailure* F);
void MdoServiceHookStop(void);
bool MdoServiceAccessInit(xnetengine* Engine);
void MdoServiceAccessUnit(void);
bool MdoServiceLocalJobs(cstr App, uint64 Revision, cstr Only, cstr Action, xvalue* Rows,
    uint64* Changed, MdoOperationFailure* F);
bool MdoServiceLocalApp(cstr App, uint64 Revision, MdoServicePrincipal* P, MdoOperationFailure* F);
bool MdoServiceConsent(const xvalue* Input, xvalue** Result, MdoOperationFailure* F);
bool MdoServiceAdmin(const xvalue* Input, xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceAuthenticate(xstrview Authorization, MdoServicePrincipal* Principal,
    MdoOperationFailure* Failure);
bool MdoServiceGrant(cstr Application, cstr Key, uint64 Policy, bool Starting, MdoServicePrincipal* P);
void MdoServiceRecheckRuns(cstr App);
bool MdoServiceReauthorize(cstr Application, cstr Key, uint64 Policy, MdoServicePrincipal* P);
bool MdoServiceDispatchOpen(const xvalue* Job);
bool MdoServiceAllowed(const MdoServicePrincipal* Principal, uint32 Scope);
bool MdoServiceSkipGitBaseline(const MdoServicePrincipal* P);

bool MdoServiceIdentity(const MdoServicePrincipal* P, xvalue** Result, MdoOperationFailure* Failure);
bool MdoServiceProject(const MdoServicePrincipal* P, MdoOperationFailure* Failure);

#endif

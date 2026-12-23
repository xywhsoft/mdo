/* Included by the session lock owner. No route or browser context. */
#include "session_create.h"

static bool MdoSessionModelSame(cstr A, cstr B)
{
    MdoModelCatalog* Catalog;
    MdoModelInfo First = {0}, Second = {0};
    bool Same;
    if ( strcmp(A, B) == 0 ) return true;
    Catalog = MdoModelCatalogSnapshot();
    First.Size = sizeof(First); Second.Size = sizeof(Second);
    Same = MdoModelCatalogModelFind(Catalog, A, &First) &&
        MdoModelCatalogModelFind(Catalog, B, &Second) && strcmp(First.Id, Second.Id) == 0;
    MdoModelCatalogRelease(Catalog);
    return Same;
}

static bool MdoSessionReplayMatches(const MdoSessionInfo* Info,
    const MdoSessionCreateOptions* Options)
{
    char* Workspace = (Options->Agent.WorkspaceRoot == NULL ||
        Options->Agent.WorkspaceRoot[0] == '\0') &&
        strcmp(Options->ProjectId, "default") == 0 ?
        MdoHomeDefaultWorkspacePath(false) :
        MdoPathResolve(Options->Agent.WorkspaceRoot != NULL &&
            Options->Agent.WorkspaceRoot[0] != '\0' ?
            Options->Agent.WorkspaceRoot : ".");
    bool Matches = Workspace != NULL &&
        strcmp(Info->ProjectId, Options->ProjectId) == 0 &&
        strcmp(Info->Id, Options->RequestedId) == 0 &&
        strcmp(Info->Title, Options->Title != NULL ? Options->Title :
            "New session") == 0 &&
        strcmp(Info->WorkspaceRoot, Workspace) == 0 &&
        (Options->Agent.AgentId == NULL ||
         strcmp(Info->AgentId, Options->Agent.AgentId) == 0) &&
        (Options->Agent.ModelId == NULL ||
         MdoSessionModelSame(Info->ModelId, Options->Agent.ModelId)) &&
        (Options->Agent.ReasoningEffort == NULL ||
         strcmp(Info->ReasoningEffort,
            Options->Agent.ReasoningEffort) == 0) &&
        (Options->Agent.PermissionProfile == NULL ||
         strcmp(Info->PermissionProfile,
            Options->Agent.PermissionProfile) == 0) &&
        (Options->Agent.Protocol == 0 ||
         Info->Protocol == Options->Agent.Protocol) &&
        (Options->Agent.MaxOutputTokens == 0u ||
         Info->MaxOutputTokens == Options->Agent.MaxOutputTokens);
    xrtFree(Workspace);
    return Matches;
}

static bool MdoSessionCreationFailure(const xwork_error* Error, MdoOperationFailure* Failure)
{
    if (MdoOperationAgentError(Error, Failure)) return false;
    switch (Error->eCode) {
    case XWORK_ERROR_IO:
        Failure->MayHaveExecuted = true;
        return MdoOperationFail(Failure, 500u, "session_persistence_failed",
            "The session could not be persisted");
    case XWORK_ERROR_MODEL:
        return MdoOperationProfileError(&Error->tModelError, "session_service_unavailable", Failure);
    case XWORK_ERROR_OUT_OF_MEMORY:
    case XWORK_ERROR_CONTEXT:
        return MdoOperationFail(Failure, 503u, "session_service_unavailable",
            "The session service is not ready for this request");
    case XWORK_ERROR_INVALID_ARGUMENT:
    case XWORK_ERROR_POLICY:
    case XWORK_ERROR_LIMIT:
        return MdoOperationFail(Failure, 422u, "session_profile_invalid",
            "The requested session profile is invalid");
    default:
        return MdoOperationFail(Failure, 500u, "session_create_failed", "The session could not be created");
    }
}

static bool MdoCreateOrMatchSession(const MdoSessionCreateOptions* Options,
    MdoSessionInfo* Info, bool* Replayed, MdoOperationFailure* Failure)
{
    bool Exists = false;
    xwork_error Error = {0};
    if (Options->RequestedId) {
        char Directory[MDO_SESSION_PATH_CAPACITY];
        int Written = snprintf(Directory, sizeof(Directory), "sessions/%s/%s",
            Options->ProjectId, Options->RequestedId);
        if (Written <= 0 || (size_t)Written >= sizeof(Directory) ||
            !MdoHomeExternalStat(Directory, &Exists, NULL))
            return MdoOperationFail(Failure, 503u, "session_service_unavailable",
                "The requested session could not be inspected");
    }
    MdoSession* Session = Exists ? MdoSessionLoad(Options->ProjectId, Options->RequestedId, &Error) :
        MdoSessionCreate(Options, &Error);
    if (!Session) {
        if (Exists) return MdoOperationFail(Failure, 409u, "session_create_incomplete",
            "The requested session directory needs inspection");
        return MdoSessionCreationFailure(&Error, Failure);
    }
    Failure->MayHaveExecuted = !Exists;
    memset(Info, 0, sizeof(*Info));
    Info->Size = sizeof(*Info);
    bool Loaded = MdoSessionGetInfo(Session, Info);
    MdoSessionRelease(Session);
    if (Exists && (!Loaded || !MdoSessionReplayMatches(Info, Options)))
        return MdoOperationFail(Failure, 409u, "session_create_conflict",
            "The requested session ID belongs to another profile");
    if (!Loaded) return MdoOperationFail(Failure, 500u, "session_result_unavailable",
        "The session was created but its metadata is unavailable");
    *Replayed = Exists;
    return true;
}

bool MdoResolveSession(const MdoSessionCreateOptions* Requested, MdoSessionInfo* Info,
    bool* Replayed, MdoOperationFailure* Failure)
{
    *Replayed = false;
    memset(Failure, 0, sizeof(*Failure));
    MdoSessionCreateOptions Options = *Requested;
    MdoProjectInfo Project = {.Size = sizeof(Project)};
    xwork_error Error = {0};
    bool Found = false;
    if (Options.RequestedId && !MdoApiClientSessionIdValid(Options.RequestedId))
        return MdoOperationFail(Failure, 422u, "session_create_invalid", "The session create document is invalid");
    if (!MdoProjectGet(Options.ProjectId, &Project, &Found, &Error)) {
        if (Error.eCode == XWORK_ERROR_INVALID_ARGUMENT)
            return MdoOperationFail(Failure, 422u, "session_create_invalid", "The session create document is invalid");
        return MdoOperationFail(Failure, 503u, "project_unavailable", "The project definition is invalid or unavailable");
    }
    char* Resolved = NULL;
    if (Found && !Options.Agent.WorkspaceRoot) {
        if (xrtPathIsAbs(Project.WorkspaceRoot)) Options.Agent.WorkspaceRoot = Project.WorkspaceRoot;
        else {
            Resolved = MdoPathResolve(Project.WorkspaceRoot);
            if (!Resolved) return MdoOperationFail(Failure, 500u, "project_unavailable",
                "The project workspace could not be resolved");
            Options.Agent.WorkspaceRoot = Resolved;
        }
    }
    if (Found && !Options.Agent.ModelId && Project.DefaultModelId[0])
        Options.Agent.ModelId = Project.DefaultModelId;
    if (Options.RequestedId && (!g_MdoApiSessionCreateLock || !xrtMutexLock(g_MdoApiSessionCreateLock))) {
        xrtFree(Resolved);
        return MdoOperationFail(Failure, 503u, "session_service_unavailable",
            "The session create lock is unavailable");
    }
    bool Ok = MdoCreateOrMatchSession(&Options, Info, Replayed, Failure);
    if (Options.RequestedId) xrtMutexUnlock(g_MdoApiSessionCreateLock);
    xrtFree(Resolved);
    if (!Ok) return false;

    /* Do not return a newly allocated in-memory object as proof of publication. */
    MdoSession* Stored = MdoSessionLoad(Info->ProjectId, Info->Id, &Error);
    if (!Stored) return MdoOperationFail(Failure, 500u, "session_result_unavailable",
        "The session was created but could not be reloaded");
    memset(Info, 0, sizeof(*Info));
    Info->Size = sizeof(*Info);
    Ok = MdoSessionGetInfo(Stored, Info);
    MdoSessionRelease(Stored);
    return Ok || MdoOperationFail(Failure, 500u, "session_result_unavailable",
        "The session was created but its metadata is unavailable");
}

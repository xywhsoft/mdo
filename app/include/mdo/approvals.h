#ifndef MDO_APPROVALS_H
#define MDO_APPROVALS_H

#include <xsbase.h>
#include <xwork.h>

#define MDO_APPROVAL_PROJECT_CAPACITY 65u
#define MDO_APPROVAL_SESSION_CAPACITY 33u
#define MDO_APPROVAL_PENDING_MAX 32u
#define MDO_APPROVAL_API_LIMIT 4u
#define MDO_APPROVAL_TOOL_CAPACITY 129u
#define MDO_APPROVAL_CALL_ID_CAPACITY 257u
#define MDO_APPROVAL_ARGUMENTS_CAPACITY (16u * 1024u + 1u)
#define MDO_APPROVAL_WORKSPACE_CAPACITY 4097u
#define MDO_APPROVAL_RESOURCE_MAX 8u
#define MDO_APPROVAL_RESOURCE_CAPACITY 4097u

typedef struct MdoApprovalSnapshot MdoApprovalSnapshot;

/* Shared by one managed session runtime and its descendants. Only the
 * approval manager accesses AllowRun/Configured, under its lock. The file
 * scope supplies the atomic live access mode to all file-tool executors. */
typedef struct MdoApprovalScope {
    bool AllowRun;
    bool Configured;
    xatomic32 Refs;
    xwork_file_scope* Files;
    char ProjectId[MDO_APPROVAL_PROJECT_CAPACITY];
    char SessionId[MDO_APPROVAL_SESSION_CAPACITY];
} MdoApprovalScope;

typedef struct MdoApprovalResourceInfo {
    xwork_resource_kind Kind;
    xwork_resource_access Access;
    char Resource[MDO_APPROVAL_RESOURCE_CAPACITY];
} MdoApprovalResourceInfo;

typedef struct MdoApprovalInfo {
    uint32 Size;
    uint64 RequestId;
    uint64 AgentId;
    uint64 RunId;
    uint64 CatalogGeneration;
    uint64 AgentTurn;
    uint64 Effects;
    xwork_risk_level Risk;
    int64 CreatedAt;
    uint64 CreatedMicroseconds;
    uint64 Deadline; /* xwork request deadline; zero means none. */
    uint64 ExpiresAt; /* explicit request deadline, otherwise MDO_DEADLINE_NEVER. */
    size_t ResourceCount;
    char ProjectId[MDO_APPROVAL_PROJECT_CAPACITY];
    char SessionId[MDO_APPROVAL_SESSION_CAPACITY];
    char ToolName[MDO_APPROVAL_TOOL_CAPACITY];
    char ToolCallId[MDO_APPROVAL_CALL_ID_CAPACITY];
    char ArgumentsJson[MDO_APPROVAL_ARGUMENTS_CAPACITY];
    char WorkspaceRoot[MDO_APPROVAL_WORKSPACE_CAPACITY];
    MdoApprovalResourceInfo Resources[MDO_APPROVAL_RESOURCE_MAX];
} MdoApprovalInfo;

MdoApprovalScope* MdoApprovalScopeCreate(void);
MdoApprovalScope* MdoApprovalScopeRef(MdoApprovalScope* Scope);
void MdoApprovalScopeRelease(MdoApprovalScope* Scope);
/* Immutable validated presentation owner; no authority is granted here. */
bool MdoApprovalScopeBind(MdoApprovalScope* Scope, const char* ProjectId, const char* SessionId);
bool MdoApprovalScopeInitialize(MdoApprovalScope* Scope, bool FullAccess);
/* Commit runs under the approval lock before the mode changes. A failed
 * durable write leaves both approvals and file access unchanged. */
bool MdoApprovalScopeUpdate(MdoApprovalScope* Scope, bool FullAccess,
    bool (*Commit)(void*), void* Data);

bool MdoApprovalManagerInit(void);
void MdoApprovalManagerUnit(void);

/* Synchronous xwork callback. UserData is NULL for one-shot decisions or a
 * runtime-owned MdoApprovalScope for grants covering that runtime. Requests
 * that cannot be represented exactly are denied before tool execution;
 * cancellation, timeout, and shutdown also deny. */
xwork_permission_decision MdoApprovalOnPermission(
    void* UserData, const xwork_permission_request* Request);

bool MdoApprovalWaiting(const char* ProjectId, const char* SessionId, uint64 RunId);
MdoApprovalSnapshot* MdoApprovalSnapshotCreate(xwork_error* Error);
MdoApprovalSnapshot* MdoApprovalSnapshotRef(MdoApprovalSnapshot* Snapshot);
void MdoApprovalSnapshotRelease(MdoApprovalSnapshot* Snapshot);
size_t MdoApprovalSnapshotCount(const MdoApprovalSnapshot* Snapshot);
bool MdoApprovalSnapshotAt(const MdoApprovalSnapshot* Snapshot, size_t Index,
    MdoApprovalInfo* Info);

/* A pending request accepts one decision. Stale or unknown IDs fail closed. */
bool MdoApprovalDecide(uint64 RequestId,
    xwork_permission_decision Decision, bool AllowRun, xwork_error* Error);

/* Observer runs under the manager lock; enqueue only, never reenter. */
void MdoApprovalObserve(void (*Changed)(void*), void* Data);

#endif

/* Native events identify their owner even when child runs overlap. */
static void MdoAgentsProgressTrack(MdoAgentOwner* Owner, const xwork_event* Event)
{
    /* Count native results before forwarding: retrying a display write must
     * never count the same tool twice, and child work has its own identity. */
    if (!Event->uAgentDepth && Event->uRunId && Owner->InstanceLock &&
        (Event->eKind == XWORK_EVENT_AGENT_START || Event->eKind == XWORK_EVENT_TOOL_DONE ||
         Event->eKind == XWORK_EVENT_COMPACTION_DONE)) {
        xrtMutexLock(Owner->InstanceLock);
        if (Event->eKind == XWORK_EVENT_AGENT_START) {
            Owner->ProgressRunId = Event->uRunId;
            Owner->LiveTurns = Owner->LiveModels = Owner->LiveTools = Owner->LiveCompactions = 0u;
        } else if (Owner->ProgressRunId == Event->uRunId) {
            if (Event->eKind == XWORK_EVENT_COMPACTION_DONE) ++Owner->LiveCompactions;
            else if (!Event->bRestored) ++Owner->LiveTools;
        }
        xrtMutexUnlock(Owner->InstanceLock);
    }
}

static bool MdoAgentsProgressOwnerEvent(void* User, const xwork_event* Event)
{
    MdoAgentOwner* Owner = User;
    MdoAgentsProgressTrack(Owner, Event);
    return MdoAgentsOwnerEvent(User, Event);
}

static bool MdoAgentsProgressRunEvent(void* User, const xwork_event* Event)
{
    MdoAgentRun* Run = User;
    MdoAgentsProgressTrack(Run->Session->Owner, Event);
    return MdoAgentsRunEvent(User, Event);
}

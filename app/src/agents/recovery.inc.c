/* Host-owned policy at native safe boundaries. The runtime retains the exact
 * pending checkpoint/request/result and owns interruptible waiting. */
static xwork_result MdoAgentsRecoveryPolicy(MdoAgentOwner* Owner, xwork_agent_extension_context* Native)
{
    if(!Native->bRecoverySafe)return XWORK_RESULT_ERROR;
    cstr Stage=Native->sRecoveryStage?Native->sRecoveryStage:"context";
    if (!strcmp(Stage, "loop_guard")) {
        /* The completed batch is already recorded. Let the model choose
         * the next call after a cancellable delay, even with retries off. */
        uint32 Streak = Native->uRecoveryAttempt;
        Native->bRecoveryHandled = true;
        Native->bRecoveryWaiting = false;
        Native->bRecoveryNeedsChange = false;
        Native->uRecoveryDelayMs = Streak < MDO_TOOL_FAILURE_BACKOFF_START ? 0u :
            MdoRecoveryDelay(Streak - MDO_TOOL_FAILURE_BACKOFF_START + 1u);
        return XWORK_RESULT_OK;
    }
    MdoConfigSnapshot Config={0};Config.Size=sizeof(Config);
    (void)MdoConfigGetSnapshot(&Config);
    if(Native->bRecoveryProbe){
        Native->bRecoveryReady=Config.Revision!=Native->uRecoveryRevision;
        return XWORK_RESULT_OK;
    }
    if (Native->pAgent == Owner->RootAgent) {
        MdoAgentStorageWait Wait = !strcmp(Stage, "storage_full") ? MDO_AGENT_STORAGE_FULL :
            !strcmp(Stage, "storage") ? MDO_AGENT_STORAGE_IO : MDO_AGENT_STORAGE_READY;
        xrtAtomic32Store(&Owner->StorageWait, Wait, XMEMORY_RELEASE);
    }
    uint32 Limit=MdoRecoveryRetryLimit();
    bool Resource=strstr(Stage,"resource")!=NULL;
    Native->bRecoveryHandled=true;
    Native->bRecoveryWaiting=Native->uRecoveryAttempt>Limit;
    Native->uRecoveryDelayMs=Resource?MdoRecoveryResourceDelay(Native->uRecoveryAttempt):
        Native->bRecoveryWaiting?MDO_RECOVERY_WAIT_MS:MdoRecoveryDelay(Native->uRecoveryAttempt);
    if(!strcmp(Stage,"compaction_quality")||!strcmp(Stage,"verification")||
        (!strcmp(Stage,"context")&&Native->bRecoveryWaiting)){
        Native->bRecoveryWaiting=true;Native->bRecoveryNeedsChange=true;
        Native->uRecoveryRevision=Config.Revision;
        Native->uRecoveryDelayMs=MDO_RECOVERY_WAIT_MS;
    }
    return XWORK_RESULT_OK;
}

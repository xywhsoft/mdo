/* Native loopback tests only. All model attempts use the real Agent pipeline. */
#include <stdio.h>
#include <string.h>
#include <xsbase.h>
#define ServiceInit FixtureProductServiceInit
#define ServiceUnit FixtureProductServiceUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit

typedef struct RecoveryProbe {
    unsigned waits, reconnects, restarts;
    bool cancelWait;
    uint64 until;
    bool early;
    xcancel *cancel;
} RecoveryProbe;

static bool FixtureObserve(void *data, const xwork_event *event)
{
    RecoveryProbe *probe=data;
    if (event->eKind==XWORK_EVENT_MODEL_START && event->sText && !strcmp(event->sText,"stream_restart"))
        ++probe->restarts;
    if (event->eKind!=MDO_AGENT_EVENT_MODEL_RETRY) return true;
    uint32 delay=event->tDiagnostics.uRetryAfterMs;
    if (delay) {
        ++probe->waits;
        probe->until=MdoDeadlineAfterUs((uint64)delay*1000u);
        if (probe->cancelWait) xrtCancelRequest(probe->cancel);
    } else {
        ++probe->reconnects;
        if (!probe->until || MdoMonotonicUs()+10000u<probe->until) probe->early=true;
    }
    return true;
}

static bool FixtureAttempt(cstr name,cstr model,uint64 deadline,bool cancelWait,
                           int expected,cstr kind,unsigned calls,unsigned waits,unsigned corrections)
{
    xwork_error error={0};
    MdoAgentSessionOptions options;
    MdoAgentSessionOptionsInit(&options);
    options.WorkspaceRoot=".";
    options.ModelId=model;
    options.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    options.MaxOutputTokens=128;
    options.PermissionProfile="read-only";
    options.ReasoningEffort="none";
    MdoAgentSession *session=MdoAgentSessionCreateWithRuntime(MdoBootstrapRuntime(),&options,&error);
    if (!session) {printf("fixture_session_error=%s\n",error.sMessage);return false;}
    RecoveryProbe probe={.cancelWait=cancelWait,.cancel=xrtCancelCreate()};
    MdoAgentRunOptions opts;
    MdoAgentRunOptionsInit(&opts);
    opts.Prompt=name;
    opts.OnEvent=FixtureObserve;
    opts.EventUserData=&probe;
    opts.Cancel=probe.cancel;
    opts.Deadline=deadline;
    MdoAgentRun *run=MdoAgentRunCreate(session,&opts,&error);
    xwork_run_result result={0};
    int status=run && MdoAgentRunStart(run,&error)?
        MdoAgentRunWait(run,MdoDeadlineAfterUs(10000000u),&result,&error):XWORK_RESULT_ERROR;
    cstr actual=MdoModelErrorKind(&error.tModelError);
    bool ok=status==expected && (!kind||!strcmp(actual,kind)) && !result.uToolCalls &&
        result.uModelCalls==calls && probe.waits==waits && probe.reconnects==waits-(cancelWait?1u:0u) &&
        result.uModelRetries==probe.reconnects+corrections && !probe.early &&
        (!xllmSessionPendingToolCallCount(session->Owner->LlmSession)) &&
        (status!=XWORK_RESULT_OK || (result.sFinalText && !strcmp(result.sFinalText,"fixture ok")));
    printf("case=%s ok=%d status=%d kind=%s calls=%llu waits=%u reconnects=%u retries=%llu early=%u\n",
        name,ok,status,actual,(unsigned long long)result.uModelCalls,probe.waits,probe.reconnects,
        (unsigned long long)result.uModelRetries,probe.early);
    xworkRunResultUnit(&result);
    MdoAgentRunDestroy(run);
    MdoAgentSessionRelease(session);
    xrtCancelDestroy(probe.cancel);
    return ok;
}

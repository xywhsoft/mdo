"""Model error metadata replay, legacy records and malformed record rejection."""
import argparse
from pathlib import Path
import tempfile

from test_session_runtime import ROOT, PROBE_SOURCE, run_probe, write_site

PROBE = PROBE_SOURCE.split('typedef struct Probe')[0] + r'''
void ServiceInit(XS_HostInfo* Host) {
    (void)Host;
    MdoSessionEventBridge Bridge={0};
    snprintf(Bridge.ProjectId,sizeof(Bridge.ProjectId),"default");
    snprintf(Bridge.SessionId,sizeof(Bridge.SessionId),"0123456789abcdef0123456789abcdef");
    xwork_event Event={0};
    Event.eKind=XWORK_EVENT_ERROR; Event.uEventId=1; Event.uRunId=2;
    Event.eModelErrorCode=XLLM_ERROR_RATE_LIMIT; Event.uHttpStatus=429;
    Event.sProviderCode="daily_token_limit"; Event.sText="specific final error";
    Event.iTextLength=strlen(Event.sText); Event.tDiagnostics.uAttemptCount=1;
    size_t Size=0; char* Json=MdoEventsRecord(&Bridge,1,&Event,"",0,NULL,&Size);
    MdoSessionEventOwned Parsed={0};
    bool Good=Json && MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("current=%u schema=%u kind=%s status=%u attempts=%u\n",Good,
        Parsed.Info.SchemaVersion,Parsed.Info.ModelErrorKind,
        Parsed.Info.ModelHttpStatus,Parsed.Info.ModelAttempts);
    MdoEventsOwnedUnit(&Parsed);
    xvalue* Root=xrtJsonParse(xrtStrViewN(Json,Size)); xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(5));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_error_kind"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_http_status"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_attempts"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_timing"));
    Json=xrtJsonStringify(Root,false,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("legacy=%u schema=%u empty_kind=%u\n",Good,Parsed.Info.SchemaVersion,
        Parsed.Info.ModelErrorKind[0]==0);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(6));
    Json=xrtJsonStringify(Root,false,&Size);
    printf("missing_error_metadata_rejected=%u\n",!MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed));
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json); xrtValueRelease(Root);
    Event.eModelErrorCode=XLLM_ERROR_AUTH; Event.uHttpStatus=0u;
    Event.sProviderCode="profile_credential_unavailable";
    Json=MdoEventsRecord(&Bridge,3,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("local_profile=%u kind=%s\n",Good,Parsed.Info.ModelErrorKind);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.eModelErrorCode=XLLM_ERROR_INVALID_ARGUMENT;
    Event.sProviderCode="profile_image_unsupported";
    Json=MdoEventsRecord(&Bridge,3,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("image_profile=%u kind=%s\n",Good,Parsed.Info.ModelErrorKind);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.eModelErrorCode=XLLM_ERROR_AUTH;
    Event.sProviderCode="profile_credential_unavailable";
    Event.uHttpStatus=401u;
    Json=MdoEventsRecord(&Bridge,3,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("upstream_profile_code=%u kind=%s\n",Good,Parsed.Info.ModelErrorKind);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.eKind=XWORK_EVENT_MODEL_START; Event.eModelErrorCode=XLLM_ERROR_NONE;
    Json=MdoEventsRecord(&Bridge,2,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("ordinary=%u empty_kind=%u\n",Good,Parsed.Info.ModelErrorKind[0]==0);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);

    Event.eKind=XWORK_EVENT_COMPACTION_START; Event.uRunId=2u;
    MdoEventsCompactionPhase(&Bridge,&Event);
    Event.eKind=XWORK_EVENT_COMPACTION_DONE; Event.uAgentDepth=1u;
    MdoEventsCompactionPhase(&Bridge,&Event);
    Event.eKind=XWORK_EVENT_ERROR;
    Json=MdoEventsRecord(&Bridge,3,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("child_isolation=%u\n",Good && Parsed.Info.ModelErrorKind[0]==0 && Bridge.MainCompacting);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.uAgentDepth=0u; Event.uRunId=3u;
    Json=MdoEventsRecord(&Bridge,4,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    MdoEventsCompactionPhase(&Bridge,&Event);
    printf("unrelated_run=%u\n",Good && Parsed.Info.ModelErrorKind[0]==0 && Bridge.MainCompacting);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.uRunId=2u;
    Json=MdoEventsRecord(&Bridge,5,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("compaction=%u kind=%s\n",Good,Parsed.Info.ModelErrorKind);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.eModelErrorCode=XLLM_ERROR_RATE_LIMIT;
    Event.sProviderCode="daily_token_limit"; Event.uHttpStatus=429u;
    Json=MdoEventsRecord(&Bridge,6,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("compaction_provider=%u kind=%s\n",Good,Parsed.Info.ModelErrorKind);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    MdoEventsCompactionPhase(&Bridge,&Event);
    Event.eModelErrorCode=XLLM_ERROR_NONE;
    Event.sProviderCode=NULL; Event.uHttpStatus=0u;
    Json=MdoEventsRecord(&Bridge,7,&Event,"",0,NULL,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("closed_phase=%u\n",Good && Parsed.Info.ModelErrorKind[0]==0 && !Bridge.MainCompacting);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json);
    Event.eKind=XWORK_EVENT_COMPACTION_START;
    MdoEventsCompactionPhase(&Bridge,&Event);
    Event.eKind=XWORK_EVENT_AGENT_DONE;
    MdoEventsCompactionPhase(&Bridge,&Event);
    printf("cancelled_phase=%u\n",!Bridge.MainCompacting);
    Event.eKind=XWORK_EVENT_COMPACTION_START;
    MdoEventsCompactionPhase(&Bridge,&Event);
    Event.eKind=XWORK_EVENT_AGENT_START;
    MdoEventsCompactionPhase(&Bridge,&Event);
    printf("reused_run=%u\n",!Bridge.MainCompacting);
    Event.eKind=XWORK_EVENT_MODEL_DONE;
    Event.sText="Completed reply"; Event.iTextLength=strlen(Event.sText);
    Event.sProviderRequestId="request-fixture"; Event.sFinishReason="stop";
    Event.uHttpStatus=200u; Event.iResponseToolCallCount=2u;
    Event.tDiagnostics.uAttemptCount=3u;
    Event.tUsage.uInputTokens=200; Event.tUsage.uCachedInputTokens=143;
    Event.tUsage.uCacheWriteTokens=11; Event.tUsage.uReasoningTokens=5;
    Bridge.Estimate.System=20;Bridge.Estimate.User=15;Bridge.Estimate.Assistant=9;
    Bridge.Estimate.Results=101;Bridge.Estimate.Tools=44;
    Json=MdoEventsRecord(&Bridge,8,&Event,"",0,NULL,&Size);
    Good=Json && MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("model_done_metadata=%u\n",Good && Parsed.Info.SchemaVersion==MDO_SESSION_EVENT_SCHEMA &&
        !strcmp(Parsed.Info.ModelRequestId,"request-fixture") &&
        !strcmp(Parsed.Info.ModelFinishReason,"stop") && Parsed.Info.ModelToolCallCount==2u &&
        Parsed.Info.ModelHttpStatus==200u && Parsed.Info.ModelAttempts==3u &&
        Parsed.Info.HasModelUsage && Parsed.Info.CachedInputTokens==143 && Parsed.Info.CacheWriteTokens==11 &&
        Parsed.Info.ReasoningTokens==5 && Parsed.Info.InputEstimate.System==20 && Parsed.Info.InputEstimate.User==15 &&
        Parsed.Info.InputEstimate.Assistant==9 && Parsed.Info.InputEstimate.Results==101 && Parsed.Info.InputEstimate.Tools==44);
    MdoEventsOwnedUnit(&Parsed);
    Root=xrtJsonParse(xrtStrViewN(Json,Size)); xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(13));
    Json=xrtJsonStringify(Root,false,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("v13_usage=%u\n",Good && Parsed.Info.InputEstimate.Tools==44 &&
        !Parsed.Info.InputEstimate.ToolHash[0] && Parsed.Info.CachedInputTokens==143);
    MdoEventsOwnedUnit(&Parsed);xrtFree(Json);
    xrtValueObjectSetNew(Root,XRT_STR_LITERAL("schema_version"),xrtValueUInt(6));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_request_id"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_finish_reason"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_tool_call_count"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_http_status"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_attempts"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_usage"));
    xrtValueObjectRemove(Root,XRT_STR_LITERAL("model_timing"));
    Json=xrtJsonStringify(Root,false,&Size);
    Good=MdoEventsParse(Bridge.ProjectId,Bridge.SessionId,xrtStrViewN(Json,Size),&Parsed);
    printf("legacy_model_done=%u\n",Good && Parsed.Info.SchemaVersion==6u && !Parsed.Info.ModelRequestId[0]);
    MdoEventsOwnedUnit(&Parsed); xrtFree(Json); xrtValueRelease(Root);
    printf("probe_done=1\n");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, default=ROOT / '.build/host/xs.exe')
    host = parser.parse_args().host.resolve()
    with tempfile.TemporaryDirectory(prefix='model-error-events-', dir=ROOT / '.build') as raw:
        base = Path(raw)
        site = base / 'site'
        write_site(site)
        (site / 'probe.c').write_text(PROBE, encoding='utf-8')
        output = run_probe(host, site, base / 'home')
        for expected in ('current=1 schema=14 kind=daily_token_limit status=429 attempts=1',
                         'local_profile=1 kind=profile_credential_unavailable',
                         'image_profile=1 kind=profile_image_unsupported',
                         'upstream_profile_code=1 kind=authentication_failed',
                         'legacy=1 schema=5 empty_kind=1',
                         'missing_error_metadata_rejected=1', 'ordinary=1 empty_kind=1',
                         'child_isolation=1', 'unrelated_run=1',
                         'compaction=1 kind=context_compaction',
                         'compaction_provider=1 kind=daily_token_limit', 'closed_phase=1',
                         'cancelled_phase=1', 'reused_run=1', 'model_done_metadata=1', 'v13_usage=1', 'legacy_model_done=1'):
            assert expected in output, output
    print('Structured model error replay, old event compatibility and strict validation: PASS')


if __name__ == '__main__':
    main()

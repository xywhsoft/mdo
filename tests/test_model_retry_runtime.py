"""Bounded real HTTP/TCC model recovery; no external model, key or load loop."""
from __future__ import annotations

import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import tempfile
import threading
import time

from test_agent_runtime import ROOT, write_site
from test_model_runtime import run_probe


PROBE = r'''
#include <stdio.h>
#include <string.h>
#include <xsbase.h>
#define ServiceInit FixtureProductServiceInit
#define ServiceUnit FixtureProductServiceUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit

typedef struct Observer {
    unsigned Retries, Deltas, CancelAt, FirstDelay, LastDelay, Restarts;
    xcancel* Cancel;
    bool Stop, CancelCorrection;
} Observer;
static bool Observe(void* Data,const xwork_event* Event)
{
    Observer* O=Data;
    if (Event->eKind==MDO_AGENT_EVENT_MODEL_RETRY && Event->tDiagnostics.uRetryAfterMs) {
        if (!O->Retries) O->FirstDelay=Event->tDiagnostics.uRetryAfterMs;
        O->LastDelay=Event->tDiagnostics.uRetryAfterMs;
        ++O->Retries;
        if (O->CancelAt && O->Retries>=O->CancelAt) xrtCancelRequest(O->Cancel);
        if (O->Stop) return false;
    }
    if (Event->eKind==XWORK_EVENT_MODEL_START && Event->sText &&
        !strcmp(Event->sText,"stream_restart")) {
        ++O->Restarts;
        if (O->CancelCorrection) { xrtCancelRequest(O->Cancel); return false; }
    }
    if (Event->eKind==XWORK_EVENT_MODEL_TEXT_DELTA || Event->eKind==XWORK_EVENT_MODEL_REASONING_DELTA)
        ++O->Deltas;
    return true;
}
void ServiceInit(XS_HostInfo* Host)
{
    if (!MdoBootstrapInit(Host)) {printf("init_failed=1\nprobe_done=1\n");return;}
    MdoModelCatalog* Catalog=MdoModelCatalogSnapshot();
    MdoModelClientOptions Options;MdoModelClientOptionsInit(&Options);
    Options.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    Options.ModelId="ornith-1.5-35b";Options.MaxOutputTokens=128;
    xllm_error Error;xllmErrorInit(&Error);
    const char* Names[]={"transient","network","daily","spending","balance","quota",
        "membership","authentication","service-quota","service-config","invalid","persistent-cancel","retry-after",
        "cancel","deadline","partial","hook-stop","partial-recover",
        "eof-protected","eof-recover","eof-exhausted",
        "output-protected","output-recover","output-exhausted","malformed-recover","long-recover","local-invalid",
        "persistent-budget","reset","unknown-recover","retry-after-grow",
        "empty-recover","thinking-recover","whitespace-recover","empty-exhausted","empty-protected",
        "empty-cancel","empty-reset","budget-expired","budget-stall",
        "sse-rate","sse-opaque","sse-denied"};
    for (unsigned i=0;i<sizeof(Names)/sizeof(Names[0]);++i) {
        cstr name=Names[i];Observer O={0};
        uint64 Started=MdoMonotonicUs(),Attempts=0,Retries=0,Tools=0;
        int Result=-1;
        xllmErrorInit(&Error);
        if (strstr(name,"protected") || !strcmp(name,"partial") || !strcmp(name,"local-invalid")) {
            /* A single lease must never decide to replay an interrupted response. */
            xllm_request Q;xllmRequestInit(&Q);xllmRequestAddTextMessage(&Q,XLLM_ROLE_USER,name);
            Q.bStream=true;
            uint32 Limit=!strcmp(name,"local-invalid")?UINT32_MAX:128u;
            Q.uMaxOutputTokens=Limit;
            uint64 Deadline=Q.uDeadline;
            xllm_response* Reply=NULL;
            Result=MdoModelGenerate(Catalog,NULL,&Options,&Q,NULL,&Reply,&Error);
            Attempts=Error.tDiagnostics.uAttemptCount;
            if(Reply){
                if(Reply->tDiagnostics.uAttemptCount!=Attempts)printf("response_attempts_mismatch=1\n");
                Tools=Reply->iToolCallCount;
            }
            if(Q.iMessageCount!=1 || Q.uMaxOutputTokens!=Limit || Q.uDeadline!=Deadline ||
               strcmp(Q.pMessages[0].sContent,name))printf("request_mutated=1\n");
            xllmResponseDestroy(Reply);xllmRequestUnit(&Q);
        } else {
            xwork_error E={0};
            MdoAgentSessionOptions Opt;MdoAgentSessionOptionsInit(&Opt);
            Opt.WorkspaceRoot=".";Opt.Protocol=Options.Protocol;Opt.ModelId=Options.ModelId;
            Opt.MaxOutputTokens=128;Opt.PermissionProfile="read-only";Opt.ReasoningEffort="none";
            MdoAgentSession* Session=MdoAgentSessionCreateWithRuntime(MdoBootstrapRuntime(),&Opt,&E);
            if(!Session){printf("client_failed=%s\nprobe_done=1\n",E.sMessage);return;}
            MdoAgentRunOptions RunOpt;MdoAgentRunOptionsInit(&RunOpt);
            RunOpt.Prompt=name;RunOpt.OnEvent=Observe;RunOpt.EventUserData=&O;
            RunOpt.Cancel=O.Cancel=xrtCancelCreate();
            if(!strcmp(name,"cancel"))O.CancelAt=1;
            if(!strcmp(name,"persistent-cancel"))O.CancelAt=2;
            O.CancelCorrection=!strcmp(name,"empty-cancel");
            O.Stop=!strcmp(name,"hook-stop");
            RunOpt.Deadline=MdoDeadlineAfterUs(!strcmp(name,"deadline")?300000u:
                !strcmp(name,"budget-expired")?200000u:!strcmp(name,"budget-stall")?500000u:6000000u);
            MdoAgentRun* Active=MdoAgentRunCreate(Session,&RunOpt,&E);
            xwork_run_result R={0};
            if(Active && MdoAgentRunStart(Active,&E))
                Result=MdoAgentRunWait(Active,MdoDeadlineAfterUs(8000000u),&R,&E);
            Error=E.tModelError;Attempts=R.uModelCalls;Retries=R.uModelRetries;Tools=R.uToolCalls;
            if(Result==XWORK_RESULT_OK && (!R.sFinalText||strcmp(R.sFinalText,"recovered")))
                printf("bad_final=%s\n",name);
            MdoAgentRunInfo Progress={0}; Progress.Size=sizeof(Progress);
            if(!Active || !MdoAgentRunGetInfo(Active,&Progress) ||
               Progress.ModelCalls!=Attempts || Progress.ToolCalls!=Tools ||
               (Result==XWORK_RESULT_OK && Progress.AgentTurns!=R.uAgentTurns))
                printf("progress_mismatch=%s live:%llu/%llu final:%llu/%llu\n",name,
                    (unsigned long long)Progress.ModelCalls,(unsigned long long)Progress.AgentTurns,
                    (unsigned long long)Attempts,(unsigned long long)R.uAgentTurns);
            xllm_session* Ledger=Session->Owner->LlmSession;
            unsigned corrections=0;
            for(size_t j=0;j<xllmSessionEntryCount(Ledger);j++){
                xllm_session_entry_view V={.iSize=sizeof(V)};
                if(!xllmSessionEntryAt(Ledger,j,&V) || V.pMessage->iToolCallCount ||
                   (V.pMessage->eRole==XLLM_ROLE_ASSISTANT&&V.pMessage->sContent&&
                    strcmp(V.pMessage->sContent,"recovered")))printf("draft_persisted=%s\n",name);
                if(V.pMessage&&V.pMessage->eRole==XLLM_ROLE_USER&&V.pMessage->sContent&&
                   strstr(V.pMessage->sContent,"The previous generation had no visible answer")){
                    if(!(V.uFlags&XLLM_SESSION_ENTRY_SYNTHETIC))printf("bad_correction=%s\n",name);
                    ++corrections;
                }
            }
            if(corrections!=(!strncmp(name,"empty-",6)||!strcmp(name,"thinking-recover")||
                              !strcmp(name,"whitespace-recover")))printf("bad_correction=%s\n",name);
            xworkRunResultUnit(&R);MdoAgentRunDestroy(Active);MdoAgentSessionRelease(Session);
            xrtCancelDestroy(O.Cancel);
        }
        printf("case=%s result=%d kind=%s attempts=%llu retries=%llu waits=%u deltas=%u restarts=%u tools=%llu ms=%llu first_delay=%u last_delay=%u\n",
            name,Result,MdoModelErrorKind(&Error),(unsigned long long)Attempts,(unsigned long long)Retries,
            O.Retries,O.Deltas,O.Restarts,(unsigned long long)Tools,
            (unsigned long long)((MdoMonotonicUs()-Started)/1000u),O.FirstDelay,O.LastDelay);
        if(!strcmp(name,"daily") && strstr(MdoModelErrorMessage(&Error),"00:00 Asia/Shanghai"))
            printf("daily_message=accurate\n");
        fflush(stdout);
    }
    MdoModelCatalogRelease(Catalog);
    const char* LocalKinds[]={"profile_model_missing", "profile_protocol_unsupported",
        "profile_reasoning_unsupported", "profile_output_limit", "profile_context_limit",
        "profile_credential_unavailable", "profile_proxy_unavailable", "profile_ca_unavailable",
        "profile_endpoint_invalid"};
    for (size_t i=0;i<sizeof(LocalKinds)/sizeof(LocalKinds[0]);++i) {
        MdoModelProfileErrorInit(&Error, LocalKinds[i], "private diagnostic");
        printf("local_kind=%s safe=%u retry=%u\n", MdoModelErrorKind(&Error),
            strcmp(MdoModelErrorMessage(&Error), "private diagnostic") != 0,
            xllmErrorRetryable(&Error));
    }
    MdoModelProfileErrorInit(&Error, "profile_credential_unavailable", "private diagnostic");
    Error.eCode=XLLM_ERROR_AUTH; Error.iHttpStatus=401;
    printf("upstream_kind=%s\n", MdoModelErrorKind(&Error));
    Error.iHttpStatus=0; Error.eCode=XLLM_ERROR_OUT_OF_MEMORY;
    printf("resource_kind=%s\n", MdoModelErrorKind(&Error));
    Error.eCode=XLLM_ERROR_CANCELLED;
    printf("cancelled_kind=%s\n", MdoModelErrorKind(&Error));

    printf("probe_done=1\n");
}
'''


class Model(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    calls: Counter[str] = Counter()
    lock = threading.Lock()
    requests = {}
    ids = {}

    def log_message(self, *_args):
        pass

    def handle(self):
        try:
            super().handle()
        except (ConnectionResetError, BrokenPipeError):
            # Cancellation deliberately closes an idle/active fixture socket.
            pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        name = next(m['content'] for m in body['messages'] if m['role'] == 'user' and isinstance(m['content'],str) and not m['content'].startswith('<'))
        with self.lock:
            self.requests.setdefault(name, []).append(body)
            self.ids.setdefault(name, []).append(self.headers.get("X-Trace"))
            self.calls[name] += 1
            attempt = self.calls[name]
        if name.startswith('sse-') and attempt <= 1:
            error = dict(type='rate_limit_error', message='temporary')
            if name == 'sse-opaque':
                error['type'] = 'opaque_error'
            if name == 'sse-denied':
                error['code'] = 'insufficient_quota'
            raw = ('data: ' + json.dumps(dict(error=error)) + '\n\n').encode()
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return
        if name.startswith('output'):
            assert body.get('max_tokens', body.get('max_completion_tokens')) == 128, body
        if name in ('output-protected', 'output-exhausted') or (
            name in ('output-recover', 'malformed-recover') and attempt == 1):
            chunk = {'choices': [{'delta': {'tool_calls': [{'index': 0, 'id': 'draft',
                'function': {'name': 'write', 'arguments': '{"content":"unfinished'}}]},
                'finish_reason': 'tool_calls' if name == 'malformed-recover' else 'length'}]}
            raw = ('data: ' + json.dumps(chunk) + '\n\n').encode()
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return
        if name == 'network' and attempt == 1:
            self.close_connection = True
            self.connection.shutdown(socket.SHUT_RDWR)
            return
        if name == 'long-recover' and attempt > 1:
            time.sleep(2)
        if name == 'budget-stall' and attempt > 1:
            time.sleep(1)
        if name == 'partial' or (name == 'partial-recover' and attempt == 1):
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Transfer-Encoding', 'chunked')
            self.send_header('Connection', 'close')
            self.end_headers()
            chunk = {'id': 'partial', 'model': 'ornith-1.5-35b', 'choices':
                     [{'index': 0, 'delta': {'content': 'partial output'}}]}
            raw = ('data: ' + json.dumps(chunk) + '\n\n').encode()
            self.wfile.write(f'{len(raw):x}\r\n'.encode() + raw + b'\r\n')
            self.wfile.flush()
            self.close_connection = True
            return
        if name in ('eof-protected', 'eof-exhausted') or (name == 'eof-recover' and attempt == 1):
            # Valid HTTP framing and valid JSON are insufficient: the model
            # never declared this generation complete.
            chunk = {'choices': [{'delta': {'content': 'incomplete draft'}, 'finish_reason': None}]}
            raw = ('data: ' + json.dumps(chunk) + '\n\n').encode()
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Content-Length', str(len(raw)))
            self.send_header('Connection', 'close')
            self.end_headers()
            self.wfile.write(raw)
            self.close_connection = True
            return
        failure = {
            'daily': (429, 'daily_token_limit'),
            'spending': (429, 'daily_spending_limit'),
            'balance': (402, 'insufficient_balance'),
            'quota': (429, 'insufficient_quota'),
            'membership': (403, 'membership_required'),
            'authentication': (401, 'invalid_api_key'),
            'service-quota': (429, 'upstream_quota_exceeded'),
            'service-config': (401, 'upstream_configuration_error'),
            'invalid': (400, 'invalid_request'),
            'persistent-cancel': (503, 'service_unavailable'),
            'budget-expired': (503, 'service_unavailable'),
            'cancel': (429, 'rate_limit_exceeded'),
            'deadline': (429, 'rate_limit_exceeded'),
            'hook-stop': (429, 'rate_limit_exceeded'),
        }.get(name)
        if name == 'transient' and attempt <= 2:
            failure = (429 if attempt == 1 else 503, 'rate_limit_exceeded')
        if name == 'retry-after' and attempt == 1:
            failure = (429, 'rate_limit_exceeded')
        if name == 'long-recover' and attempt == 1:
            failure = (503, 'service_unavailable')
        if name == 'budget-stall' and attempt == 1:
            failure = (503, 'service_unavailable')
        if name == 'persistent-budget' and attempt <= 12:
            failure = (502, 'upstream_unavailable')
        if name == 'reset' and attempt == 1:
            failure = (503, 'service_unavailable')
        if name == 'unknown-recover' and attempt <= 2:
            failure = (418, 'opaque_provider_failure')
        if name == 'retry-after-grow' and attempt <= 2:
            failure = (429, 'rate_limit_exceeded')
        if failure:
            status, code = failure
            payload = {'error': {'code': code, 'type': code, 'message': 'fixture-only'}}
        else:
            status = 200
            payload = {'id': 'complete', 'model': 'ornith-1.5-35b', 'choices':
                       [{'index': 0, 'message': {'role': 'assistant', 'content': 'recovered'},
                         'finish_reason': 'stop'}],
                       'usage': {'prompt_tokens': 10, 'completion_tokens': 2, 'total_tokens': 12}}
            if (name in ('empty-protected', 'empty-exhausted', 'empty-cancel') or
                name in ('empty-recover', 'thinking-recover', 'whitespace-recover') and attempt == 1 or
                name == 'empty-reset' and attempt == 1):
                message = {'role': 'assistant', 'content': '\n \t' if name == 'whitespace-recover' else ''}
                if name == 'thinking-recover': message['reasoning_content'] = 'Thinking without an answer'
                payload['choices'][0]['message'] = message
        if status == 200 and body.get("stream"):
            choice=payload["choices"][0]
            choice["delta"]=choice.pop("message")
            raw=("data: " + json.dumps(payload) + "\n\ndata: [DONE]\n\n").encode()
            content_type="text/event-stream"
        else:
            raw=json.dumps(payload).encode()
            content_type="application/json"
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(raw)))
        if name in ('retry-after','retry-after-grow','budget-expired') and attempt == 1:
            self.send_header('Retry-After-Ms', '1000' if name=='budget-expired' else '80')
        if name in ('cancel', 'deadline'):
            self.send_header('Retry-After', '1')
        self.end_headers()
        self.wfile.write(raw)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, default=ROOT / '.build/host/xs.exe')
    host = parser.parse_args().host.resolve()
    server = ThreadingHTTPServer(('127.0.0.1', 0), Model)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    Model.calls = Counter()
    Model.requests = {}
    Model.ids = {}
    try:
        with tempfile.TemporaryDirectory(prefix='model-retry-', dir=ROOT / '.build') as raw:
            base = Path(raw)
            site = base / 'site'
            write_site(site)
            defaults_path=site/"default-home/config/defaults.json"
            defaults=json.loads(defaults_path.read_text(encoding="utf-8"))
            defaults["settings"]["agent"]["recovery_retries"]=2
            defaults_path.write_text(json.dumps(defaults),encoding="utf-8")
            (site / 'probe.c').write_text(PROBE, encoding='utf-8')
            endpoint = f'http://127.0.0.1:{server.server_port}/v1/chat/completions'
            from model_fixture import conversation_catalog
            from test_model_runtime import write_models
            catalog=conversation_catalog({"MDO_ORNITH_CHAT_COMPLETIONS_URL":endpoint})
            catalog["providers"][0].update(credential={"secret_ref":"env:MDO_TEST_MODEL_KEY"},
                headers=[{"name":"X-Trace","value":"${request.id}"}])
            write_models(base/'home',catalog)
            output = run_probe(host, site, base / 'home', timeout_seconds=55.0)

            assert 'init_failed' not in output and 'client_failed' not in output, output
            expected = {
                'transient': (0, 'unknown', 3), 'network': (-1, 'network', 1),
                'daily': (-1, 'daily_token_limit', 1), 'balance': (-1, 'insufficient_balance', 1),
                'spending': (-1, 'daily_spending_limit', 1), 'quota': (-1, 'quota_exceeded', 1),
                'membership': (-1, 'membership_required', 1), 'authentication': (-1, 'authentication_failed', 1),
                'service-quota': (-1, 'service_quota_exceeded', 1),
                'service-config': (-1, 'service_configuration', 1), 'invalid': (-1, 'invalid_request', 1),
                'persistent-cancel': (-2, 'unknown', 2), 'retry-after': (0, 'unknown', 2),
                'cancel': (-2, 'unknown', 1), 'deadline': (-1, 'upstream_rate_limited', 1),
                'partial': (-1, 'network', 1), 'hook-stop': (-2, 'unknown', 1),
                'partial-recover': (0, 'unknown', 2), 'eof-protected': (-1, 'invalid_response', 1),
                'eof-recover': (0, 'unknown', 2), 'eof-exhausted': (-1, 'invalid_response', 3),
                'output-protected': (-1, 'output_limit', 1), 'output-recover': (0, 'unknown', 2),
                'output-exhausted': (-1, 'output_limit', 2), 'malformed-recover': (-1, 'invalid_response', 1),
                'long-recover': (0, 'unknown', 2), 'local-invalid': (-1, 'request_configuration', 0),
                'persistent-budget': (-1, 'service_unavailable', 3),
                'budget-expired': (-1, 'service_unavailable', 1), 'reset': (0, 'unknown', 2),
                'unknown-recover': (-1, 'unknown', 1), 'retry-after-grow': (0, 'unknown', 3),
                'sse-rate': (0, 'unknown', 2), 'sse-opaque': (-1, 'unknown', 1),
                'sse-denied': (-1, 'quota_exceeded', 1), 'empty-protected': (0, 'unknown', 1),
                'budget-stall': (-4, 'timeout', 2),
            }
            # xwork admits one fresh correction. A direct xllm lease never does.
            empty = {'empty-recover','thinking-recover','whitespace-recover','empty-reset','empty-exhausted'}
            correction = empty | {'output-recover','output-exhausted'}
            expected.update({name:(0, 'unknown', 2) for name in empty})
            expected['empty-exhausted'] = (-1, 'empty_response', 2)
            expected['empty-cancel'] = (-2, 'unknown', 1)
            rows = {}
            for line in output.splitlines():
                if line.startswith("case="):
                    item = dict(field.split("=",1) for field in line.split())
                    name=item.pop("case")
                    rows[name] = {k: v if k=="kind" else int(v) for k,v in item.items()}
            assert rows.keys()==expected.keys(), (rows.keys() ^ expected.keys(), output[-900:])
            assert set(Model.calls) == set(expected)-{'local-invalid'}, Model.calls
            for name,(result, kind, count) in expected.items():
                row=rows[name]
                assert (row["result"],row["kind"],row["attempts"])==(result,kind,count), (name,row)
                assert Model.calls[name]==count and row["tools"]==0, (name,row,Model.calls)
                if name == 'empty-cancel':
                    assert row["restarts"] == 1 and row["waits"] == 0 and row["retries"] == 1, row
                else:
                    assert row["retries"]==max(0,count-1), (name,row)
                if count<2:
                    continue
                ids=Model.ids[name]
                assert all(value and len(value)==32 for value in ids),name
                assert len(set(ids))==(2 if name in correction else 1),name
                first,*later=Model.requests[name]
                for call in later:
                    if name in correction:
                        before,after=first['messages'],call['messages']
                        assert after[:-1]==before and after[-1]['role']=='user',name
                        if name in empty:
                            assert after[-1]['content'] == ('The previous generation had no visible answer or tool call. '
                                                            'Continue with a visible answer or one complete tool call.'),after[-1]
                            assert 'Thinking without an answer' not in json.dumps(call)
                            assert row['restarts'] == 1 and row['waits'] == 0, row
                        else:
                            assert 'No tool ran' in after[-1]['content'],name
                        assert {**call,"messages":before}==first,name
                    else:
                        assert call==first, (name, [k for k in call if call[k]!=first.get(k)])
            assert 'progress_mismatch=' not in output, [line for line in output.splitlines() if 'progress_mismatch' in line]
            assert 'daily_message=accurate' in output
            for marker in ('response_attempts_mismatch','request_mutated','draft_persisted','bad_final','bad_correction'):
                assert marker not in output,marker
            assert rows["transient"]["first_delay"]==100 and rows["transient"]["last_delay"]==200
            assert rows["retry-after"]["first_delay"]==80 and rows["retry-after"]["ms"]>=80
            assert rows["retry-after-grow"]["last_delay"]==200 and rows["reset"]["first_delay"]==100
            assert all(rows[k]["waits"]==0 for k in ("budget-expired","deadline","daily","sse-denied"))
            assert rows["persistent-budget"]["waits"]==2 and rows["persistent-cancel"]["waits"]==2
            assert rows["cancel"]["ms"]<1000 and rows["cancel"]["waits"]==1
            assert rows["hook-stop"]["waits"]==1 and rows["long-recover"]["ms"]>=1800
            assert rows["eof-exhausted"]["restarts"]==2 and rows["budget-stall"]["ms"]>=450
            for name in ("partial-recover","eof-recover"):
                assert rows[name]["restarts"]==1 and rows[name]["deltas"]==2
            for kind in ('profile_model_missing', 'profile_protocol_unsupported',
                         'profile_reasoning_unsupported', 'profile_output_limit', 'profile_context_limit',
                         'profile_credential_unavailable', 'profile_proxy_unavailable',
                         'profile_ca_unavailable', 'profile_endpoint_invalid'):
                assert f'local_kind={kind} safe=1 retry=0' in output, output
            assert 'upstream_kind=authentication_failed' in output, output
            assert 'resource_kind=unknown' in output, output
            assert 'cancelled_kind=cancelled' in output, output
        print(f"PASS {len(rows)} HTTP cases, {sum(Model.calls.values())} model requests, no invalid tool dispatch or draft replay")
    finally:
        server.shutdown()
        server.server_close()
        worker.join(timeout=3)


if __name__ == '__main__':
    main()

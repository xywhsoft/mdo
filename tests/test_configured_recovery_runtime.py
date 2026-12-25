"""Check configured provider recovery against real loopback HTTP failures."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
import threading
from test_model_runtime import ROOT, run_probe, personal_catalog
from test_agent_runtime import write_site
import shutil

PROBE=r'''
#include "recovery-agent.h"

void ServiceInit(XS_HostInfo* Host)
{
    bool ok=MdoBootstrapInit(Host);
    cstr name=getenv("MDO_RECOVERY_FIXTURE_CASE");
    cstr settings=getenv("MDO_RECOVERY_FIXTURE_SETTINGS");
    int count=atoi(getenv("EXPECTED_CALLS"));
    int status=atoi(getenv("EXPECTED_STATUS"));
    cstr kind=getenv("EXPECTED_KIND");
    ok=ok && MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(settings));
    bool cancel=!strcmp(name,"backoff-cancel");
    if (ok) ok=FixtureAttempt(name,"fixture-model",MdoDeadlineAfterUs(6000000),cancel,
        status,kind,count,cancel?1:count-1,0);
    if (!strcmp(name,"credential-401") || !strcmp(name,"route-403")) {
        /* Explicit correction takes effect in the next session. An unrelated
         * settings change must not alter this route or initiate a new call. */
        uint8 before[32],after[32];
        MdoModelProtocol protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
        MdoModelCatalog* selected=MdoModelCatalogSnapshot();
        ok=ok && MdoModelCatalogRecoveryStamp(selected,"fixture-model",protocol,before) &&
            !MdoModelCatalogRecoveryStamp(selected,"fixture-model",(MdoModelProtocol)999,after) &&
            MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"max_turns\":99}}}")) &&
            MdoModelRecoveryStamp("fixture-model",protocol,after) && !memcmp(before,after,32);
        cstr replacement=getenv("MDO_FIXED_FIXTURE_CONFIG");
        ok=ok&&MdoConfigImport(MDO_CONFIG_MODELS,xrtStrView(replacement))&&MdoModelManagerReload()&&
            MdoModelRecoveryStamp("fixture-model",protocol,after)&&memcmp(before,after,32)&&
            MdoModelCatalogRecoveryStamp(selected,"fixture-model",protocol,after)&&!memcmp(before,after,32);
        MdoModelCatalogRelease(selected);
        for(int i=0;i<2 && ok;++i)
            ok=FixtureAttempt("after-change","fixture-model",MdoDeadlineAfterUs(6000000),false,
                XWORK_RESULT_OK,"unknown",1,0,0);
    }
    printf("configured_recovery_passed=%d\nprobe_done=1\n",ok);
}
'''

class Service(BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        self.rfile.read(int(self.headers.get('Content-Length',0)))
        fixed=self.headers.get('Authorization')=='Bearer fixed-fixture-only'
        self.server.calls.append(fixed)
        status=self.server.status
        recover_after={'transient-403':2,'persistent-403':4,'zero-403':1,'retry-after-403':1,
                       'retained-429':2,'retained-503':2,
                       'invalid-zero':1,'invalid-exhausted':4,'invalid-cancel':1,'empty-zero':1,'broken-json':1,'output-zero':1}
        if self.server.case in recover_after:
            fixed=len(self.server.calls)>recover_after[self.server.case]
        code='membership_required' if self.server.case == 'membership-403' else 'invalid_api_key'
        if self.server.case.startswith(('retained-','backoff-')):code='rate_limited' if status==429 else 'server_error'
        data=({'id':'fixture','model':'fixture-model','choices':[{'index':0,'message':{'role':'assistant','content':'fixture ok'},'finish_reason':'stop'}]}
              if fixed else {'error':{'code':code,'message':'Fixture rejection'}})
        html_denial = not fixed and self.server.case == 'transient-403'
        if self.server.case.startswith(('invalid-','output-')):
            if fixed:
                event={'choices':[{'index':0,'delta':{'content':'fixture ok'},'finish_reason':None}]}
                end={'choices':[{'index':0,'delta':{},'finish_reason':'stop'}]}
                payload=('data: '+json.dumps(event)+'\n\ndata: '+json.dumps(end)+'\n\ndata: [DONE]\n\n').encode()
            else:
                event={'choices':[{'index':0,'delta':{'tool_calls':[{'index':0,'id':'draft',
                    'function':{'name':'write','arguments':'{"content":"unfinished'}}]},'finish_reason':'length' if self.server.case=='output-zero' else 'tool_calls'}]}
                payload=('data: '+json.dumps(event)+'\n\ndata: [DONE]\n\n').encode()
        elif not fixed and self.server.case=='broken-json':
            payload=b'{"choices":[{"message":'
        elif not fixed and self.server.case=='empty-zero':
            payload=json.dumps({'id':'fixture','model':'fixture-model','choices':[{'index':0,'message':{'role':'assistant','content':''},'finish_reason':'stop'}]}).encode()
        else:
            payload=b'<html><title>Access denied</title></html>' if html_denial else json.dumps(data).encode()
        self.send_response(200 if fixed else status)
        if not fixed and self.server.case in ('route-403','retry-after-403'):
            self.send_header('Retry-After', '4' if self.server.case=='route-403' else '1')
        self.send_header('Content-Type','text/event-stream' if self.server.case.startswith(('invalid-','output-')) else 'text/html' if html_denial else 'application/json')
        self.send_header('Content-Length',str(len(payload)))
        self.end_headers();self.wfile.write(payload)

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--host',type=Path,default=ROOT/'.build/host/xs.exe');args=parser.parse_args()
    server=ThreadingHTTPServer(('127.0.0.1',0),Service);worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix='configured-recovery-',dir=ROOT/'.build') as raw:
            base=Path(raw);site=base/'site';write_site(site)
            shutil.copy2(ROOT/'tests/fixtures/recovery-agent.h',site/'recovery-agent.h')
            catalog=personal_catalog();provider=catalog['providers'][0]
            provider['endpoints']['chat_completions']=f'http://127.0.0.1:{server.server_port}/v1/chat/completions'
            defaults=site/'default-home/config/defaults.json';data=json.loads(defaults.read_text(encoding='utf-8'));data['models']=catalog
            defaults.write_text(json.dumps(data),encoding='utf-8')
            provider['credential']['secret_ref']='env:MDO_FIXED_FIXTURE_KEY'
            (site/'probe.c').write_text(PROBE,encoding='utf-8')
            for case,status,limit,kind,count in (
                ('credential-401',401,2,'authentication_failed',1),
                ('transient-403',403,2,'permission_denied',1),
                ('persistent-403',403,2,'authentication_failed',1),
                ('zero-403',403,0,'authentication_failed',1),
                ('retry-after-403',403,0,'authentication_failed',1),
                ('route-403',403,0,'authentication_failed',1),
                ('membership-403',403,2,'membership_required',1),
                ('retained-429',429,0,'rate_limited',1),
                ('retained-503',503,0,'service_unavailable',1),
                ('retained-429',429,2,'unknown',3),
                ('retained-503',503,2,'unknown',3),
                ('invalid-zero',200,0,'invalid_response',1),
                ('invalid-exhausted',200,2,'invalid_response',1),
                ('invalid-cancel',200,0,'invalid_response',1),
                ('backoff-cancel',503,2,'unknown',1),
                ('empty-zero',200,0,'empty_response',1),
                ('broken-json',200,0,'invalid_response',1),
                ('output-zero',200,0,'output_limit',1),
            ):
                server.case,server.status,server.calls=case,status,[]
                settings={'schema_version':1,'patch':{'agent':{'recovery_retries':limit}}}
                output=run_probe(args.host.resolve(),site,base/f'{case}-{limit}',{
                    'MDO_FIXED_FIXTURE_KEY':'fixed-fixture-only',
                    'MDO_FIXED_FIXTURE_CONFIG':json.dumps({'schema_version':1,'patch':catalog}),
                    'MDO_RECOVERY_FIXTURE_SETTINGS':json.dumps(settings),
                    'MDO_RECOVERY_FIXTURE_CASE':case,'EXPECTED_CALLS':str(count),'EXPECTED_KIND':kind,
                    'EXPECTED_STATUS':str(-2 if case=='backoff-cancel' else 0 if count==3 else -1),
                },timeout_seconds=15)
                assert 'configured_recovery_passed=1' in output,(case,output[-1500:])
                changes=[True,True] if case in ('credential-401','route-403') else []
                assert server.calls==[False]*count+changes,(case,server.calls)
                print(f'PASS {case} limit {limit}, {len(server.calls)} HTTP requests, {kind}')
    finally:server.shutdown();server.server_close();worker.join(timeout=3)

if __name__=='__main__':main()

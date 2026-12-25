"""Actual agent loops: web/exec/MCP timeouts, failure streaks, task deadline/stop."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import zipfile
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_interrupt_runtime import free_port
from test_api_runtime import MCP_MOCK_SERVER
from mcp_template_fixture import template
from model_fixture import prepare_conversation_models

ROOT=Path(__file__).resolve().parents[1]


class Handler(BaseHTTPRequestHandler):
    calls={}
    def log_message(self,*_): pass
    def do_GET(self):
        count=self.calls.get(self.path,0)+1; self.calls[self.path]=count
        if self.path!='/recover' or count==1: time.sleep(1.3)
        try:
            self.send_response(200); self.send_header('Content-Length','2'); self.end_headers(); self.wfile.write(b'ok')
        except (BrokenPipeError,ConnectionResetError): pass
    def do_POST(self):
        request=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        method=request.get('method');key='POST '+str(method)
        self.calls[key]=self.calls.get(key,0)+1
        if 'id' not in request:
            self.send_response(202);self.send_header('Content-Length','0');self.end_headers();return
        if method=='initialize':
            result=dict(protocolVersion='2025-11-25',serverInfo=dict(name='timeout',version='1'),capabilities=dict(tools={}))
        elif method=='server/discover':
            result={'resultType':'complete','supportedVersions':['2026-07-28'],'capabilities':{'tools':{}},'ttlMs':60000,'cacheScope':'private'}
        elif method=='tools/list':
            result={'resultType':'complete','ttlMs':60000,'cacheScope':'private','tools':[{'name':'echo','description':'Timeout fixture',
                'inputSchema':{'type':'object','properties':{'text':{'type':'string'}},'required':['text'],'additionalProperties':False}}]}
        else:
            time.sleep(.6)
            result={'resultType':'complete','content':[{'type':'text','text':'late'}],'isError':False}
        body=json.dumps({'jsonrpc':'2.0','id':request['id'],'result':result}).encode()
        try:
            self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
        except (BrokenPipeError,ConnectionResetError):pass


def run(host,report=None,http_only=False):
    Handler.calls={}
    server=ThreadingHTTPServer(('127.0.0.1',0),Handler);server.daemon_threads=True
    worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix='tool-timeout-sessions-',dir=ROOT/'.build') as raw:
            base=Path(raw); site=base/'site'; home=base/'home'; workspace=base/'workspace'
            workspace.mkdir();(workspace/'input.txt').write_text('reset failure streak',encoding='utf-8')
            shutil.copytree(ROOT/'app',site)
            script=base/'mcp.py'
            mock=MCP_MOCK_SERVER.replace('    else:\n        continue',
                '    elif method == "tools/call":\n        import time\n        with open(sys.argv[1],"a") as f: f.write("1")\n        time.sleep(.6)\n        result = {"resultType":"complete","content":[{"type":"text","text":"late"}],"isError":False}\n    else:\n        continue')
            script.write_text(mock,encoding='utf-8')
            (home/'data').mkdir(parents=True)
            for name in ('httptimeout',) if http_only else ('timeout','httptimeout'):
                recipe=template(name,'stdio' if name=='timeout' else 'remote')
                config=recipe['variants'][0]['config']
                config['request_timeout_ms']=100
                if name=='timeout':
                    recipe['inputs'][0]['default']=sys.executable
                    config['transport']['arguments']=[str(script),str(base/'calls.txt')]
                else:
                    recipe['inputs']=[dict(id='endpoint',type='text',label='Endpoint',description='Loopback',
                        required=True,secret=False,default=f'http://127.0.0.1:{server.server_port}/mcp')]
                    config['transport']['endpoint']=dict(input='endpoint')
                manifest=dict(kind='mcp',id='mcp:qa.'+name,name=name,alias=name,entry='mcp.json',
                              platforms=recipe['variants'][0]['platforms'])
                with zipfile.ZipFile(home/'data'/(name+'.zip'),'w',zipfile.ZIP_DEFLATED) as bundle:
                    bundle.writestr('extension.json',json.dumps(manifest))
                    bundle.writestr('mcp.json',json.dumps(recipe))
            prepare_conversation_models(site,home,{})
            defaults=site/'default-home/config/defaults.json'; config=json.loads(defaults.read_text(encoding='utf-8'))
            config['settings']['web'].update(allow_http=True,allow_private_networks=True,timeout_ms=1000,idle_timeout_ms=1000)
            defaults.write_text(json.dumps(config),encoding='utf-8')
            (site/'probe.c').write_text(
                '#define PROBE_FIRST_MODE '+('9' if http_only else '0')+'\n'
                '#define PROBE_WORKSPACE '+json.dumps(str(workspace))+'\n'
                '#define PROBE_PYTHON_JSON '+json.dumps(json.dumps(sys.executable))+'\n'
                '#define PROBE_PAGE_ORIGIN '+json.dumps(f'http://127.0.0.1:{server.server_port}')+'\n'
                '#define ServiceInit ProbeProductInit\n#include "generated/mdo_unity.c"\n#undef ServiceInit\n'
                '#include "tool-timeout-session.c"\n',encoding='utf-8')
            shutil.copy2(ROOT/'tests/fixtures/model-peer.h',site/'model-peer.h')
            shutil.copy2(ROOT/'tests/fixtures/tool-timeout-session.c',site/'tool-timeout-session.c')
            (site/'xs.json').write_text(json.dumps({'services':[{'enabled':True,'class':'http','name':'probe',
                'ip':'127.0.0.1','port':free_port(),'host_default':{'enabled':True,'name':'mdo','path':'web',
                'devlang':'c','devfile':'probe.c'}}]}),encoding='utf-8')
            result=subprocess.run([str(host.resolve()),'xs.json','--','--home',str(home)],cwd=site,
                env=dict(os.environ,USERPROFILE=str(base),HOME=str(base),MDO_ORNITH_API_KEY='fixture-only'),capture_output=True,
                text=True,encoding='utf-8',errors='replace',timeout=55,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
            output=result.stdout+result.stderr
            if report: report.write_text(json.dumps({'exit_code':result.returncode,'output':output,'http_calls':Handler.calls},indent=2)+'\n',encoding='utf-8')
            assert result.returncode==0 and 'timeout_sessions_ok=1' in output,(result.returncode,output)
            for name in (('mcp-http-timeout',) if http_only else ('page-recover','page-exhausted','exec-timeout','mcp-timeout','mcp-http-timeout','nine-failures','ten-failures','failure-reset')):
                path=home/'sessions/default'/name
                events=[json.loads(line) for line in (path/'ui-events.jsonl').read_text(encoding='utf-8').splitlines()]
                assert any(e['kind']==10 and e['success'] for e in events),name
                assert not any(e['kind']==11 for e in events),name
                if name in ('mcp-timeout','mcp-http-timeout'):
                    failures=[e for e in events if e['kind']==6 and not e['success']]
                    assert len(failures)==1 and 'tool_failure: code=10' in failures[0]['text'],failures
                snap=json.loads((path/'snapshot.json').read_text(encoding='utf-8'))
                pending={c['id'] for e in snap['entries'] for c in e.get('tool_calls',[])}-{e['tool_call_id'] for e in snap['entries'] if e.get('role')==3}
                assert not pending,(name,pending)
            if not http_only:
                # Deadline/stop can fire before HTTP dispatch. Measure the exhausted call separately.
                assert Handler.calls['/recover']==2 and Handler.calls['/slow']==6,Handler.calls
                assert all(Handler.calls.get(path,0)<=1 for path in ('/deadline','/cancel')),Handler.calls
                assert (base/'calls.txt').read_text()=='1'
            assert Handler.calls['POST tools/call']==1,Handler.calls
            print('\n'.join(line for line in output.splitlines() if line.startswith('session_case=')))
            print('PASS HTTP MCP timeout continuation' if http_only else 'PASS 10 real agent sessions, persistent tool results, streak reset, task deadline and explicit stop')
    finally:
        server.shutdown();server.server_close();worker.join(timeout=3)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--host',type=Path,required=True)
    parser.add_argument('--report',type=Path);parser.add_argument('--http-only',action='store_true')
    args=parser.parse_args();run(args.host,args.report,args.http_only)

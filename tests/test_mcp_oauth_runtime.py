"""Real native OAuth/PKCE/refresh flow against a deterministic local peer."""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlencode, urlsplit
from test_api_runtime import free_port, request, wait_ready
from mcp_template_fixture import template

ROOT = Path(__file__).resolve().parents[1]


class Provider(BaseHTTPRequestHandler):
    exchanges = 0
    refreshes = 0
    accepted = 'fixture-access-1'
    challenge = ''
    token_failure = 0
    reject_once = False
    revoked = 0
    replies = {}
    condition = threading.Condition()

    def log_message(self, *_): pass

    def reply(self, status, body, **headers):
        raw = json.dumps(body).encode()
        self.send_response(status)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(raw)))
        for key, value in headers.items(): self.send_header(key, value)
        self.end_headers(); self.wfile.write(raw)

    @property
    def origin(self): return f'http://127.0.0.1:{self.server.server_port}'

    def do_GET(self):
        if self.path == '/mcp':
            self.reply(401, {}, **{'WWW-Authenticate': f'Bearer resource_metadata="{self.origin}/resource", scope="read write"'})
        elif self.path == '/resource':
            self.reply(200, {'resource': self.origin+'/mcp', 'authorization_servers': [self.origin]})
        elif self.path == '/.well-known/oauth-authorization-server':
            self.reply(200, {'issuer': self.origin, 'authorization_endpoint': self.origin+'/authorize',
                'token_endpoint': self.origin+'/token', 'revocation_endpoint': self.origin+'/revoke', 'code_challenge_methods_supported': ['S256']})
        else: self.reply(404, {})

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        if self.path == '/token':
            form = parse_qs(body.decode())
            assert form['resource'] == [self.origin+'/mcp'], form
            assert form['client_id'] == ['mdo-fixture'], form
            if form['grant_type'] == ['authorization_code']:
                type(self).exchanges += 1
                assert form['code'] == ['fixture-code'], form
                digest = base64.urlsafe_b64encode(hashlib.sha256(form['code_verifier'][0].encode()).digest()).rstrip(b'=').decode()
                assert digest == type(self).challenge, (digest, type(self).challenge)
            else:
                assert form['refresh_token'] == ['fixture-refresh'], form
                type(self).refreshes += 1
            if type(self).token_failure:
                self.reply(type(self).token_failure, {'error': 'temporarily_unavailable'}); return
            type(self).accepted = f'fixture-access-{type(self).refreshes+1}'
            # No expires_in means unknown, never an invented short lifetime.
            self.reply(200, {'access_token': type(self).accepted, 'token_type': 'Bearer',
                **({'refresh_token': 'fixture-refresh'} if form['grant_type'] == ['authorization_code'] else {'expires_in':3600})})
        elif self.path == '/revoke':
            assert parse_qs(body.decode())['token'] == ['fixture-refresh']
            type(self).revoked += 1; self.reply(200, {})
        elif self.path == '/mcp':
            if self.headers.get('Authorization') != 'Bearer '+type(self).accepted or type(self).reject_once:
                type(self).reject_once = False; self.reply(401, {}); return
            rpc = json.loads(body)
            if 'method' not in rpc:
                with type(self).condition:
                    type(self).replies[rpc['id']]=rpc
                    type(self).condition.notify_all()
                self.reply(202,{})
                return
            if rpc['method']=='resources/read' and rpc['params']['uri'] in ('fixture:///slow','fixture:///timeout'):
                self.send_response(200);self.send_header('Content-Type','text/event-stream');self.end_headers()
                self.wfile.write(('data: '+json.dumps({'jsonrpc':'2.0','method':'notifications/progress','params':{
                    'progressToken':rpc['params']['_meta']['progressToken'],'progress':1,'total':10}})+'\n\n').encode());self.wfile.flush()
                time.sleep(2.5)
                try:
                    self.wfile.write(('data: '+json.dumps({'jsonrpc':'2.0','id':rpc['id'],'result':{'contents':[]}})+'\n\n').encode());self.wfile.flush()
                except (BrokenPipeError,ConnectionResetError,OSError): pass
                return
            if rpc['method']=='resources/read' and rpc['params']['uri']=='fixture:///interactive':
                self.send_response(200);self.send_header('Content-Type','text/event-stream');self.end_headers()
                def event(value):
                    self.wfile.write(('data: '+json.dumps(value)+'\n\n').encode());self.wfile.flush()
                def client(method,id,params={}):
                    with type(self).condition:
                        type(self).replies.pop(id,None)
                    event({'jsonrpc':'2.0','id':id,'method':method,'params':params})
                    with type(self).condition:
                        assert type(self).condition.wait_for(lambda:id in type(self).replies,timeout=5),method
                        return type(self).replies.pop(id)
                assert client('roots/list',rpc['id'])['result']['roots']==[]
                assert client('elicitation/create','form-http',{'message':'Fixture','requestedSchema':{'type':'object','properties':{}}})['result']['action']=='cancel'
                assert client('sampling/createMessage','unsupported-http')['error']['code']==-32601
                event({'jsonrpc':'2.0','method':'notifications/progress','params':{
                    'progressToken':rpc['params']['_meta']['progressToken'],'progress':1,'total':2,'message':'Fixture halfway'}})
                event({'jsonrpc':'2.0','id':rpc['id'],'result':{'contents':[{'uri':'fixture:///interactive','text':'HTTP_INTERACTION_OK'}]}})
                return
            if rpc['method'].startswith('notifications/'): self.reply(202, {}); return
            result = {'protocolVersion': '2025-11-25', 'serverInfo': {'name': 'fixture', 'version':'1'}, 'capabilities': {'tools': {}, 'resources': {}, 'prompts': {}, 'completions': {}}, 'instructions':'REMOTE_CONTEXT_INSTRUCTIONS'}
            if rpc['method'] == 'tools/list': result = {'tools': []}
            elif rpc['method']=='resources/list': result={'resources':[{'uri':'fixture:///note','name':'note'}],**({} if rpc['params'].get('cursor') else {'nextCursor':'second'})}
            elif rpc['method']=='resources/templates/list': result={'resourceTemplates':[{'uriTemplate':'fixture:///{name}','name':'notes'}]}
            elif rpc['method']=='resources/read': result={'contents':[{'uri':rpc['params']['uri'],'text':'RESOURCE_FIXTURE_CONTENT'}]}
            elif rpc['method']=='prompts/list': result={'prompts':[{'name':'greet','arguments':[{'name':'name','required':True}]}]}
            elif rpc['method']=='prompts/get': result={'messages':[{'role':'user','content':{'type':'text','text':'Hello '+rpc['params']['arguments']['name']}}]}
            elif rpc['method']=='completion/complete': result={'completion':{'values':['fixture'],'total':1,'hasMore':False}}
            self.reply(200, {'jsonrpc':'2.0', 'id':rpc['id'], 'result':result})
        else: self.reply(404, {})


def main():
    parser = argparse.ArgumentParser(); parser.add_argument('--host', type=Path, required=True); args = parser.parse_args()
    provider = ThreadingHTTPServer(('127.0.0.1', 0), Provider)
    thread = threading.Thread(target=provider.serve_forever, daemon=True); thread.start()
    with tempfile.TemporaryDirectory(prefix='mcp-oauth-', dir=ROOT/'.build') as raw:
        base = Path(raw); site = base/'site'; shutil.copytree(ROOT/'app', site)
        home = base/'home'; port = free_port()
        config = {'engine':{'workers':1},'services':[{'enabled':True,'class':'http','name':'oauth-fixture','ip':'127.0.0.1','port':port,
            'host_default':{'enabled':True,'name':'mdo','path':'web','devlang':'c','devfile':'generated/mdo_unity.c'}}]}
        (site/'xs.json').write_text(json.dumps(config), encoding='utf-8')
        env = dict(os.environ, MDO_HOME=str(home), USE_WEBVIEW='0')
        directory=home/'mcp/oauth-fixture';directory.mkdir(parents=True)
        document=template('oauth-fixture','oauth')
        config=document['variants'][0]['config'];config['request_timeout_ms']=1000
        document['inputs']=[dict(id='endpoint',type='text',label='Endpoint',description='Private fixture target',required=True,secret=False)]
        config['transport']['endpoint']=dict(input='endpoint')
        config['oauth'].update(client_id='mdo-fixture',scope='read write')
        (directory/'extension.json').write_text(json.dumps(dict(kind='mcp',id='mcp:qa.oauth-fixture',name='OAuth fixture',alias='oauth-fixture',entry='mcp.json',platforms=['any'])),encoding='utf-8')
        (directory/'mcp.json').write_text(json.dumps(document),encoding='utf-8')
        process = None
        with (base/'log').open('wb') as log:
            def start():
                nonlocal process
                process = subprocess.Popen([str(args.host.resolve()),str(site/'xs.json')],cwd=site,env=env,stdout=log,stderr=subprocess.STDOUT,
                    creationflags=subprocess.CREATE_NO_WINDOW if os.name=='nt' else 0)
                wait_ready(port, process)
            def stop():
                process.terminate(); process.wait(timeout=10)
            def call(method,path,body=None,revision=None):
                headers={'Content-Type':'application/json'}
                if revision: headers['If-Match']=f'"{revision}"'
                status,_,body=request(port,method,'/api/v1/'+path,body=json.dumps(body).encode() if body is not None else None,headers=headers)
                return status,json.loads(body)
            def status():
                code,body=call('GET','mcp/oauth-fixture/oauth'); assert code==200,body; return body['data']
            def settled():
                for _ in range(200):
                    data=status()
                    if not data['busy']: return data
                    time.sleep(.025)
                raise AssertionError('OAuth worker did not settle')
            def refresh():
                code,data=call('POST','mcp/oauth-fixture/refresh'); assert code==202,data
                operation=data['data']['id']
                for _ in range(200):
                    _,data=call('GET','operations/'+operation)
                    if data['data']['terminal']: return data['data']
                    time.sleep(.025)
                raise AssertionError('Refresh did not settle')
            try:
                start()
                connection=dict(action='preview',id='oauth-fixture',extension_id='mcp:qa.oauth-fixture',variant='default',values=dict(endpoint=f'http://127.0.0.1:{provider.server_port}/mcp'))
                code,result=call('POST','mcp/connections',connection);assert code==200,result
                connection.update(action='save',expected_revision='',approval_digest=result['data']['approval_digest'],enabled=True)
                code,result=call('POST','mcp/connections',connection);assert code==200,result
                assert not status()['authorized']
                if status().get('available') is False:
                    assert status()['state']=='unsupported',status()
                    code,result=call('POST','mcp/oauth-fixture/oauth/start')
                    assert code==409 and result['error']['code']=='credential_protection_unavailable',result
                    assert not status()['busy'] and not status()['authorized']
                    assert Provider.exchanges==0
                    print('MCP OAuth: unsupported credential protection is explicit; no authorization job or token exchange started: PASS')
                    provider.shutdown();provider.server_close();thread.join(timeout=2)
                    return
                missing=refresh();assert missing['state']=='failed' and missing['error_code']=='mcp_authorization_required' and missing['http_status']==0,missing
                code,result=call('POST','mcp/oauth-fixture/oauth/start'); assert code==202,result
                data=settled(); assert data['state']=='ready',data
                params=parse_qs(urlsplit(data['authorization_url']).query)
                assert params['scope']==['read write'],params
                assert params['code_challenge_method']==['S256'],params
                assert params['resource']==[connection['values']['endpoint']],params
                # An explicit transport refresh while waiting for the browser
                # must fail without erasing the ready authorization link.
                missing=refresh();assert missing['state']=='failed' and missing['error_code']=='mcp_authorization_required',missing
                waiting=status();assert waiting['state']=='ready' and waiting['authorization_url']==data['authorization_url'],waiting
                assert params['redirect_uri']==[f'http://127.0.0.1:{port}/api/v1/mcp/oauth/callback'],params
                Provider.challenge=params['code_challenge'][0]
                # Native restart must preserve verifier/state and pending index.
                stop(); start()
                callback='state='+params['state'][0]+'&code=fixture-code&iss='+urlencode({'i':f'http://127.0.0.1:{provider.server_port}'})[2:]
                code,headers,_=request(port,'GET','/api/v1/mcp/oauth/callback?'+callback)
                assert code==200,code
                assert headers['cache-control']=='no-store'
                data=settled(); assert data['authorized'] and data['expires_at']==0,data
                assert Provider.exchanges==1
                assert request(port,'GET','/api/v1/mcp/oauth/callback?'+callback)[0]==400
                assert refresh()['state']=='succeeded'
                stop();start()
                assert status()['authorized']
                Provider.reject_once=True
                assert refresh()['state']=='succeeded'
                assert Provider.refreshes==1
                assert abs(status()['expires_at']-time.time()-3600)<10,status()
                Provider.reject_once=True;Provider.token_failure=503
                assert refresh()['state']=='failed'
                assert status()['authorized'],status()
                Provider.token_failure=0
                assert refresh()['state']=='succeeded'
                Provider.reject_once=True
                assert refresh()['state']=='succeeded'
                assert Provider.refreshes==3 # original refresh token survived omission and 503
                def context(method,params={}):
                    code,data=call('POST','mcp/oauth-fixture/context',{'method':method,'params':params});assert code==202,data
                    for _ in range(200):
                        _,operation=call('GET','operations/'+data['data']['id'])
                        if operation['data']['terminal']:
                            assert operation['data']['state']=='succeeded',operation
                            return operation['data']['result']['content']
                        time.sleep(.025)
                    raise AssertionError('Context read timed out')
                assert context('resources/list')['nextCursor']=='second'
                assert 'nextCursor' not in context('resources/list',{'cursor':'second'})
                assert context('resources/templates/list')['resourceTemplates'][0]['uriTemplate']=='fixture:///{name}'
                assert context('resources/read',{'uri':'fixture:///note'})['contents'][0]['text']=='RESOURCE_FIXTURE_CONTENT'
                assert context('prompts/list')['prompts'][0]['name']=='greet'
                assert context('prompts/get',{'name':'greet','arguments':{'name':'world'}})['messages'][0]['content']['text']=='Hello world'
                assert context('completion/complete',{'ref':{'type':'ref/prompt','name':'greet'},'argument':{'name':'name','value':'f'}})['completion']['values']==['fixture']
                assert context('resources/read',{'uri':'fixture:///interactive'})['contents'][0]['text']=='HTTP_INTERACTION_OK'
                assert call('POST','mcp/oauth-fixture/context',{'method':'tools/call','params':{'name':'delete'}})[0]==400
                code,diag=call('GET','mcp/oauth-fixture/diagnostics');assert code==200 and diag['data']['resources'] and diag['data']['prompts'],diag
                assert diag['data']['instructions']=='REMOTE_CONTEXT_INSTRUCTIONS',diag
                assert diag['data']['operation_progress']['progress']==1 and diag['data']['operation_progress']['total']==2,diag
                code,queued=call('POST','mcp/oauth-fixture/context',{'method':'resources/read','params':{'uri':'fixture:///slow'}});assert code==202,queued
                operation=queued['data']['id']
                for _ in range(100):
                    code,busy=call('GET','mcp/oauth-fixture/diagnostics')
                    if code==200 and busy['data'].get('progress')==1: break
                    time.sleep(.01)
                else: raise AssertionError('Live HTTP progress was not observable')
                assert call('DELETE','operations/'+operation)[0] in (200,202)
                for _ in range(100):
                    _,cancelled=call('GET','operations/'+operation)
                    if cancelled['data']['terminal']: break
                    time.sleep(.025)
                assert cancelled['data']['state']=='cancelled',cancelled
                code,queued=call('POST','mcp/oauth-fixture/context',{'method':'resources/read','params':{'uri':'fixture:///timeout'}});assert code==202,queued
                for _ in range(200):
                    _,timed=call('GET','operations/'+queued['data']['id'])
                    if timed['data']['terminal']:break
                    time.sleep(.025)
                assert timed['data']['state']=='failed' and timed['data']['error_code']=='mcp_timeout',timed
                assert context('resources/read',{'uri':'fixture:///note'})['contents'][0]['text']=='RESOURCE_FIXTURE_CONTENT'
                code,result=call('DELETE','mcp/oauth-fixture/oauth');assert code==202,result
                assert not settled()['authorized']
                assert Provider.revoked==1
                # The controller may supply only a loopback origin. The target
                # keeps the verifier/state and accepts the response only for
                # the connection that started the transaction.
                endpoint='mcp/oauth-fixture/oauth/'
                assert call('POST',endpoint+'start-controller',{'controller_origin':'https://outside.invalid'})[0]==409
                controller=f'http://127.0.0.1:{free_port()}'
                assert call('POST',endpoint+'start-controller',{'controller_origin':controller})[0]==202
                delegated=settled();assert delegated['state']=='ready',delegated
                params=parse_qs(urlsplit(delegated['authorization_url']).query)
                assert params['redirect_uri']==[controller+'/api/v1/mcp/oauth/callback']
                Provider.challenge=params['code_challenge'][0]
                answer=dict(state=params['state'][0],code='fixture-code',issuer=f'http://127.0.0.1:{provider.server_port}')
                assert call('POST','mcp/another-device/oauth/complete',answer)[0]==409
                assert call('POST',endpoint+'complete',answer)[0]==202
                assert settled()['authorized'] and Provider.exchanges==2
                assert call('POST',endpoint+'complete',answer)[0]==409
                stop()
                for path in home.rglob('*'):
                    if path.is_file():
                        content=path.read_bytes()
                        assert b'fixture-access-' not in content and b'fixture-refresh' not in content and b'fixture-code' not in content,path
                print('MCP OAuth PKCE, restart, refresh, 401, transient failure and logout: PASS')
            except BaseException:
                log.flush(); print((base/'log').read_text(encoding='utf-8',errors='replace')[-4500:]);raise
            finally:
                if process and process.poll() is None: stop()
    provider.shutdown();provider.server_close();thread.join(timeout=2)

if __name__=='__main__':main()

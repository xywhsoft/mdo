"""A tool-using native Agent survives background login renewal without Continue.

All identity, model and filesystem data belong to this loopback fixture.
No public account, model credentials or paid model calls are used.
"""
import argparse,json,os,shutil,subprocess,tempfile,threading,time
from contextlib import ExitStack
from http.server import ThreadingHTTPServer
from pathlib import Path
from test_login_model_startup import Service,ONLINE,until
from test_api_runtime import free_port,request,wait_ready,session_events

ROOT=Path(__file__).resolve().parents[1]

class RecoveryService(Service):
    first=threading.Event();advance=threading.Event();renewing=threading.Event();renew=threading.Event()
    calls=0;refreshes=0;tool_results=0
    refresh_status=503
    refresh_failures=2
    legacy_revocation=False
    profile_unavailable=False
    relogin=False
    ledger_fault=None
    request_quota=False
    stream_failure=None
    stream_drops=0
    request_times=[]
    windows=[("quota_exceeded",None),("quota_exceeded",1),("minute_request_limit",1),
             ("daily_request_limit",1),("global_daily_request_limit",1)]

    def handle(self):
        try:super().handle()
        except (ConnectionResetError,BrokenPipeError):pass

    def raw(self,status,value,stream=False,retry_after=None):
        payload=("data: "+json.dumps(value)+"\n\ndata: [DONE]\n\n").encode() if stream else json.dumps(value).encode()
        self.send_response(status)
        if retry_after is not None:self.send_header("Retry-After",str(retry_after))
        self.send_header("Content-Type","text/event-stream" if stream else "application/json")
        self.send_header("Content-Length",str(len(payload)));self.end_headers();self.wfile.write(payload)

    def do_GET(self):
        if self.profile_unavailable and self.path=="/api/v1/profile":
            return self.raw(503,{"code":503,"message":"Fixture profile unavailable"})
        return super().do_GET()

    def do_POST(self):
        cls=type(self)
        if self.path=="/api/v1/login" and cls.relogin and cls.refreshes:
            self.rfile.read(int(self.headers.get("Content-Length",0)))
            return self.reply({"id":1,"access_token":"fresh-fixture-token","refresh_token":"b"*64,
                               "token_type":"Bearer","expires_in":900})
        if self.path not in ("/api/v1/token/refresh","/api/v1/ai/chat/completions"):
            return super().do_POST()
        body=json.loads(self.rfile.read(int(self.headers.get("Content-Length",0))) or b"{}")
        if self.path=="/api/v1/token/refresh":
            cls.refreshes+=1;cls.renewing.set();assert cls.renew.wait(15)
            if cls.refreshes<=cls.refresh_failures:
                message="refresh token invalid" if cls.legacy_revocation else "Fixture renewal rejection"
                return self.raw(cls.refresh_status,{"code":cls.refresh_status,"msg":message})
            return self.reply({"id":1,"access_token":"fresh-fixture-token","refresh_token":"b"*64,
                               "token_type":"Bearer","expires_in":900})
        cls.calls+=1
        if cls.request_quota:
            cls.request_times.append(time.monotonic())
            if 2<=cls.calls<=len(cls.windows)+1:
                code,hint=cls.windows[cls.calls-2]
                return self.raw(429,{"error":{"code":code,"message":"Request quota reached"}},retry_after=hint)
        tool=cls.calls==1
        if tool:
            cls.first.set();assert cls.advance.wait(15)
            delta={"role":"assistant","tool_calls":[{"index":0,"id":"fixture-ls","type":"function",
                   "function":{"name":"ls","arguments":'{"path":"."}'}}]}
        else:
            if not cls.request_quota and not cls.stream_failure and not cls.ledger_fault and self.headers.get("Authorization")!="Bearer fresh-fixture-token":
                return self.raw(401,{"error":{"code":"invalid_token","message":"Fixture bearer expired"}})
            count=sum(m.get("role")=="tool" for m in body["messages"])
            assert count==1,"A completed tool must not be replayed during authentication recovery"
            cls.tool_results=count
            if cls.stream_failure:
                assert all(text not in json.dumps(body["messages"]) for text in ("discarded draft","partial reply","looping phrase"))
                if cls.stream_failure=="repeat" and cls.calls>2 and cls.expect_correction:
                    assert json.dumps(body["messages"]).count("repeated the same output continuously")==1
            if cls.stream_failure and cls.calls<=1+cls.stream_drops:
                draft={"role":"assistant","reasoning_content":"discarded draft","content":"partial reply"}
                part={"id":"interrupted","model":"startup-fixture","choices":[
                    {"index":0,"delta":draft,"finish_reason":None}]}
                data=("data: "+json.dumps(part)+"\n\n").encode()
                self.protocol_version="HTTP/1.1"
                self.send_response(200)
                self.send_header("Content-Type","text/event-stream")
                self.send_header("Connection","close")
                if cls.stream_failure=="early":
                    data=b": heartbeat\n\n"
                elif cls.stream_failure=="repeat":
                    # A valid terminal would otherwise commit the looping draft.
                    key="reasoning_content" if cls.calls==2 else "content"
                    part["choices"][0]["delta"]={key:"looping phrase. "*35}
                    data+=("data: "+json.dumps(part)+"\n\n").encode()*36
                    part["choices"][0].update(delta={"content":"wrong terminal"},finish_reason="stop")
                    data+=("data: "+json.dumps(part)+"\n\ndata: [DONE]\n\n").encode()
                elif cls.stream_failure=="timeout":
                    # Stall once, then send regular SSE frames without a
                    # terminal event. Neither can refresh the progress timer.
                    part["choices"][0]["delta"]={"reasoning_content":"discarded draft"}
                    data=("data: "+json.dumps(part)+"\n\n").encode()
                    self.send_header("Content-Length",str(len(data)+65536))
                    self.end_headers()
                    self.wfile.write(data)
                    self.wfile.flush()
                    self.close_connection=True
                    if cls.calls==2:
                        self.connection.settimeout(8)
                        self.connection.recv(1)
                    else:
                        for _ in range(80):
                            time.sleep(.1)
                            self.wfile.write(b": keep-alive\n\n")
                            self.wfile.flush()
                    return
                elif cls.stream_failure=="empty":
                    data=b"data: [DONE]\n\n"
                elif cls.stream_failure in ("thought","thought-length"):
                    part["choices"][0].update(delta={"reasoning_content":"discarded draft"},
                                              finish_reason="length" if cls.stream_failure=="thought-length" else "stop")
                    data=("data: "+json.dumps(part)+"\n\ndata: [DONE]\n\n").encode()
                elif cls.stream_failure in ("output","malformed"):
                    step={"index":0,"id":"unfinished","type":"function",
                          "function":{"name":"write","arguments":'{"content":"unfinished'}}
                    reason="length" if cls.stream_failure=="output" else "tool_calls"
                    part["choices"][0].update(delta={"tool_calls":[step]},finish_reason=reason)
                    data=("data: "+json.dumps(part)+"\n\ndata: [DONE]\n\n").encode()
                elif cls.stream_failure=="cut":
                    data+=b'data: {"choices":['
                elif cls.stream_failure=="overload":
                    data=b'data: {"error":{"code":"server_error","message":"fixture"}}\n\n'
                if cls.stream_failure not in ("stop","network"):
                    self.send_header("Content-Length",str(len(data)))
                else:
                    self.send_header("Transfer-Encoding","chunked")
                    data=f"{len(data):x}\r\n".encode()+data+b"\r\n"
                self.end_headers()
                self.wfile.write(data)
                self.wfile.flush()
                self.close_connection=True
                return
            delta={"role":"assistant","content":"Completed after account recovery."}
        assert body.get("stream")
        return self.raw(200,{"id":"fixture-reply","model":"startup-fixture","choices":[
            {"index":0,"delta":delta,"finish_reason":"tool_calls" if tool else "stop"}]},stream=True)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host",type=Path,default=ROOT/'.build/host/xs.exe')
    parser.add_argument("--record",type=Path)
    parser.add_argument("--refresh-status",type=int,default=503)
    parser.add_argument("--refresh-failures",type=int,default=2)
    parser.add_argument("--exhausted",action="store_true")
    parser.add_argument("--relogin",action="store_true")
    parser.add_argument("--ledger-fault",choices=("recover","stop"))
    parser.add_argument("--storage-fault",action="store_true")
    parser.add_argument("--storage-cancel",action="store_true")
    parser.add_argument("--request-quota",action="store_true")
    parser.add_argument("--drops", type=int)
    parser.add_argument("--stream-failure",choices=("network","timeout","eof","stop","early","empty","thought","thought-length","cut","overload","output","malformed","repeat"))
    parser.add_argument("--retries",type=int,default=10)
    args=parser.parse_args()
    if args.storage_cancel:args.storage_fault=True
    RecoveryService.refresh_status=args.refresh_status
    RecoveryService.refresh_failures=args.refresh_failures
    RecoveryService.legacy_revocation=args.relogin and args.refresh_status==401
    RecoveryService.profile_unavailable=args.relogin
    RecoveryService.relogin=args.relogin
    RecoveryService.request_quota=args.request_quota
    RecoveryService.ledger_fault=args.ledger_fault
    RecoveryService.stream_failure=args.stream_failure
    RecoveryService.stream_drops=args.drops or (2 if args.stream_failure=="network" and args.retries>1 else 1)
    RecoveryService.expect_correction=args.retries>0
    RecoveryService.request_times=[]
    Service.login.set();Service.catalog.set()
    for e in (RecoveryService.first,RecoveryService.advance,RecoveryService.renewing,RecoveryService.renew):e.clear()
    RecoveryService.calls=RecoveryService.refreshes=RecoveryService.tool_results=0
    server=ThreadingHTTPServer(('127.0.0.1',0),RecoveryService);server.daemon_threads=True
    worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    process=None
    try:
        with tempfile.TemporaryDirectory(prefix='agent-account-recovery-',dir=ROOT/'.build') as raw, ExitStack() as lifetime:
            base=Path(raw);site=base/'site';shutil.copytree(ROOT/'app',site)
            if args.ledger_fault:
                store=site/'src/runs/turn_store.inc.c'
                code=store.read_text(encoding='utf-8')
                anchor='int Size=MdoTurnEncode(Turn,Buffer);'
                assert code.count(anchor)==1
                # Interrupt the second reservation after its portable copy was written.
                fault="""static unsigned ProbeFailures=COUNT;
    if(Turn->Calls==2 && ProbeFailures){
        --ProbeFailures;xrtSetErrorKind(XERR_IO);printf("ledger_fault=1\\n");fflush(stdout);return false;
    }
    """.replace('COUNT','2' if args.ledger_fault=='recover' else '99')
                store.write_text(code.replace(anchor,fault+anchor),encoding='utf-8')
            if args.storage_fault:
                events_source=site/'src/sessions/events.c'
                code=events_source.read_text(encoding='utf-8')
                fault=r'''static unsigned ProbeEventFailures=1;
static bool ProbeEventWrite(xfile F,const char* J,size_t S){
 if(ProbeEventFailures){--ProbeEventFailures;(void)xrtWriteFull(F,J,S>7?7:S,NULL);xrtSetErrorKind(XERR_IO);printf("partial_event_fault=1\n");fflush(stdout);return false;}
 return xrtWriteFull(F,J,S,NULL);
}
'''
                if args.storage_cancel:fault=fault.replace('ProbeEventFailures=1','ProbeEventFailures=99')
                code=code.replace('static bool MdoEventsAppendOwned(',fault+'static bool MdoEventsAppendOwned(',1)
                assert 'Ok=xrtWriteFull(File,Json,Size,NULL)' in code
                code=code.replace('Ok=xrtWriteFull(File,Json,Size,NULL)','Ok=ProbeEventWrite(File,Json,Size)',1)
                events_source.write_text(code,encoding='utf-8')
            defaults=site/'default-home/config/defaults.json'
            settings=json.loads(defaults.read_text(encoding='utf-8'));settings['settings']['agent']['recovery_retries']=args.retries
            if args.stream_failure=='timeout':
                settings['settings']['agent']['model_request_timeout_seconds']=1
            defaults.write_text(json.dumps(settings),encoding='utf-8')
            unity=site/'generated/mdo_unity.c'
            recovery_wait='#define MDO_RECOVERY_WAIT_MS 150u\n' if args.request_quota or args.stream_failure or args.ledger_fault else ''
            if args.stream_failure=='stop' or args.ledger_fault=='stop':recovery_wait='#define MDO_RECOVERY_WAIT_MS 300000u\n'
            unity.write_text(recovery_wait+f'#define MDO_ACCOUNT_SERVICE_ORIGIN "http://127.0.0.1:{server.server_port}"\n'
                '#define MDO_MODEL_RETRY_BASE_MS 10u\n#define MDO_MODEL_RETRY_MAX_MS 80u\n'
                '#define MDO_ACCOUNT_REFRESH_RETRY_BASE_MS 10u\n'+unity.read_text(encoding='utf-8'),encoding='utf-8')
            port=free_port();config=site/'xs.json'
            config.write_text(json.dumps({'services':[{'enabled':True,'class':'http','name':'mdo','ip':'127.0.0.1','port':port,
                'host_default':{'enabled':True,'name':'mdo','path':'web','devlang':'c','devfile':'generated/mdo_unity.c'}}]}))
            def call(method,path,body=None,expected=200,etag=None):
                status,_,data=request(port,method,'/api/v1'+path,body=json.dumps(body).encode() if body is not None else None,
                                      headers={'Content-Type':'application/json',**({'If-Match':etag} if etag else {})})
                result=json.loads(data);assert status==expected,(path,status,result)
                return result.get('data',result)

            def resume_once():
                recovery=call('GET',path+'/recovery')
                assert recovery['resume_required'] and not recovery['items'],recovery
                operation=call('POST',path+'/resume',dict(recovery_token=recovery['recovery_token'],decisions=[]),202)
                done=until(lambda:(r if (r:=call('GET','/runs/'+operation['id']))['terminal'] else None))
                assert done['state']=='succeeded',done
                if args.stream_failure!='timeout':assert not call('GET',path+'/recovery')['resume_required']
                return done

            log=base/'native.log'
            with log.open('wb') as output:
                process=subprocess.Popen([str(args.host.resolve()),str(config),'--','--home',str(base/'home')],cwd=site,
                    env={**os.environ,'USE_WEBVIEW':'0','MDO_PLUGINS_DISABLED':'1'},stdout=output,stderr=subprocess.STDOUT,
                    creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
            def stop_native():
                if process.poll() is None:process.terminate();process.wait(timeout=5)
            lifetime.callback(stop_native)
            wait_ready(port,process)
            call('POST','/account/login',{'identifier':'fixture','password':'fixture-only','remember':args.relogin})
            until(lambda:call('GET','/models')['login_state']=='ready')
            account=call('GET','/account')
            saved=base/'home/data/account/session.bin'
            if args.relogin and account['persistence_available']:
                assert account['remembered'] and saved.is_file()
            session=call('POST','/sessions',{'project_id':'default','model_id':ONLINE,'reasoning_effort':'none','title':'Recovery fixture'},201)
            path='/projects/default/sessions/'+session['id']
            run=call('POST',path+'/runs',{'prompt':'List the workspace once, then summarize.'},202)
            if args.storage_cancel:
                until(lambda:'partial_event_fault=1' in log.read_text(encoding='utf-8',errors='replace'))
                call('DELETE','/runs/'+run['id'])
                done=until(lambda:(r if (r:=call('GET','/runs/'+run['id']))['terminal'] else None))
                assert done['state']=='cancelled',done
                assert RecoveryService.calls==0
                print('PASS stop during persistent storage failure remains cancelled, with no model request')
                return
            if not RecoveryService.first.wait(10):
                print('startup_state',json.dumps(call('GET','/runs/'+run['id'])))
                print(log.read_text(encoding='utf-8',errors='replace')[-7000:])
                raise AssertionError('initial model request did not start')
            if args.ledger_fault:
                RecoveryService.advance.set()
                def current():return call('GET','/runs/'+run['id'])
                live=until(lambda:(r if (r:=current())['terminal'] or r.get('storage_wait') else None))
                assert not live['terminal'],(live['state'],live.get('error_code'),RecoveryService.calls)
                assert RecoveryService.calls==1
                stopping=args.ledger_fault=='stop'
                if stopping:call('DELETE','/runs/'+run['id'])
                done=until(lambda:(r if (r:=current())['terminal'] else None))
                assert done['state']==('cancelled' if stopping else 'succeeded'),done
                assert RecoveryService.calls==(1 if stopping else 2)
                events=session_events(port,'/api/v1'+path)
                assert sum(e['kind']=='tool_done' for e in events)==1
                ledger=json.loads((base/'home/sessions/default'/session['id']/'turn-ledger.json').read_bytes())
                assert ledger['calls']==RecoveryService.calls and ledger['retries']==0,ledger
                assert log.read_text(encoding='utf-8',errors='replace').count('ledger_fault=1')==(1 if stopping else 2)
                print('PASS ledger',args.ledger_fault,'tool once, no unreserved request or duplicate charge')
                return
            if args.stream_failure:
                if args.stream_failure=='timeout':
                    call('POST',path+'/queue',{'id':'e'*32,'text':'Queued follow-up','first':False,'managed':True},201)
                RecoveryService.advance.set()
                def current():return call('GET','/runs/'+run['id'])
                mode=args.stream_failure
                stopping=mode=='stop' and args.retries>0
                correcting=mode in ('repeat','output') and args.retries>0
                automatic=mode in ('network','early','eof','overload','stop') and args.retries>0
                if automatic:
                    live=until(lambda:(r if (r:=current())['terminal'] or
                               r['execution_state'] in ('waiting_response','waiting_network') else None))
                    assert not live['terminal'],(live['state'],live.get('recovery_reason'),RecoveryService.calls)
                    if stopping:call('DELETE','/runs/'+run['id'])
                done=until(lambda:(r if (r:=current())['terminal'] else None))
                events=session_events(port,'/api/v1'+path)
                assert sum(e['kind']=='tool_done' for e in events)==1 and RecoveryService.tool_results==1
                delivered=mode not in ('early','empty','overload','output','malformed')
                assert any(e['kind'] in ('model_text_delta','model_reasoning_delta') and
                           (e.get('text') or '').startswith(('discarded draft','partial reply')) for e in events)==delivered
                waits=[e for e in events if e.get('model_retry_after_ms')]
                retries=min(RecoveryService.stream_drops, args.retries) if automatic else int(correcting)
                expected=2+retries-int(stopping)
                assert RecoveryService.calls==expected,(mode,done['state'],RecoveryService.calls,expected)
                if automatic:
                    assert [e['model_attempts'] for e in waits]==list(range(1,retries+1)),waits
                    assert all(e['model_retry_after_ms']==100<<min(i,5) for i,e in enumerate(waits))
                else:
                    assert not waits,waits
                if stopping:
                    assert done['state']=='cancelled' and not any(e['kind']=='error' for e in events),done
                    assert not any(e['kind']=='model_retry' and not e.get('model_retry_after_ms') for e in events)
                    print('PASS user stop interrupted retry wait before the next request')
                    return
                if retries and retries>=RecoveryService.stream_drops:
                    assert done['state']=='succeeded' and not any(e['kind']=='error' for e in events),done
                else:
                    # No silent dispatch after an exhausted budget. Recheck
                    # the durable recovery token before explicitly continuing.
                    assert done['state'] in ('failed','timed_out') and done['resume_required'],done
                    assert not done['turn_retry_at'] and not done['turn_auto_resumes'],done
                    if mode=='repeat':assert done['recovery_reason']=='repeated_output',done
                    if mode=='timeout':
                        queued=call('GET',path+'/queue')
                        assert len(queued['items'])==1 and queued['paused'],queued
                    RecoveryService.stream_drops=0
                    resume_once()
                    if mode=='timeout':
                        until(lambda:RecoveryService.calls==expected+2 and
                              all(r['terminal'] for r in call('GET','/runs')['items']))
                        queued=call('GET',path+'/queue')
                        assert not queued['paused'] and not queued['items']
                        assert not call('GET',path+'/recovery')['resume_required']
                        latest=session_events(port,'/api/v1'+path)
                        assert sum(e['kind']=='agent_start' and e.get('queue_item_id')=='e'*32 for e in latest)==1
                    else:
                        assert RecoveryService.calls==expected+1
                    assert sum(e['kind']=='tool_done' for e in session_events(port,'/api/v1'+path))==1
                restarts=sum(e['kind']=='model_start' and e['text']=='stream_restart' for e in events)
                if delivered or correcting:assert restarts==retries,(restarts,retries)
                assert done['turn_retries']==retries,(done['turn_retries'],retries)
                print('PASS',mode,done['state'],'requests',RecoveryService.calls,'tool once, retries',retries)
                return
            if args.request_quota:
                def goal_action(action,**fields):
                    _,headers,_=request(port,'GET','/api/v1'+path+'/goal')
                    return call('PUT',path+'/goal',dict(action=action,**fields),etag=headers['etag'])
                goal_action('create',objective='Follow the user turn')
                goal_action('pause')
                goal_action('resume')
                RecoveryService.advance.set()
                for stage in ('waiting_quota_reset','waiting_request_limit'):
                    live=until(lambda:(r if (r:=call('GET','/runs/'+run['id']))['execution_state']==stage else None))
                    assert not live['terminal'] and live['state']=='running',live
                    goal=call('GET',path+'/goal')
                    assert goal['status']=='active' and goal['execution_state']==stage,goal
                    assert not any(goal[k] for k in ('running','resume_pending','round_pending','reason')),goal
                assert goal_action('pause')['execution_state']=='paused'
                done=until(lambda:(r if (r:=call('GET','/runs/'+run['id']))['terminal'] else None))
                assert done['execution_state']=='succeeded',done
                events=session_events(port,'/api/v1'+path)
                waits=[e for e in events if e.get('model_wait_kind') in ('waiting_quota_reset','waiting_request_limit')
                       and e.get('model_retry_after_ms')]
                times=RecoveryService.request_times
                assert done['state']=='succeeded' and len(times)==len(RecoveryService.windows)+2 and RecoveryService.tool_results==1
                assert [e['model_error_kind'] for e in waits]==[code for code,_ in RecoveryService.windows],waits
                for i,(_,hint) in enumerate(RecoveryService.windows,1):
                    ms=hint*1000 if hint else 150
                    assert waits[i-1]['model_retry_after_ms']==ms,waits
                    assert times[i+1]-times[i]>=ms/1000-.01,times
                assert sum(e['kind']=='tool_done' for e in events)==1
                print('PASS request limits recover without token changes, honor Retry-After and retain tool result')
                return
            call('POST','/account/refresh',{})
            assert RecoveryService.renewing.wait(5)
            if args.relogin:
                # Revoke while the first response is held. The next model call
                # must create its pin after the credentials have been cleared.
                RecoveryService.renew.set()
                def expired_account():
                    account=call('GET','/account')
                    return account if account.get('message')=='login_expired' else None
                expired=until(expired_account)
                assert expired['state']=='expired' and not expired['refresh_available'] and 'profile' not in expired,expired
                assert not expired['remembered'] and not saved.exists()
                RecoveryService.advance.set()
                failed=until(lambda:(r if (r:=call('GET','/runs/'+run['id']))['terminal'] else None))
                assert failed['resume_required'] and failed['recovery_action']=='check_account',failed
                assert RecoveryService.calls==1 and RecoveryService.refreshes==1
                call('POST','/account/login',{'identifier':'fixture','password':'fixture-only','remember':False})
                until(lambda:call('GET','/models')['login_state']=='ready')
                assert RecoveryService.calls==1, "new login must not inherit a pending model exchange"
                resume_once()
                assert RecoveryService.calls==2 and RecoveryService.tool_results==1
                assert sum(e['kind']=='tool_done' for e in session_events(port,'/api/v1'+path))==1
                print('PASS revoked credential fenced, same-member sign-in and explicit resume without tool replay')
                return
            else:
                RecoveryService.advance.set()
                time.sleep(.1)
                assert not call('GET','/runs/'+run['id'])['terminal'],'Background renewal interrupted the Agent'
                RecoveryService.renew.set()
            if args.exhausted:
                until(lambda:RecoveryService.refreshes>=args.retries+1)
                until(lambda:any(e.get('model_wait_kind')=='waiting_account' for e in session_events(port,'/api/v1'+path)))
                exhausted=call('GET','/runs/'+run['id'])
                if not exhausted['terminal']:
                    call('DELETE','/runs/'+run['id'])
            try:finished=until(lambda:(r if (r:=call('GET','/runs/'+run['id']))['terminal'] else None))
            except AssertionError:
                print('recovery_state',json.dumps(call('GET','/runs/'+run['id'])))
                print('recovery_account',json.dumps(call('GET','/account')))
                print('recovery_counts',RecoveryService.calls,RecoveryService.refreshes)
                print('recovery_notices',[(e.get('kind'),e.get('model_error_kind'),e.get('model_attempts')) for e in session_events(port,'/api/v1'+path)][-14:])
                raise
            events=session_events(port,'/api/v1'+path)
            retries=[e for e in events if e.get('kind')=='model_retry']
            if args.exhausted:
                assert finished['state'] in ('failed','cancelled') and finished['resume_required'],finished
                if finished['state']=='failed':
                    assert finished['recovery_action']=='check_account' and not finished['turn_retry_at'],(finished['recovery_action'],finished['recovery_reason'],finished['turn_retry_at'])
                assert RecoveryService.refreshes==args.retries+1,RecoveryService.refreshes
                assert retries
                assert sum(e.get('kind')=='error' for e in events)==int(finished['state']=='failed')
                assert sum(e['kind']=='tool_done' for e in events)==1 and RecoveryService.calls<=2
                assert call('GET','/account')['refresh_available']
                proof=dict(passed=True,run=finished['state'],renewals=RecoveryService.refreshes,
                           retry_events=len(retries),continuation_requests=0,refresh_status=args.refresh_status)
                if args.record:args.record.write_text(json.dumps(proof,indent=2)+'\n')
                print(json.dumps(proof));return
            assert finished['state']=='succeeded',finished
            if args.storage_fault:
                assert 'partial_event_fault=1' in log.read_text(encoding='utf-8',errors='replace')
                assert len({e['event_id'] for e in events})==len(events)
                assert sum(e.get('kind')=='agent_start' for e in events)==1
            assert retries and not any(e.get('kind')=='error' for e in events),events
            before=RecoveryService.refreshes
            second=call('POST',path+'/runs',{'prompt':'Confirm completion without using tools again.'},202)
            done=until(lambda:(r if (r:=call('GET','/runs/'+second['id']))['terminal'] else None))
            assert done['state']=='succeeded' and RecoveryService.refreshes==before,done
            assert sum(e.get('kind')=='model_retry' for e in session_events(port,'/api/v1'+path))==len(retries)
            proof=dict(passed=True,first_run=finished['state'],second_run=done['state'],model_calls=RecoveryService.calls,
                       renewals=RecoveryService.refreshes,retry_events=len(retries),completed_tool_results=RecoveryService.tool_results,
                       continuation_requests=0)
            if args.record:args.record.write_text(json.dumps(proof,indent=2)+'\n')
            print(json.dumps(proof))
    finally:
        for e in (RecoveryService.advance,RecoveryService.renew):e.set()
        if process and process.poll() is None:process.terminate();process.wait(timeout=5)
        server.shutdown();server.server_close();worker.join(timeout=3)

if __name__=='__main__':main()

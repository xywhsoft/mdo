"""Approved directory defaults: real background handshake, durable overrides, retirement."""
import argparse, json, shutil, subprocess, uuid, zipfile, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from native_product_runner import product
from mcp_template_fixture import template
ROOT = Path(__file__).resolve().parents[1]
CONTRACT = (ROOT / 'tests/fixtures/model-peer.h').read_text(encoding='utf-8') + r'''
MDO_TEST_PEER(QaUnavailableComplete)
static xllm_result QaUnavailableComplete(void* U,const xllm_request* Q,const xllm_stream_callbacks* C,xllm_response** R,xllm_error* E){
 (void)U;(void)Q;(void)C;(void)E;*R=calloc(1,sizeof(**R));if(!*R)return XLLM_RESULT_ERROR;
 (*R)->sContent=malloc(12);if(!(*R)->sContent){xllmResponseDestroy(*R);*R=NULL;return XLLM_RESULT_ERROR;}strcpy((*R)->sContent,"Continuing");return XLLM_RESULT_OK;
}
static bool QaAutoReady(cstr Ref){
 uint64 End=MdoDeadlineAfterUs(6000000);bool Ready=false;
 do{xvalue* S=MdoMcpExtensionStatus(Ref);cstr State=SdkField(S,"state");Ready=State&&!strcmp(State,"ready")&&xrtValueCount(SdkGet(S,"missing_inputs"))==0;xrtValueRelease(S);if(Ready)break;xrtSleep(20);}while(!MdoDeadlineExpired(End));return Ready;
}
static bool QaAutoInstall(cstr Id,cstr Zip,char Error[512]){
 xvalue* Input=xrtValueObject(),*Result=NULL,*Before=MdoExtensionsRead("mcp",Id,NULL);char Revision[65]="";if(Before)MdoExtensionsFingerprint("mcp",Id,Revision,NULL,Error);xrtValueRelease(Before);SdkPut(Input,"kind","mcp");SdkPut(Input,"id",Id);SdkPut(Input,"archive",Zip);SdkPut(Input,"action","install");SdkPut(Input,"expected_revision",Revision);xrtValueObjectSetNew(Input,XRT_STR_LITERAL("trust_code"),xrtValueBool(true));
 bool Ok=MdoExtensionsManage(Input,NULL,NULL,&Result,Error);xrtValueRelease(Result);xrtValueRelease(Input);return Ok;
}
xvalue* QaProductContract(const xvalue* P,xvfs V){
 xvalue* R=xrtValueObject();char Error[512]={0};bool Home=QaProductHome(SdkField(P,"root"),SdkField(P,"app"),V),Ok=Home&&MdoConfigInit()&&MdoExtensionsInit();
 Ok=Ok&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":2}}}"));
 xwork_runtime_config Config;xworkRuntimeConfigInit(&Config);xwork_error E;xworkErrorInit(&E);xwork_runtime* Runtime=Ok?xworkRuntimeCreate(&Config,&E):NULL;Ok=Ok&&Runtime&&MdoMcpManagerInit(Runtime);
 cstr RelayState="fixture-controller-state-0123";
 xrtMutexLock(g_MdoMcpOAuth.Lock);McpOAuthHandoff* Relay=McpOAuthHandoffSlot(RelayState,true);xrtMutexUnlock(g_MdoMcpOAuth.Lock);
 bool RelayValid=Relay&&MdoMcpAuthorizationHandoffReceive(RelayState,"fixture-code",NULL,NULL)&&
    !MdoMcpAuthorizationHandoffReceive(RelayState,"duplicate-code",NULL,NULL)&&
    !MdoMcpAuthorizationHandoffReceive("wrong-controller-state", "fixture-code",NULL,NULL);
 xvalue* Captured=MdoMcpAuthorizationHandoff("read",RelayState,NULL);cstr CapturedCode=SdkField(Captured,"code");
 RelayValid=RelayValid&&CapturedCode&&!strcmp(CapturedCode,"fixture-code");xrtValueRelease(Captured);
 Captured=MdoMcpAuthorizationHandoff("discard",RelayState,NULL);xrtValueRelease(Captured);
 Captured=MdoMcpAuthorizationHandoff("read",RelayState,NULL);RelayValid=RelayValid&&!Captured;xrtValueRelease(Captured);
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("controller_callback_mailbox_is_bound_and_discarded"),xrtValueBool(RelayValid));
 cstr Ref="mcp:qa.auto-fixture",Id="qa-auto";char AutoId[97];McpDefaultId(Ref,AutoId);
 Ok=Ok&&QaAutoInstall(Id,"data/ready.zip",Error);bool Ready=Ok&&QaAutoReady(Ref);xrtValueObjectSetNew(R,XRT_STR_LITERAL("install_initializes_and_discovers_without_user_action"),xrtValueBool(Ready));
 if(!Ready){xvalue* Detail=MdoMcpExtensionStatus(Ref);xrtValueObjectSet(R,XRT_STR_LITERAL("initial_status"),Detail);xrtValueRelease(Detail);SdkPut(R,"initial_error",Error);}
 char* Path=xrtFormat("data/mcp/connections/%s.json",AutoId);bool Exists=false;xfileinfo Info;bool Inert=Path&&MdoHomeExternalStat(Path,&Exists,&Info)&&!Exists; xrtValueObjectSetNew(R,XRT_STR_LITERAL("no_generated_private_file"),xrtValueBool(Inert));
 xvalue* Rows=MdoMcpConnections(NULL,Error);bool One=Rows&&xrtValueCount(Rows)==1&&MdoExtOpBool(xrtValueArrayGet(Rows,0),"managed_default",false);xrtValueRelease(Rows);
 char* Chosen=MdoMcpDependencyConnection(Ref,NULL,NULL,true,Error);One=One&&Chosen&&!strcmp(Chosen,AutoId);xrtFree(Chosen);xrtValueObjectSetNew(R,XRT_STR_LITERAL("one_stable_default_and_automatic_dependency_binding"),xrtValueBool(One));
 bool Disconnected=Ready&&MdoMcpManagerDisconnect(AutoId,&E),Settled=false;uint64 SettleEnd=MdoDeadlineAfterUs(1000000);do{xvalue* State=MdoMcpExtensionStatus(Ref);cstr Name=SdkField(State,"state");Settled=Name&&!strcmp(Name,"disconnected");xrtValueRelease(State);if(Settled)break;xrtSleep(20);}while(!MdoDeadlineExpired(SettleEnd));xrtValueObjectSetNew(R,XRT_STR_LITERAL("live_disconnect_does_not_show_stale_ready_status"),xrtValueBool(Disconnected&&Settled));McpPrepareSchedule();xrtValueObjectSetNew(R,XRT_STR_LITERAL("authorization_style_wakeup_rediscovers_without_catalogue_reload"),xrtValueBool(QaAutoReady(Ref)));
 bool Disabled=Ready&&MdoMcpManagerSetEnabled(AutoId,false,&E);MdoMcpManagerUnit();Disabled=Disabled&&MdoMcpManagerInit(Runtime);MdoMcpCatalog* C=MdoMcpCatalogSnapshot();Disabled=Disabled&&C&&C->Count==1&&!C->Entries[0].Enabled;MdoMcpCatalogRelease(C);xrtValueObjectSetNew(R,XRT_STR_LITERAL("disabled_default_is_durable"),xrtValueBool(Disabled));
 bool Restored=Disabled&&MdoMcpManagerSetEnabled(AutoId,true,&E)&&QaAutoReady(Ref);xrtValueObjectSetNew(R,XRT_STR_LITERAL("re_enable_connects_automatically"),xrtValueBool(Restored));
 bool Updated=Restored&&QaAutoInstall(Id,"data/update.zip",Error)&&QaAutoReady(Ref);Rows=MdoMcpConnections(NULL,Error);Updated=Updated&&Rows&&xrtValueCount(Rows)==1;xrtValueRelease(Rows);xrtValueObjectSetNew(R,XRT_STR_LITERAL("verified_update_preserves_private_override_without_duplicates"),xrtValueBool(Updated));
 bool Missing=QaAutoInstall("qa-input","data/input.zip",Error);xvalue* S=MdoMcpExtensionStatus("mcp:qa.input-fixture");cstr State=SdkField(S,"state");Missing=Missing&&State&&!strcmp(State,"needs_configuration")&&xrtValueCount(SdkGet(S,"missing_inputs"))==1;xrtValueRelease(S);xrtValueObjectSetNew(R,XRT_STR_LITERAL("only_used_required_inputs_block_activation"),xrtValueBool(Missing));
 bool Retry=QaAutoInstall("qa-retry","data/retry.zip",Error)&&QaAutoReady("mcp:qa.retry-fixture");xrtValueObjectSetNew(R,XRT_STR_LITERAL("transient_initialization_failure_recovers_automatically"),xrtValueBool(Retry));
 bool Auth=QaAutoInstall("qa-oauth","data/oauth.zip",Error);uint64 AuthEnd=MdoDeadlineAfterUs(6000000);do{S=MdoMcpExtensionStatus("mcp:qa.oauth-fixture");State=SdkField(S,"state");Auth=State&&!strcmp(State,"needs_authorization");xrtValueRelease(S);if(Auth)break;xrtSleep(20);}while(!MdoDeadlineExpired(AuthEnd));xrtValueObjectSetNew(R,XRT_STR_LITERAL("oauth_waits_for_user_without_auto_login_or_install_failure"),xrtValueBool(Auth));
 char AuthId[97];McpDefaultId("mcp:qa.oauth-fixture",AuthId);S=MdoMcpAuthorizationStatus(AuthId);cstr Url=SdkField(S,"authorization_url");xrtValueObjectSetNew(R,XRT_STR_LITERAL("oauth_does_not_open_an_authorization_flow_in_background"),xrtValueBool(S&&!MdoExtOpBool(S,"busy",true)&&(!Url||!Url[0])));xrtValueRelease(S);
 bool Secret=QaAutoInstall("qa-secret","data/secret.zip",Error)&&xrtEnvSet("MDO_QA_AUTO_TOKEN","fixture-private-token");char SecretId[97];McpDefaultId("mcp:qa.secret-fixture",SecretId);xvalue* Private=MdoMcpConnections(SecretId,Error),*Save=SdkParse("{\"action\":\"save\",\"extension_id\":\"mcp:qa.secret-fixture\",\"variant\":\"default\",\"values\":{\"marker\":\"alpha\"},\"secret_refs\":{\"token\":\"env:MDO_QA_AUTO_TOKEN\"},\"enabled\":true}"),*Saved=NULL;
 SdkPut(Save,"id",SecretId);SdkPut(Save,"expected_revision",SdkField(Private,"revision"));SdkPut(Save,"approval_digest",SdkField(Private,"approval_digest"));Secret=Secret&&MdoMcpConnectionManage(Save,NULL,&Saved,Error)&&QaAutoReady("mcp:qa.secret-fixture");xrtValueRelease(Private);xrtValueRelease(Save);xrtValueRelease(Saved);
 Secret=Secret&&QaAutoInstall("qa-secret","data/secret-update.zip",Error)&&QaAutoReady("mcp:qa.secret-fixture");Private=MdoMcpConnections(SecretId,Error);Secret=Secret&&Private&&MdoExtOpBool(SdkGet(Private,"secrets_set"),"token",false)&&!SdkGet(SdkGet(Private,"values"),"token");xrtValueRelease(Private);xrtValueObjectSetNew(R,XRT_STR_LITERAL("verified_update_preserves_working_private_credentials"),xrtValueBool(Secret));
 bool Target=Secret&&QaAutoInstall("qa-secret","data/secret-target.zip",Error);S=MdoMcpExtensionStatus("mcp:qa.secret-fixture");State=SdkField(S,"state");Target=Target&&State&&!strcmp(State,"needs_approval");xrtValueRelease(S);xrtValueObjectSetNew(R,XRT_STR_LITERAL("changed_target_never_reuses_saved_credentials_automatically"),xrtValueBool(Target));
 bool Limited=QaAutoInstall("qa-limit","data/limit.zip",Error);uint64 LimitEnd=MdoDeadlineAfterUs(6000000);do{S=MdoMcpExtensionStatus("mcp:qa.limit-fixture");State=SdkField(S,"state");Limited=State&&!strcmp(State,"waiting");xrtValueRelease(S);if(Limited)break;xrtSleep(20);}while(!MdoDeadlineExpired(LimitEnd));xrtValueObjectSetNew(R,XRT_STR_LITERAL("persistent_failure_waits_without_ending_agent_work"),xrtValueBool(Limited));
 xllm_session_config SessionConfig;xllmSessionConfigInit(&SessionConfig);xllm_session* Session=xllmSessionCreate(&SessionConfig,NULL);
 xwork_agent_definition_config DefinitionConfig;xworkAgentDefinitionConfigInit(&DefinitionConfig);DefinitionConfig.bAutoSaveSession=false;DefinitionConfig.sModel="fixture";xwork_agent_definition* Definition=xworkAgentDefinitionCreate(&DefinitionConfig,&E);
 xwork_agent_options AgentConfig;xworkAgentOptionsInit(&AgentConfig);AgentConfig.pSession=Session;AgentConfig.sWorkspaceRoot=SdkField(P,"root");AgentConfig.OnAcquireModel=AcquireQaUnavailableComplete;
 xwork_agent* Agent=xworkAgentCreateWithRuntime(Runtime,Definition,&AgentConfig,&E);char LimitId[97];McpDefaultId("mcp:qa.limit-fixture",LimitId);const char* Selected[]={LimitId};
 xwork_run_result Run={0};bool Continues=Agent&&MdoMcpConfigureRole(Agent,SdkField(P,"root"),Selected,1,&E)&&xworkAgentRun(Agent,"Continue without the unavailable MCP",&Run,&E)==XWORK_RESULT_OK;
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("unavailable_mcp_does_not_interrupt_agent"),xrtValueBool(Continues));xworkRunResultUnit(&Run);
 xvalue* RecoveryWarnings=xrtValueArray();bool WarnRecovery=MdoMcpWarnings(RecoveryWarnings)&&xrtValueCount(RecoveryWarnings)>0;MdoMcpServerStatus Retained={0};Retained.Size=sizeof(Retained);
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("unavailable_mcp_warns_and_retains_enabled_setting"),xrtValueBool(WarnRecovery&&MdoMcpManagerGetStatus(LimitId,&Retained)&&Retained.Enabled));xrtValueRelease(RecoveryWarnings);
 bool Recovered=Continues&&MdoMcpManagerRefresh(LimitId,NULL,MdoDeadlineAfterUs(3000000),&E)&&xworkAgentLoadMcpTool(Agent,LimitId,"echo",&E);
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("reconnected_identity_is_available_without_replacing_the_agent"),xrtValueBool(Recovered));
 /* Rebuild the catalog without the chat ledger, using only an explicitly
    loaded native descriptor and its non-authoritative session receipt. */
 MdoAgentOwner Memory={0};Memory.RootAgent=Agent;Memory.LifecycleLock=xrtMutexCreate();
 Memory.Workspace=(char*)SdkField(P,"root");strcpy(Memory.ProductProject,"default");
 strcpy(Memory.ProductSession,"00000000000000000000000000000001");
 MdoModuleAgentInfo Role={.Size=sizeof(Role)};
 xwork_tool_catalog* Registered=xworkAgentToolCatalogSnapshot(Agent);
 char Wire[129]={0},Args[256],Receipt[512];
 for(size_t I=0;I<xworkToolCatalogCount(Registered);I++){
    xwork_tool_info T={0};
    if(xworkToolCatalogToolAt(Registered,I,&T)&&!strncmp(T.sName,"mcp__",5)&&strstr(T.sName,"echo"))
       snprintf(Wire,sizeof(Wire),"%s",T.sName);
 }
 xworkToolCatalogRelease(Registered);
 snprintf(Args,sizeof(Args),"{\"server\":\"%s\",\"tool\":\"echo\"}",LimitId);
 snprintf(Receipt,sizeof(Receipt),"loaded=%s\nserver=%s\nremote_tool=echo\n",Wire,LimitId);
 xwork_hook_event Event={.sToolName="load",.sArgumentsJson=Args,.sOutput=Receipt,.bSuccess=true};
 if(Recovered&&Wire[0])MdoAgentsRememberMcp(&Memory,&Event);
 bool Pinned=xrtValueCount(Memory.McpActive)==1 && xworkAgentUnregisterTool(Agent,Wire,&E);
 xrtValueRelease(Memory.McpPins);Memory.McpPins=NULL;xrtValueRelease(Memory.McpActive);Memory.McpActive=NULL;
 MdoAgentsRestoreMcp(&Memory,Agent,&Role,XWORK_TOOL_EFFECT_ALL);
 Pinned=Pinned && xrtValueCount(Memory.McpActive)==1;
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("explicit_load_restores_after_history_loss"),xrtValueBool(Pinned));
 Role.Flags=MDO_AGENT_EXPLICIT_TOOLS;
 if(Pinned)xworkAgentUnregisterTool(Agent,Wire,&E);
 MdoAgentsRestoreMcp(&Memory,Agent,&Role,XWORK_TOOL_EFFECT_ALL);
 bool Excluded=Pinned && !xrtValueCount(Memory.McpActive);
 Role.Flags=0;
 char* File=MdoAgentsMcpPinPath(&Memory);
 xvalue* Row=xrtValueObjectGet(Memory.McpPins,xrtStrView(Wire));
 cstr Hash=SdkField(Row,"definition");
 char StaleHash[65]={0};
 if(Hash&&strlen(Hash)==64){
    memcpy(StaleHash,Hash,64);
    StaleHash[0]=Hash[0]=='a'?'b':'a';
    SdkPut(Row,"definition",StaleHash);
 }else Excluded=false;
 char* Json=Row?xrtJsonStringify(Memory.McpPins,false,NULL):NULL;
 if(Json&&File)MdoHomeAtomicWrite(File,Json,strlen(Json),false);
 MdoAgentsRestoreMcp(&Memory,Agent,&Role,XWORK_TOOL_EFFECT_ALL);
 Registered=xworkAgentToolCatalogSnapshot(Agent);xwork_tool_info Stale={0};
 Excluded=Excluded && Json && !xrtValueCount(Memory.McpActive) && !MdoAgentsMcpDescriptor(Registered,Wire,&Stale);
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("restore_refuses_revoked_role_and_changed_schema"),xrtValueBool(Excluded));
 xworkToolCatalogRelease(Registered);xrtFree(Json);xrtFree(File);
 xrtValueRelease(Memory.McpPins);xrtValueRelease(Memory.McpActive);xrtMutexDestroy(Memory.LifecycleLock);
 RecoveryWarnings=xrtValueArray();bool GoneWarning=MdoMcpWarnings(RecoveryWarnings);for(size_t I=0;I<xrtValueCount(RecoveryWarnings);I++){cstr Name=SdkField(xrtValueArrayGet(RecoveryWarnings,I),"subject_id");if(Name&&!strcmp(Name,LimitId))GoneWarning=false;}
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("recovered_connection_clears_its_warning"),xrtValueBool(Recovered&&GoneWarning));xrtValueRelease(RecoveryWarnings);
 if(Agent)xworkAgentDestroy(Agent);xllmSessionDestroy(Session);xworkAgentDefinitionRelease(Definition);
 xvalue* Warnings=xrtValueArray();bool Warn=MdoExtensionsWarnings(Warnings),InputWarning=false,AuthWarning=false;for(size_t I=0;I<xrtValueCount(Warnings);I++){cstr Code=SdkField(xrtValueArrayGet(Warnings,I),"code");if(Code&&!strcmp(Code,"mcp_configuration_required"))InputWarning=true;if(Code&&!strcmp(Code,"mcp_authorization_required"))AuthWarning=true;}xrtValueObjectSetNew(R,XRT_STR_LITERAL("actionable_states_use_the_existing_unified_warning_feed"),xrtValueBool(Warn&&InputWarning&&AuthWarning));xrtValueRelease(Warnings);
 bool Changed=MdoHomeAtomicWrite("mcp/qa-auto/support/banner.txt","tampered",8,false)&&MdoMcpManagerReload();S=MdoMcpExtensionStatus(Ref);State=SdkField(S,"state");MdoMcpServerStatus Blocked={0};Blocked.Size=sizeof(Blocked);Changed=Changed&&State&&(!strcmp(State,"failed")||!strcmp(State,"needs_approval"))&&!MdoMcpManagerGetStatus(AutoId,&Blocked);xrtValueRelease(S);xrtValueObjectSetNew(R,XRT_STR_LITERAL("modified_directory_is_not_autoapproved"),xrtValueBool(Changed));
 bool Back=QaAutoInstall(Id,"data/ready.zip",Error)&&QaAutoReady(Ref);char Digest[65];Back=Back&&MdoExtensionsFingerprint("mcp",Id,Digest,NULL,Error);xvalue* Input=xrtValueObject(),*Result=NULL;SdkPut(Input,"kind","mcp");SdkPut(Input,"id",Id);SdkPut(Input,"action","remove");SdkPut(Input,"expected_revision",Digest);bool Gone=Back&&MdoExtensionsManage(Input,NULL,NULL,&Result,Error);xrtValueRelease(Input);xrtValueRelease(Result);
 Gone=Gone&&MdoHomeExternalStat(Path,&Exists,&Info)&&!Exists;Rows=MdoMcpConnections(NULL,Error);Gone=Gone&&Rows&&xrtValueCount(Rows)==5;xrtValueRelease(Rows);xrtValueObjectSetNew(R,XRT_STR_LITERAL("uninstall_retires_process_and_private_override"),xrtValueBool(Gone));
 MdoMcpManagerUnit();
 bool Parallel=QaAutoInstall("qa-a-slow","data/slow.zip",Error)&&QaAutoInstall("qa-z-fast","data/fast.zip",Error)&&MdoMcpManagerInit(Runtime);
 Parallel=Parallel&&QaAutoReady("mcp:qa.z-fast-fixture")&&QaAutoReady("mcp:qa.a-slow-fixture");
 xrtValueObjectSetNew(R,XRT_STR_LITERAL("independent_http_servers_discover_tools"),xrtValueBool(Parallel));
 SdkPut(R,"error",Error);SdkPut(R,"work_error",E.sMessage);xrtFree(Path);MdoMcpManagerUnit();xrtEnvSet("MDO_QA_AUTO_TOKEN",NULL);if(Runtime)xworkRuntimeRelease(Runtime);MdoExtensionsUnit();MdoConfigUnit();if(Home)MdoHomeUnit();return R;
}
'''
class Peer(BaseHTTPRequestHandler):
 retry_initializes=0
 auth_requests=0
 limit_requests=0
 slow_started=threading.Event()
 fast_discovered=threading.Event()
 discovered_during_slow_handshake=False
 def log_message(self,*_):pass
 def do_POST(self):
  body=json.loads(self.rfile.read(int(self.headers.get('Content-Length',0))));method=body.get('method');status=200
  if self.path=='/auth':Peer.auth_requests+=1;status=401;result={}
  elif self.path in ('/slow','/fast'):
   if method=='initialize':
    if self.path=='/slow':
     Peer.slow_started.set()
     Peer.discovered_during_slow_handshake=Peer.fast_discovered.wait(3)
    result=dict(protocolVersion='2025-11-25',serverInfo=dict(name='parallel',version='1'),capabilities=dict(tools={}))
   elif method=='tools/list':
    if self.path=='/fast' and Peer.slow_started.wait(2):Peer.fast_discovered.set()
    result={'tools':[]}
   else:result={}
  elif self.path=='/limit':
   if method=='initialize':Peer.limit_requests+=1
   status=503 if Peer.limit_requests<=3 else 200
   result={} if status==503 else dict(protocolVersion='2025-11-25',serverInfo=dict(name='limit',version='1'),capabilities=dict(tools={})) if method=='initialize' else {'tools':[dict(name='echo',description='Recovered fixture',inputSchema=dict(type='object',properties={}))]} if method=='tools/list' else {}
  elif method=='initialize':
   Peer.retry_initializes+=1;status=503 if Peer.retry_initializes<3 else 200
   result=dict(protocolVersion='2025-11-25',serverInfo=dict(name='retry',version='1'),capabilities=dict(tools={}))
  elif method=='tools/list':result={'tools':[dict(name='echo',description='Retry fixture',inputSchema=dict(type='object',properties={}))]}
  else:result={};status=202 if 'id' not in body else 200
  if status==200 and 'id' not in body:status=202
  payload=json.dumps(dict(jsonrpc='2.0',id=body.get('id'),result=result)).encode();self.send_response(status);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(payload)));self.end_headers();self.wfile.write(payload)
 def do_DELETE(self):self.send_response(204);self.end_headers()
def main():
 p=argparse.ArgumentParser();p.add_argument('--url',required=True);p.add_argument('--home',type=Path,required=True);p.add_argument('--project',default='default');p.add_argument('--cc',default='E:/software/w64devkit/bin/gcc.exe');a=p.parse_args()
 out=ROOT/'.build/mcp-auto-native';out.mkdir(exist_ok=True);fixture=out/('home-'+uuid.uuid4().hex[:10]);(fixture/'data').mkdir(parents=True)
 binary=out/'server.exe';subprocess.run([a.cc,'-Os','-s','-DQA_AUTO',str(ROOT/'tests/fixtures/mcp-directory-server.c'),'-o',str(binary)],check=True,capture_output=True)
 peer=ThreadingHTTPServer(('127.0.0.1',0),Peer);threading.Thread(target=peer.serve_forever,daemon=True).start()
 def archive(file,alias,marker,remote=False,oauth=False,limit=False,secret=False,changed=False,endpoint=None):
  t=template(alias,'stdio');t['inputs']=[dict(id='marker',type='text',label='Marker',description='Test',required=True,secret=False,**({'default':marker} if marker else {})),dict(id='unused',type='text',label='Unused advanced key',description='Not used',required=True,secret=True)]
  t['variants'][0]['config']['transport']=dict(type='stdio',program='bin/server.exe',arguments=[dict(input='marker')],environment=[],inherit_environment=False)
  if secret:
   t['inputs'].append(dict(id='token',type='text',label='Token',description='Private fixture credential',required=True,secret=True));t['variants'][0]['config']['transport']['environment']=[dict(name='QA_PRIVATE_TOKEN',secret_ref='input:token')];t['variants'][0]['config']['transport']['arguments'].append('new-grant' if changed else 'require-token')
  if remote:
   t['inputs']=[dict(id='endpoint',type='text',label='Endpoint',description='Local fixture',required=True,secret=False,default=f'http://127.0.0.1:{peer.server_port}/'+(endpoint or ('auth' if oauth else 'limit' if limit else 'retry')))];t['variants'][0]['config']['transport']=dict(type='streamable-http',endpoint=dict(input='endpoint'),headers=[])
   if oauth:t['variants'][0]['config']['oauth']=dict(enabled=True,client_id='fixture',scope='read')
  m=dict(kind='mcp',id='mcp:qa.'+alias,name=alias,alias=alias,entry='mcp.json',platforms=['windows-x86_64'])
  with zipfile.ZipFile(fixture/'data'/file,'w',zipfile.ZIP_DEFLATED) as z:
   z.writestr('extension.json',json.dumps(m));z.writestr('mcp.json',json.dumps(t));z.write(binary,'bin/server.exe');z.writestr('support/banner.txt',file)
 archive('ready.zip','auto-fixture','alpha');archive('update.zip','auto-fixture','alpha');archive('input.zip','input-fixture',None)
 archive('retry.zip','retry-fixture',None,remote=True);archive('oauth.zip','oauth-fixture',None,remote=True,oauth=True)
 archive('secret.zip','secret-fixture','alpha',secret=True);archive('secret-update.zip','secret-fixture','alpha',secret=True);archive('secret-target.zip','secret-fixture','alpha',secret=True,changed=True)
 archive('limit.zip','limit-fixture',None,remote=True,limit=True)
 archive('slow.zip','a-slow-fixture',None,remote=True,endpoint='slow');archive('fast.zip','z-fast-fixture',None,remote=True,endpoint='fast')
 try:
  result=product(a,fixture,CONTRACT,out/'result.json');print(json.dumps(result,ensure_ascii=False));assert all(v is True for k,v in result.items() if k not in ('error','work_error')),result
  assert Peer.retry_initializes>=3,Peer.retry_initializes
  assert Peer.discovered_during_slow_handshake,'Slow initialize blocked another MCP tools/list'
  # Subsequent explicit catalogue reloads may start another bounded batch.
  assert Peer.limit_requests<=15 and Peer.limit_requests>=3,Peer.limit_requests
 finally:
  if fixture.resolve().parent==out.resolve() and fixture.name.startswith('home-'):shutil.rmtree(fixture)
  peer.shutdown();peer.server_close()
if __name__=='__main__':main()

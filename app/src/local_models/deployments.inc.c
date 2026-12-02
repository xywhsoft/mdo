static bool LmConfigValid(const xvalue* C){
 int64 Gpu=0;bool B=false;
 if(!LmFields(C,"context_tokens max_output_tokens output_tokens parallel gpu_layers threads reasoning_mode auto_start auto_start_on_use idle_seconds allow_uncertain_resources")||
 !LmNumber(C,"context_tokens",512,1048576)||!LmNumber(C,"max_output_tokens",1,1048575)||!LmNumber(C,"output_tokens",1,1048575)||!LmNumber(C,"parallel",1,64)||!LmNumber(C,"threads",0,256)||
 !MdoExtensionNumber(C,"gpu_layers",&Gpu)||Gpu< -1||Gpu>100000||!LmOneOf(LmStr(C,"reasoning_mode"),"default off on")||!LmNumber(C,"idle_seconds",0,604800))return false;
 if(LmUInt(C,"max_output_tokens")>=LmUInt(C,"context_tokens")||LmUInt(C,"output_tokens")>LmUInt(C,"max_output_tokens"))return false;
 if(LmGet(C,"allow_uncertain_resources")&&!xrtValueGetBool(LmGet(C,"allow_uncertain_resources"),&B))return false;
 return xrtValueGetBool(LmGet(C,"auto_start"),&B)&&xrtValueGetBool(LmGet(C,"auto_start_on_use"),&B);
}
static bool LmDeploymentValid(const xvalue* D){
 const xvalue* R=LmGet(D,"runtime");cstr Kind=MdoExtensionRefKind(LmStr(R,"ref"));
 return LmFields(D,"id name installation revision runtime config capabilities requirements profile_id fingerprint verification previous")&&LmXid(LmStr(D,"id"))&&LmText(D,"name",240)&&LmXid(LmStr(D,"installation"))&&LmUInt(D,"revision")&&LmHex(LmStr(D,"fingerprint"),64)&&
 LmFields(R,"ref version_id sha256 engine backend platform build min_os cpu_features min_driver")&&Kind&&!strcmp(Kind,"external-tools")&&LmXid(LmStr(R,"version_id"))&&LmHex(LmStr(R,"sha256"),64)&&LmOneOf(LmStr(R,"engine"),"llama.cpp strata")&&MdoExtensionPlatform(LmStr(R,"platform"))&&
 LmOneOf(LmStr(R,"backend"),"cpu cuda vulkan metal rocm sycl")&&LmConfigValid(LmGet(D,"config"))&&LmStrings(LmGet(D,"capabilities"),1,8,"text tools vision reasoning");
}
static xvalue* LmDeployment(cstr Id){if(!g_Lm.Lock||!LmXid(Id))return NULL;xrtMutexLock(g_Lm.Lock);const xvalue* V=LmGet(LmGet(g_Lm.State,"deployments"),Id);xvalue* D=V?xrtValueClone(V):NULL;xrtMutexUnlock(g_Lm.Lock);return D;}
static bool LmDeploymentFingerprint(xvalue* D,const xvalue* J){
 xvalue* Binding=xrtValueArray(),*Config=xrtValueClone(LmGet(D,"config"));
 if(Config){xrtValueObjectRemove(Config,XRT_STR_LITERAL("allow_uncertain_resources"));xrtValueObjectRemove(Config,XRT_STR_LITERAL("auto_start"));xrtValueObjectRemove(Config,XRT_STR_LITERAL("auto_start_on_use"));xrtValueObjectRemove(Config,XRT_STR_LITERAL("idle_seconds"));}
 bool Ok=Binding&&Config&&xrtValueArrayAppend(Binding,Config)&&xrtValueArrayAppend(Binding,LmGet(D,"runtime"))&&xrtValueArrayAppend(Binding,LmGet(J,"assets"))&&xrtValueArrayAppend(Binding,LmGet(D,"capabilities"));
 char Hash[65];char* Json=Ok?xrtJsonStringify(Binding,false,NULL):NULL;Ok=Json&&MdoExtensionHash(Json,Hash)&&LmPut(D,"fingerprint",Hash);xrtFree(Json);xrtValueRelease(Binding);xrtValueRelease(Config);return Ok;
}
static xvalue* LmDefaultConfig(const xvalue* Profile){
 xvalue* C=xrtValueObject();const cstr Fields[]={"context_tokens","max_output_tokens","output_tokens","parallel","gpu_layers"};
 for(size_t I=0;C&&I<5;I++){const xvalue* V=LmGet(Profile,Fields[I]);if(V)xrtValueObjectSet(C,xrtStrView(Fields[I]),V);}
 if(!Profile){xrtValueObjectSetNew(C,XRT_STR_LITERAL("context_tokens"),xrtValueUInt(8192));xrtValueObjectSetNew(C,XRT_STR_LITERAL("max_output_tokens"),xrtValueUInt(2048));xrtValueObjectSetNew(C,XRT_STR_LITERAL("output_tokens"),xrtValueUInt(1024));xrtValueObjectSetNew(C,XRT_STR_LITERAL("parallel"),xrtValueUInt(1));xrtValueObjectSetNew(C,XRT_STR_LITERAL("gpu_layers"),xrtValueInt(0));}
 xrtValueObjectSetNew(C,XRT_STR_LITERAL("threads"),xrtValueUInt(0));xrtValueObjectSetNew(C,XRT_STR_LITERAL("auto_start"),xrtValueBool(false));xrtValueObjectSetNew(C,XRT_STR_LITERAL("auto_start_on_use"),xrtValueBool(false));xrtValueObjectSetNew(C,XRT_STR_LITERAL("allow_uncertain_resources"),xrtValueBool(false));xrtValueObjectSetNew(C,XRT_STR_LITERAL("idle_seconds"),xrtValueUInt(0));LmPut(C,"reasoning_mode",Profile&&LmOneOf(LmStr(LmGet(Profile,"reasoning"),"kind"),"none toggle")?"off":"default");return C;
}
static bool LmDeploymentBusy(cstr Id);
static bool LmDeploymentClearViews(const xvalue* D,char E[512]);
static xvalue* LmImportedCapabilities(const xvalue* Job){
 return xrtJsonParse(xrtStrView(LmStr(Job,"projector_path")[0]?"[\"text\",\"vision\"]":"[\"text\"]"));
}
static bool LmRuntimeSupported(cstr Engine,cstr Backend,cstr Platform){
 cstr Device=MdoExtensionRuntimePlatform();
 if(strcmp(Engine,"llama.cpp")||(strcmp(Platform,Device)&&
    (strcmp(Platform,"linux-x86_64")||strncmp(Device,"linux-x86_64-",13))))return false;
 if(!strcmp(Backend,"metal"))return !strncmp(Platform,"macos-",6);
 return LmOneOf(Backend,"cpu cuda vulkan");
}
static bool LmRuntimeLooksCompatible(const xvalue* Row){
 const xvalue* Receipt=LmGet(Row,"installation");
 cstr Ref=LmStr(Row,"id");
 cstr Kind=MdoExtensionRefKind(Ref);
 if(!Kind||strcmp(Kind,"external-tools")||!LmXid(LmStr(Receipt,"version_id"))||
    !LmHex(LmStr(Receipt,"sha256"),64))return false;
 char* Entry=xrtFormat("%s/%s",LmStr(Row,"root"),LmStr(Row,"entry"));
 char* Text=Entry?MdoExtensionRead(Entry,true,262144,NULL):NULL;
 xvalue* Tool=Text?xrtJsonParse(xrtStrView(Text)):NULL;
 cstr Program=LmStr(Tool,"program"),File=strrchr(Program,'/');
 File=File?File+1:Program;
 bool Ok=!strcmp(File,"llama-server")||!strcmp(File,"llama-server.exe");
 xrtValueRelease(Tool);xrtFree(Text);xrtFree(Entry);
 return Ok;
}
static xvalue* LmImportedRuntime(const xvalue* Input,char E[512]){
 cstr Ref=LmStr(Input,"runtime_ref"),Backend=LmStr(Input,"backend"),Platform=MdoExtensionRuntimePlatform();
 if(!Backend[0])Backend="cpu";
 if(!LmRuntimeSupported("llama.cpp",Backend,Platform)){LmFail(E,"This backend is unavailable on the target device");return NULL;}
 xvalue* Meta=MdoExtensionsResolve(Ref,E),*Runtime=NULL;
 if(LmRuntimeLooksCompatible(Meta)){
  const xvalue* Receipt=LmGet(Meta,"installation");
  Runtime=xrtValueObject();
  if(!Runtime||!LmPut(Runtime,"ref",Ref)||!LmPut(Runtime,"version_id",LmStr(Receipt,"version_id"))||
     !LmPut(Runtime,"sha256",LmStr(Receipt,"sha256"))||!LmPut(Runtime,"engine","llama.cpp")||
     !LmPut(Runtime,"backend",Backend)||!LmPut(Runtime,"platform",Platform)||!LmPut(Runtime,"build",LmStr(Meta,"version"))){
   xrtValueRelease(Runtime);Runtime=NULL;
  }
 }
 xrtValueRelease(Meta);
 if(!Runtime&&!E[0])LmFail(E,"Select a compatible installed llama.cpp server");
 return Runtime;
}
static bool LmPreserveDeploymentPreferences(xvalue* Config,const xvalue* Current,const xvalue* OldProfile){
 xvalue* Defaults=LmDefaultConfig(OldProfile);
 bool Ok=Defaults!=NULL;
 for(size_t I=0;Ok&&I<xrtValueCount(Current);I++){
  xstrview Key={0};const xvalue* V=xrtValueObjectAt(Current,I,&Key);
  bool Preference=LmOneOf(Key.Data,"auto_start auto_start_on_use idle_seconds allow_uncertain_resources threads");
  if(Preference||!xrtValueEqual(V,xrtValueObjectGet(Defaults,Key)))Ok=xrtValueObjectSet(Config,Key,V);
 }
 xrtValueRelease(Defaults);return Ok;
}
static bool LmDeploymentCommand(const xvalue* Input,xvalue** Result,char E[512]){
 bool Create=!strcmp(LmStr(Input,"action"),"deployment_create"),Switch=!strcmp(LmStr(Input,"action"),"deployment_switch");cstr Id=LmStr(Input,"id");xvalue* D=Create?xrtValueObject():LmDeployment(Id);xvalue* J=NULL;char* NewId=Create?xrtXidMakeString():NULL;bool Ok=D!=NULL;
 bool Reuse=false;
 if(Create&&xrtValueGetBool(LmGet(Input,"reuse"),&Reuse)&&Reuse){
  xrtMutexLock(g_Lm.Lock);
  const xvalue* Items=LmGet(g_Lm.State,"deployments");
  for(size_t I=0;I<xrtValueCount(Items);I++){
   const xvalue* Row=xrtValueObjectAt(Items,I,NULL);
   if(!strcmp(LmStr(Row,"installation"),LmStr(Input,"installation"))){*Result=xrtValueClone(Row);break;}
  }
  xrtMutexUnlock(g_Lm.Lock);
  if(*Result){xrtValueRelease(D);xrtFree(NewId);return true;}
 }
 if(Switch&&(!D||LmUInt(Input,"deployment_revision")!=LmUInt(D,"revision")||LmDeploymentBusy(Id)))Ok=LmFail(E,"Stop the deployment and reload its latest configuration before switching");
 uint64 Revision=Create?1:LmUInt(D,"revision");
 if(Create||Switch){if(Create)Id=NewId;J=LmJob(LmStr(Input,"installation"));const xvalue* Plan=LmGet(J,"plan"),*P=LmGet(Plan,"profile"),*Doc=LmGet(Plan,"document"),*Runtime=LmFind(LmGet(Doc,"runtimes"),LmStr(P,"runtime"));xvalue* R=Runtime?xrtValueClone(Runtime):NULL;
  if(!R&&!P)R=LmImportedRuntime(Input,E);
  Ok=Ok&&R&&LmRuntimeSupported(LmStr(R,"engine"),LmStr(R,"backend"),LmStr(R,"platform"));
  if(R)xrtValueObjectRemove(R,XRT_STR_LITERAL("id"));
  xvalue* C=LmDefaultConfig(P),*Caps=P?xrtValueClone(LmGet(P,"capabilities")):LmImportedCapabilities(J);
  if(Switch){
   xvalue* PreviousJob=LmJob(LmStr(D,"installation"));
   Ok=Ok&&C&&PreviousJob&&LmPreserveDeploymentPreferences(C,LmGet(D,"config"),LmGet(LmGet(PreviousJob,"plan"),"profile"));
   xrtValueRelease(PreviousJob);
  }
  Ok=Ok&&Id&&J&&!strcmp(LmStr(J,"state"),"installed")&&LmPut(D,"id",Id)&&LmPut(D,"installation",LmStr(J,"id"))&&LmPut(D,"name",LmStr(Input,"name")[0]?LmStr(Input,"name"):LmStr(J,"name"))&&xrtValueObjectSetNew(D,XRT_STR_LITERAL("revision"),xrtValueUInt(Revision))&&xrtValueObjectSet(D,XRT_STR_LITERAL("runtime"),R)&&xrtValueObjectSet(D,XRT_STR_LITERAL("config"),C)&&xrtValueObjectSet(D,XRT_STR_LITERAL("capabilities"),Caps);
  if(Switch){xvalue* Old=LmDeployment(Id),*OldJob=Old?LmJob(LmStr(Old,"installation")):NULL;const xvalue* OldRecipe=LmGet(LmGet(OldJob,"plan"),"recipe"),*NewRecipe=LmGet(Plan,"recipe");Ok=Ok&&OldRecipe&&NewRecipe&&!strcmp(LmStr(OldRecipe,"id"),LmStr(NewRecipe,"id"));xrtValueRelease(Old);xrtValueRelease(OldJob);xrtValueObjectRemove(D,XRT_STR_LITERAL("verification"));}
  if(P){Ok=Ok&&xrtValueObjectSet(D,XRT_STR_LITERAL("requirements"),LmGet(P,"requirements"))&&LmPut(D,"profile_id",LmStr(P,"id"));}xrtValueRelease(R);xrtValueRelease(C);xrtValueRelease(Caps);
 }else{
  J=D?LmJob(LmStr(D,"installation")):NULL;
  if(!LmXid(Id)||!D||LmUInt(Input,"deployment_revision")!=LmUInt(D,"revision")||LmDeploymentBusy(Id))
   Ok=LmFail(E,"Stop the deployment and reload its latest configuration before editing it");
  if(Ok&&LmGet(Input,"runtime_ref")){
   if(LmGet(J,"plan"))Ok=LmFail(E,"The runtime for a store installation is fixed by its profile");
   else{
    xvalue* R=LmImportedRuntime(Input,E);
    Ok=R&&xrtValueObjectSet(D,XRT_STR_LITERAL("runtime"),R);
    xrtValueRelease(R);
   }
  }
 }
 const xvalue* Config=LmGet(Input,"config"),*Caps=LmGet(Input,"capabilities");
 if(Ok&&Config)Ok=xrtValueObjectSet(D,XRT_STR_LITERAL("config"),Config);
 if(Ok&&Caps)Ok=xrtValueObjectSet(D,XRT_STR_LITERAL("capabilities"),Caps);
 if(Ok&&!Create){xvalue* Previous=LmDeployment(Id);if(Previous){Ok=LmDeploymentClearViews(Previous,E);xrtValueObjectRemove(Previous,XRT_STR_LITERAL("previous"));xrtValueObjectSet(D,XRT_STR_LITERAL("previous"),Previous);}xrtValueRelease(Previous);xrtValueObjectSetNew(D,XRT_STR_LITERAL("revision"),xrtValueUInt(LmUInt(D,"revision")+1));if(LmStr(Input,"name")[0])Ok=LmPut(D,"name",LmStr(Input,"name"));}
 if(Ok)Ok=J&&LmDeploymentFingerprint(D,J)&&LmDeploymentValid(D);
 if(Ok&&!Create){const xvalue* V=LmGet(D,"verification");if(V&&strcmp(LmStr(V,"fingerprint"),LmStr(D,"fingerprint")))xrtValueObjectRemove(D,XRT_STR_LITERAL("verification"));}
 if(Ok){xrtMutexLock(g_Lm.Lock);xvalue* Before=xrtValueClone(g_Lm.State),*Items=xrtValueObjectEdit(g_Lm.State,XRT_STR_LITERAL("deployments"));Ok=Before&&Items&&(!Create||xrtValueCount(Items)<LM_LIMIT)&&xrtValueObjectSet(Items,xrtStrView(Id),D);Ok=LmCommit(Before,Ok);xrtMutexUnlock(g_Lm.Lock);}
 if(Ok)*Result=xrtValueClone(D);else if(!E[0])LmFail(E,"The deployment needs an installed model, a pinned runtime and valid context/output settings");xrtValueRelease(D);xrtValueRelease(J);xrtFree(NewId);return Ok;
}

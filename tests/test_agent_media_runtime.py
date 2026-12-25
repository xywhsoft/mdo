"""Immutable media history and interrupted image-tool recovery, offline."""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
from pathlib import Path
import tempfile

from test_agent_runtime import ROOT, PROBE_SOURCE, run_probe, write_site


PROBE = PROBE_SOURCE.split("typedef struct ProbeOwner")[0] + r'''
static bool MediaSave(xllm_session* S,cstr Path,xllm_error* E){char* Native=MdoHomeExternalPath(Path);bool Ok=Native&&xllmSessionSave(S,Native,E);xrtFree(Native);return Ok;}
static xllm_session* MediaLoad(cstr Path,xllm_error* E){char* Native=MdoHomeExternalPath(Path);xllm_session* S=Native?xllmSessionLoad(Native,E):NULL;xrtFree(Native);return S;}
static bool MediaExists(cstr Path){xfile F=MdoHomeOpenRead(Path);bool Exists=F!=NULL;xrtClose(F);xrtClearError();return Exists;}
static unsigned Failures, Calls;
static xllm_request Expected;
#define CHECK(expr, name) do { bool ok=!!(expr); printf("%s=%u\n",name,ok); if(!ok)++Failures; } while(0)

static bool SameImage(const xllm_part* Part,cstr Url)
{
    if (!Url) return false;
    if (Part->sSourceUrl && *Part->sSourceUrl) return !strcmp(Url,Part->sSourceUrl);
    char* B64=xrtBase64EncodeNew(Part->pData,Part->iDataSize,NULL);
    char* ExpectedUrl=B64?xrtFormat("data:%s;base64,%s",Part->sMediaType,B64):NULL;
    bool Ok=ExpectedUrl && !strcmp(Url,ExpectedUrl);
    xrtFree(ExpectedUrl);xrtFree(B64);
    return Ok;
}

/* Compare every serialized image and its call binding, including after a
 * restart. The expected view is owned independently of the recovered session. */
static bool MediaExchange(void* Data,const xllm_exchange_request* Wire,
    xllm_exchange_response* Response,xllm_error* Error)
{
    (void)Data;(void)Error;
    ++Calls;
    xvalue* Body=xrtJsonParse(xrtStrViewN(Wire->sBody,Wire->iBodySize));
    xvalue* Messages=FixtureField(Body,"messages");
    size_t mi=0,pi=0,seen=0;
    CHECK(Body && Messages && FixtureString(Body,"model") &&
          !strcmp(FixtureString(Body,"model"),"media-vision"),"vision_route");
    for(size_t i=0;i<xrtValueCount(Messages);++i){
        xvalue* Message=xrtValueArrayGet(Messages,i);
        xvalue* Content=FixtureField(Message,"content");
        if(!xrtValueIs(Content,XVALUE_ARRAY))continue;
        for(size_t j=0;j<xrtValueCount(Content);++j){
            xvalue* Piece=xrtValueArrayGet(Content,j);
            xvalue* Image=FixtureField(Piece,"image_url");
            if(!Image)continue;
            ++seen;
            const xllm_part* Part=NULL;
            while(mi<Expected.iMessageCount){
                const xllm_message* M=&Expected.pMessages[mi];
                while(pi<M->iPartCount && M->pParts[pi].eKind!=XLLM_PART_IMAGE)++pi;
                if(pi<M->iPartCount){
                    Part=&M->pParts[pi++];
                    if(M->eRole==XLLM_ROLE_TOOL){
                        cstr Id=FixtureString(Message,"tool_call_id");
                        cstr Role=FixtureString(Message,"role");
                        CHECK(Id && Role && !strcmp(Role,"tool") && M->sToolCallId &&
                              !strcmp(Id,M->sToolCallId),"wire_tool_pair");
                    }
                    break;
                }
                ++mi;pi=0;
            }
            CHECK(Part && SameImage(Part,FixtureString(Image,"url")),"wire_original_image");
        }
    }
    size_t count=0;
    for(size_t i=0;i<Expected.iMessageCount;++i)
        for(size_t j=0;j<Expected.pMessages[i].iPartCount;++j)
            if(Expected.pMessages[i].pParts[j].eKind==XLLM_PART_IMAGE)++count;
    CHECK(seen && seen==count,"wire_image_count");
    xrtValueRelease(Body);
    xllm_response Reply={0};
    Reply.sContent="media-ok";Reply.sModel="media-vision";
    return FixtureEncode(&Reply,Response);
}

static void MediaRelease(void* Data,xllm_result Status,const xllm_usage* Usage,
    uint64_t Estimate,const xllm_error* Error)
{
    (void)Status;(void)Usage;(void)Estimate;(void)Error;
    xllmClientDestroy(Data);
}

static bool MediaAcquire(void* Data,const xwork_model_attempt* Attempt,
    xwork_model_route* Route,xllm_error* Error)
{
    xllm_client_config Config;
    xllmClientConfigInit(&Config);
    Config.eProvider=XLLM_PROVIDER_OPENAI_COMPAT;
    Config.sApiKey="offline";Config.sBaseUrl="http://127.0.0.1:1/v1";
    Config.sModel=Attempt->sModel;Config.uMaxOutputTokens=131072;
    Config.OnExchange=MediaExchange;Config.pExchangeData=Data;
    Route->pClient=xllmClientCreate(&Config,Error);
    Route->pLease=Route->pClient;Route->Release=MediaRelease;
    Route->bAllowOptionalControls=true;
    return Route->pClient!=NULL;
}

static xllm_session* Fixture(void)
{
    static const unsigned char bytes[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x04, 0x00, 0x00, 0x00, 0xb5, 0x1c, 0x0c, 0x02, 0x00, 0x00, 0x00,
        0x0b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0xfc, 0xff, 0x1f, 0x00,
        0x03, 0x03, 0x02, 0x00, 0xef, 0xbf, 0x97, 0xdb, 0x00, 0x00, 0x00, 0x00,
        0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    xllm_error error; xllm_response response={0}; xllm_tool_call call={0};
    xllm_session* session=xllmSessionCreate(NULL,&error);
    uint64_t turn;
    if(!session)return NULL;
    turn=xllmSessionBeginTurn(session);
    call.sId="image-call";call.sName="read";call.sArgumentsJson="{\"path\":\"image.png\"}";
    response.pToolCalls=&call;response.iToolCallCount=1u;
    if(!xllmSessionAddText(session,turn,XLLM_ROLE_USER,"inspect",0u) ||
       !xllmSessionBeginModelCall(session,&error) ||
       !xllmSessionAddAssistantResponse(session,turn,&response) ||
       !xllmSessionAddToolResultWithImage(session,turn,call.sId,
           "image.png: PNG result",bytes,sizeof(bytes),"image/png",NULL)) {
        xllmSessionDestroy(session);return NULL;
    }
    return session;
}

static void CheckProfiles(xllm_session* session,const char* label)
{
    MdoModelCatalog* models=MdoModelCatalogSnapshot();
    xllm_model_profile text,vision;
    xllm_error error;
    xllmRequestInit(&Expected);
    CHECK(xllmSessionBuildRequest(session,&Expected,&error),"render");
    CHECK(MdoModelCatalogProfile(models,"ornith-1.5-35b",MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS,&text,&error),"text_profile");
    CHECK(MdoModelCatalogProfile(models,"media-vision",MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS,&vision,&error),"vision_profile");
    CHECK(!(text.uCapabilities&XLLM_CAP_IMAGE_IN) && (vision.uCapabilities&XLLM_CAP_IMAGE_IN),"image_capabilities");
    CHECK(xllmRequestSetModel(&Expected,text.sModel) &&
          !xllmModelProfileValidateRequest(&text,&Expected,&error) &&
          error.eCode==XLLM_ERROR_INVALID_ARGUMENT,"tool_image_rejected");
    CHECK(xllmRequestSetModel(&Expected,vision.sModel) &&
          xllmModelProfileValidateRequest(&vision,&Expected,&error),"vision_accepts_history");
    if(!strcmp(label,"fixture") && Expected.iMessageCount){
        const xllm_message* m=&Expected.pMessages[Expected.iMessageCount-1];
        CHECK(m->eRole==XLLM_ROLE_TOOL && m->iPartCount==2 && m->pParts[0].sText &&
              !strcmp(m->pParts[0].sText,"image.png: PNG result"),"tool_description_retained");
    }
    xllm_request request;
    xllm_message message;
    xllm_part part={0};
    xllmRequestInit(&request);xllmMessageInit(&message,XLLM_ROLE_USER);
    part.eKind=XLLM_PART_IMAGE;part.sSourceUrl="https://example.invalid/user.png";
    CHECK(xllmMessageAddPart(&message,&part) && xllmRequestAddMessage(&request,&message),"user_fixture");
    CHECK(xllmRequestSetModel(&request,text.sModel) &&
          !xllmModelProfileValidateRequest(&text,&request,&error) &&
          error.eCode==XLLM_ERROR_INVALID_ARGUMENT,"user_image_rejected");
    CHECK(xllmRequestSetModel(&request,vision.sModel) &&
          xllmModelProfileValidateRequest(&vision,&request,&error),"vision_accepts_user");
    xllmMessageUnit(&message);xllmRequestUnit(&request);
    MdoModelCatalogRelease(models);
}

static void Resume(xwork_runtime* runtime, const char* path, const char* label)
{
    MdoAgentSessionOptions options;MdoAgentRunOptions run_options;
    MdoAgentSession* session;MdoAgentRun* run=NULL;
    xwork_error error;xwork_run_result result={0};unsigned before=Calls;
    xllm_session* loaded;
    xllm_error model_error;
    char journal[128];
    MdoAgentSessionOptionsInit(&options);options.WorkspaceRoot=".";
    options.SessionPath=path;options.Recover=true;options.ModelId="media-vision";options.OnAcquireModel=MediaAcquire;
    snprintf(journal,sizeof(journal),"%s.journal",path);options.JournalPath=journal;
    options.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    session=MdoAgentSessionCreateWithRuntime(runtime,&options,&error);
    CHECK(session!=NULL,"resume_session");
    if(!session){printf("resume_error=%s\n",error.sMessage);xllmRequestUnit(&Expected);return;}
    MdoAgentRunOptionsInit(&run_options);run_options.Resume=true;
    run=MdoAgentRunCreate(session,&run_options,&error);
    CHECK(run && MdoAgentRunStart(run,&error) &&
        MdoAgentRunWait(run,MdoDeadlineAfterUs(5000000u),&result,&error)==XWORK_RESULT_OK &&
        result.sFinalText && !strcmp(result.sFinalText,"media-ok") &&
        Calls==before+1u,"resume_without_tool_replay");
    if(Failures)printf("run_error=%s\n",error.sMessage);
    xworkRunResultUnit(&result);
    MdoAgentRunDestroy(run);MdoAgentSessionRelease(session);
    loaded=MediaLoad(path,&model_error);
    CHECK(loaded!=NULL,"checkpoint_reload");
    if(loaded){
        xllm_request request;size_t i,images=0;
        xllmRequestInit(&request);
        CHECK(xllmSessionBuildRequest(loaded,&request,&model_error),"checkpoint_render");
        /* The host installs its system instructions when the raw library
         * checkpoint first enters an agent session. Compare the retained
         * conversation in order, independent of that leading instruction. */
        size_t original=0;
        while(original<Expected.iMessageCount && Expected.pMessages[original].eRole==XLLM_ROLE_SYSTEM)++original;
        for(i=0;i<request.iMessageCount && request.pMessages[i].eRole==XLLM_ROLE_SYSTEM;i++){}
        for(;original<Expected.iMessageCount && i<request.iMessageCount;++original,++i){
            const xllm_message* m=&request.pMessages[i];
            const xllm_message* source=&Expected.pMessages[original];
            CHECK(m->eRole==source->eRole && m->iPartCount==source->iPartCount,"checkpoint_order");
            if(source->sToolCallId)CHECK(m->sToolCallId && !strcmp(m->sToolCallId,source->sToolCallId),"checkpoint_pair");
            for(size_t j=0;j<m->iPartCount && j<source->iPartCount;j++){
                const xllm_part* p=&m->pParts[j];
                const xllm_part* orig=&source->pParts[j];
                CHECK(p->eKind==orig->eKind,"checkpoint_part_kind");
                if(orig->eKind!=XLLM_PART_IMAGE)continue;
                ++images;
                CHECK(orig->iDataSize==p->iDataSize &&
                      (!p->iDataSize || !memcmp(orig->pData,p->pData,p->iDataSize)) &&
                      (!orig->sSourceUrl || (p->sSourceUrl && !strcmp(orig->sSourceUrl,p->sSourceUrl))),"checkpoint_image_bytes");
            }
        }
        CHECK(images && original==Expected.iMessageCount && i+1==request.iMessageCount &&
              request.pMessages[i].eRole==XLLM_ROLE_ASSISTANT,"checkpoint_keeps_original_image");
        xllmRequestUnit(&request);xllmSessionDestroy(loaded);
    }
    xllmRequestUnit(&Expected);
    printf("resume_label=%s\n",label);
}

void ServiceInit(XS_HostInfo* host)
{
    xwork_runtime_config config;xwork_runtime* runtime=NULL;
    xwork_error error;xllm_error model_error;xllm_session* session=NULL;
    (void)host;
    char Why[512]={0};
    CHECK(MdoHomeInit() && MdoExtensionsInit() && MdoExtensionsSeedBuiltins(Why) && MdoProjectLifecycleInit() && MdoConfigInit() &&
        MdoModelManagerInit() && MdoSkillManagerInit(),"init");
    xworkRuntimeConfigInit(&config);runtime=xworkRuntimeCreate(&config,&error);
    CHECK(runtime && MdoMemoryManagerInit(runtime) && MdoModuleManagerInit(runtime),"runtime");
    session=Fixture();CHECK(session!=NULL,"fixture");
    if(session){
        CheckProfiles(session,"fixture");
        CHECK(MediaSave(session,"fixture.json",&model_error),"fixture_save");
        xllmSessionDestroy(session);session=NULL;
        Resume(runtime,"fixture.json","fixture");
    }
    if(MediaExists("snapshot-copy.json")) {
        session=MediaLoad("snapshot-copy.json",&model_error);
        CHECK(session!=NULL,"actual_load");
        if(session && ACTUAL_THROUGH != 0u) {
            xllm_session* failed=xllmSessionForkAt(session,ACTUAL_THROUGH,&model_error);
            CHECK(failed && MediaSave(failed,"snapshot-copy.json",&model_error),"failed_prefix_copy");
            xllmSessionDestroy(session);session=failed;
        }
        if(session){CheckProfiles(session,"actual");xllmSessionDestroy(session);session=NULL;}
        Resume(runtime,"snapshot-copy.json","actual");
    }
    MdoModuleManagerUnit();MdoMemoryManagerUnit();MdoSkillManagerUnit();
    MdoModelManagerUnit();MdoConfigUnit();MdoProjectLifecycleUnit();MdoHomeUnit();
    xworkRuntimeRelease(runtime);
    printf("failures=%u\nprobe_done=1\n",Failures);fflush(stdout);
}
void ServiceUnit(XS_HostInfo* host){(void)host;}
'''


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    parser.add_argument("--snapshot", type=Path, help="Read only; test a temporary copy")
    parser.add_argument("--through-sequence", type=int, default=0,
                        help="Reconstruct the interrupted boundary on the temporary copy")
    args = parser.parse_args()
    original = args.snapshot.read_bytes() if args.snapshot else None
    with tempfile.TemporaryDirectory(prefix="agent-media-", dir=ROOT / ".build") as raw:
        base = Path(raw);site = base / "site"
        write_site(site)
        path = site / "default-home/config/defaults.json"
        defaults = json.loads(path.read_text(encoding="utf-8"))
        vision = copy.deepcopy(defaults["models"]["items"][0])
        vision.update(id="media-vision", name="Media Vision", wire_model="media-vision",
                      builtin=False, editable=True, removable=True)
        vision["capabilities"].append("media-input")
        vision["attachments"] = ["image"]
        defaults["models"]["items"].append(vision)
        text = defaults["models"]["items"][0]
        text["capabilities"] = [c for c in text["capabilities"] if c != "media-input"];text["attachments"] = []
        # The real failed GLM history uses a million-token profile.
        for item in defaults["models"]["items"]:
            item["window"].update(context_tokens=1000000, max_input_tokens=1000000,
                                  max_output_tokens=131072, output_reserve_tokens=131072)
        path.write_text(json.dumps(defaults), encoding="utf-8")
        (site / "probe.c").write_text(PROBE.replace("ACTUAL_THROUGH", str(args.through_sequence) + "u"), encoding="utf-8")
        if original is not None:
            (base / "home").mkdir(exist_ok=True)
            (base / "home/snapshot-copy.json").write_bytes(original)
        output = run_probe(args.host.resolve(), site, base / "home")
        assert "failures=0" in output and "probe_done=1" in output, output
        assert "resume_label=fixture" in output, output
        if original is not None:
            assert "resume_label=actual" in output, output
    if original is not None:
        assert hashlib.sha256(args.snapshot.read_bytes()).digest() == hashlib.sha256(original).digest()
    print("Immutable agent media, model switch, explicit image rejection and offline resume: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

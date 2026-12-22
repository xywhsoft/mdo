"""Exercise configured request deadlines on real loopback model connections."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
import threading
import time

from test_model_runtime import ROOT, run_probe, write_site


PROBE = r'''
#include <stdio.h>
#include <xsbase.h>
#include "model-plugin-free.h"
#include "src/storage/home.c"
#include "src/config/config.c"
#include "src/security/secrets.c"
#include "src/models/catalog.c"

static cstr Origin;
static bool Acquire(xcancel* Cancel,uint64 Deadline,MdoModelOnlineAccess* Access)
{
    (void)Deadline;
    *Access = (MdoModelOnlineAccess){.Token="fixture-key",.Cancel=Cancel,.MemberId=1};
    return true;
}
static void Release(MdoModelOnlineAccess* Access,int Status) { (void)Access; (void)Status; }
static xvalue* LocalCatalog(void)
{
    return xrtJsonParse(XRT_STR_LITERAL("[{\"id\":\"fixture\",\"name\":\"Local fixture\",\"config\":{"
        "\"context_tokens\":4096,\"max_output_tokens\":256,\"output_tokens\":128}}]"));
}
static bool LocalOwned(cstr Model) { return !strcmp(Model,"local-model.fixture"); }
static bool LocalResolve(cstr Model,MdoModelManagedEndpoint* Endpoint,char Error[512])
{
    (void)Error;
    snprintf(Endpoint->Endpoint,sizeof(Endpoint->Endpoint),"%s/v1/chat/completions",Origin);
    snprintf(Endpoint->Alias,sizeof(Endpoint->Alias),"%s",Model);
    snprintf(Endpoint->Key,sizeof(Endpoint->Key),"fixture-key");
    return true;
}
static bool LocalBegin(cstr Model,xcancel* Parent,uint64 Deadline,MdoModelManagedEndpoint* Endpoint,
    xcancel** Cancel,void** Handle,char Error[512])
{
    (void)Deadline;
    *Cancel=Parent; *Handle=NULL;
    return LocalResolve(Model,Endpoint,Error);
}
static void LocalEnd(void* Handle) { (void)Handle; }

static bool Probe(MdoModelCatalog* Catalog,cstr Model,uint64 ExpectedMs,bool Slow)
{
    MdoModelClientOptions Options; MdoModelClientOptionsInit(&Options);
    Options.ModelId=Model;
    xllm_request Request; xllmRequestInit(&Request); Request.bStream=false;
    xllm_error Error; xllmErrorInit(&Error);
    xllm_response* Response=NULL;
    xllmRequestAddTextMessage(&Request,XLLM_ROLE_USER,Slow?"slow":"quick");
    xllm_result Result;
    if (MdoModelIsOnline(Catalog,Model))
        Result=MdoModelOnlineComplete(Catalog,&Options,&Request,NULL,&Response,&Error);
    else {
        xllm_client* Client=MdoModelClientCreate(Catalog,&Options,NULL,&Error);
        Result=Client?MdoModelComplete(Client,&Request,NULL,&Response,&Error):XLLM_RESULT_ERROR;
        xllmClientDestroy(Client);
    }
    uint64 Timeout=Response?Response->tDiagnostics.uEffectiveTimeoutMs:Error.tDiagnostics.uEffectiveTimeoutMs;
    bool Ok=(Slow?Error.eCode==XLLM_ERROR_TIMEOUT:Result==XLLM_RESULT_OK) &&
        Timeout<=ExpectedMs && Timeout+50u>=ExpectedMs;
    printf("%s expected=%llu timeout=%llu result=%d error=%s pass=%d\n",Model,
        (unsigned long long)ExpectedMs,(unsigned long long)Timeout,Result,Error.sMessage,Ok);
    xllmResponseDestroy(Response); xllmRequestUnit(&Request);
    return Ok;
}

static bool StreamProbe(MdoModelCatalog* Catalog,cstr Model,cstr Mode)
{
    MdoModelClientOptions Options; MdoModelClientOptionsInit(&Options);
    Options.ModelId=Model;
    xllm_request R; xllmRequestInit(&R); R.bStream=true;
    bool Deadline=!strcmp(Mode,"deadline"), Slow=!strcmp(Mode,"cold")||!strcmp(Mode,"idle");
    xllmRequestAddTextMessage(&R,XLLM_ROLE_USER,Mode);
    if(Deadline) R.uDeadline=MdoDeadlineAfterUs(550000);
    xllm_response* Out=NULL; xllm_error E; xllmErrorInit(&E);
    uint64 Start=MdoMonotonicUs();
    xllm_result Code;
    if(MdoModelIsOnline(Catalog,Model))
        Code=MdoModelOnlineComplete(Catalog,&Options,&R,NULL,&Out,&E);
    else {
        xllm_client* Client=MdoModelClientCreate(Catalog,&Options,NULL,&E);
        Code=Client?MdoModelComplete(Client,&R,NULL,&Out,&E):XLLM_RESULT_ERROR;
        xllmClientDestroy(Client);
    }
    uint64 Elapsed=(MdoMonotonicUs()-Start)/1000;
    bool Ok=Deadline||Slow ?
        E.eCode==XLLM_ERROR_TIMEOUT && Elapsed>=(Deadline?450:900) && Elapsed<(Deadline?1100:2400) :
        Code==XLLM_RESULT_OK && Out && Elapsed>=1600 && Out->sContent &&
        (!strcmp(Mode,"tool")?Out->iToolCallCount==1:!strcmp(Out->sContent,"OK"));
    printf("stream %s %s elapsed=%llu code=%d error=%d pass=%d\n",Model,Mode,(unsigned long long)Elapsed,Code,E.eCode,Ok);
    xllmResponseDestroy(Out);xllmRequestUnit(&R);return Ok;
}

static bool RepeatProbe(void)
{
    MdoRepeatBlock Block = {0};
    xllm_event E = {0};
    E.eKind = XLLM_EVENT_TEXT_DELTA;
    char Bytes[8192]; memset(Bytes, 'A', sizeof(Bytes));
    E.as.tText.sData = Bytes;
    E.as.tText.iLen = sizeof(Bytes);
    Bytes[4096] = 'B';
    if (MdoRepeatingDraft(&Block, &E)) return false;
    Bytes[4096] = 'A';
    E.as.tText.iLen = 5000;
    if (MdoRepeatingDraft(&Block, &E)) return false;
    E.eKind = XLLM_EVENT_REASONING_DELTA;
    if (MdoRepeatingDraft(&Block, &E)) return false;
    E.eKind = XLLM_EVENT_TOOL_CALL_DELTA;
    if (MdoRepeatingDraft(&Block, &E)) return false;
    E.eKind = XLLM_EVENT_REASONING_DELTA;
    return !MdoRepeatingDraft(&Block, &E) && MdoRepeatingDraft(&Block, &E);
}

void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    char* Address=xrtEnvGet("MDO_TIMEOUT_FIXTURE_ORIGIN"); Origin=Address;
    MdoModelOnlineAuthority Online={.Origin=Origin,.Acquire=Acquire,.Release=Release};
    MdoModelLocalAuthority Local={LocalCatalog,LocalOwned,LocalResolve,LocalBegin,LocalEnd};
    MdoModelManagerSetOnlineAuthority(&Online);
    MdoModelManagerSetLocalAuthority(&Local);
    xvalue* OnlineCatalog=xrtJsonParse(XRT_STR_LITERAL("{\"models\":[{\"id\":\"fixture\",\"title\":\"Online fixture\","
        "\"available\":true,\"member_only\":false,\"free\":true,\"tool_calling\":false,\"vision\":false,"
        "\"context_window\":4096,\"max_output\":256,\"reasoning_efforts\":\"none\","
        "\"output_limit_field\":\"max_tokens\",\"default_protocol\":\"chat\",\"protocols\":[\"chat\"]}]}"));
    bool Ok=RepeatProbe() && Origin && OnlineCatalog && MdoHomeInit() && MdoConfigInit() && MdoModelManagerInit() &&
        MdoModelManagerSetOnlineCatalog(OnlineCatalog);
    xrtValueRelease(OnlineCatalog);
    MdoModelCatalog* Catalog=MdoModelCatalogSnapshot();
    Ok=Ok && Probe(Catalog,"mdo-online.fixture",600000u,false) &&
        Probe(Catalog,"local-model.fixture",600000u,false);
    Ok=Ok && MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{"
        "\"model_request_timeout_seconds\":1,\"recovery_retries\":0}}}")) &&
        Probe(Catalog,"mdo-online.fixture",1000u,true) &&
        Probe(Catalog,"local-model.fixture",1000u,true) &&
        Probe(Catalog,"fixture-model",2500u,false);
    if(Ok) {
        Ok=StreamProbe(Catalog,"mdo-online.fixture","progress") && Ok;
        Ok=StreamProbe(Catalog,"local-model.fixture","progress") && Ok;
        Ok=StreamProbe(Catalog,"mdo-online.fixture","tool") && Ok;
        Ok=StreamProbe(Catalog,"mdo-online.fixture","cold") && Ok;
        Ok=StreamProbe(Catalog,"mdo-online.fixture","idle") && Ok;
        Ok=StreamProbe(Catalog,"mdo-online.fixture","deadline") && Ok;
    }
    MdoModelCatalogRelease(Catalog); MdoModelManagerUnit(); MdoConfigUnit(); MdoHomeUnit();
    MdoModelManagerSetOnlineAuthority(NULL); MdoModelManagerSetLocalAuthority(NULL); xrtFree(Address);
    printf("model_request_timeout_pass=%d\nprobe_done=1\n",Ok);
}
'''


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if payload.get("stream"):
            mode = payload["messages"][-1]["content"]
            def frame(delta,finish=None):
                return ("data: "+json.dumps({"choices":[{"index":0,"delta":delta,"finish_reason":finish}]})+"\n\n").encode()
            frames=[frame({"reasoning_content":"thinking"}),frame({"content":"O"}),
                    frame({"reasoning_content":"checking"}),frame({"content":"K"}),frame({},"stop")]
            if mode=="tool":
                frames=[frame({"content":"OK"}),frame({"tool_calls":[{"id":"d","type":"function","index":0,
                        "function":{"name":"ls","arguments":"{"}}]}),
                        frame({"tool_calls":[{"index":0,"function":{"arguments":'"path":'}}]}),
                        frame({"tool_calls":[{"index":0,"function":{"arguments":'"."}'}}]}),frame({},"tool_calls")]
            if mode in ("idle","cold"):
                frames=[frame({"content":"start"}) if mode=="idle" else b": ping\n\n",
                        b": ping\n\n",frame({"content":"  "}),frame({}),frame({},"stop")]
            frames[-1]+=b"data: [DONE]\n\n"
            try:
                self.send_response(200)
                self.send_header("Content-Type","text/event-stream")
                self.send_header("Content-Length",str(sum(map(len,frames))))
                self.end_headers()
                for index,chunk in enumerate(frames):
                    if index:time.sleep(.45)
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except OSError:
                pass
            return
        if payload["messages"][-1]["content"] == "slow":
            time.sleep(1.6)
        body = json.dumps({"id": "fixture", "model": payload["model"], "choices": [{
            "index": 0, "message": {"role": "assistant", "content": "OK"}, "finish_reason": "stop"}]}).encode()
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass  # Expected when the short-deadline client disconnects.


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    args = parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", 0), Model) as server, tempfile.TemporaryDirectory(
            prefix="model-timeout-", dir=ROOT / ".build") as folder:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            base = Path(folder)
            site = base / "site"
            write_site(site)
            origin = f"http://127.0.0.1:{server.server_port}"
            defaults = site / "default-home/config/defaults.json"
            config = json.loads(defaults.read_bytes())
            provider = config["models"]["providers"][0]
            provider["timeout_ms"] = 2500
            provider["endpoints"]["chat_completions"] = origin + "/v1/chat/completions"
            defaults.write_text(json.dumps(config), encoding="utf-8")
            (site / "probe.c").write_text(PROBE, encoding="utf-8")
            output = run_probe(args.host.resolve(), site, base / "home",
                               {"MDO_TIMEOUT_FIXTURE_ORIGIN": origin}, timeout_seconds=35)
            assert "model_request_timeout_pass=1" in output, output
        finally:
            server.shutdown()
            worker.join(timeout=3)
    print("PASS built-in online and local request deadlines and independent custom provider timeout")


if __name__ == "__main__":
    main()

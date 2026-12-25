"""Bounded online-token recovery through real HTTP/xs/TCC, without a website.

The authority models token rotation and account cancellation; only fixed
fixture credentials reach the loopback model. These are functional cases,
not a load test. Actual website/account composition has separate coverage.
"""
from __future__ import annotations
import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import tempfile
import threading
from test_agent_runtime import ROOT, write_site
from test_model_runtime import run_probe

PROBE = r'''
#include "online-model-run.h"

typedef struct Lease { xcancel* Cancel; xcancelwatch* Watch; } Lease;
static const char* Case;
static xcancel* AccountCancel;
static bool Fresh;
static unsigned Acquired, Released, Waits;
static uint64 RequestDeadline;
static void CancelLease(void* Data) { xrtCancelRequest((xcancel*)Data); }
static MdoModelLoginState State(void) {
    if(Case&&!strcmp(Case,"wait-ready"))return MDO_MODEL_LOGIN_READY;
    if(Case&&!strcmp(Case,"wait-unavailable"))return MDO_MODEL_LOGIN_UNAVAILABLE;
    return Case&&!strncmp(Case,"wait-",5)?MDO_MODEL_LOGIN_PENDING:MDO_MODEL_LOGIN_READY;
}
static void RecoveryFacts(const char* ModelId, MdoModelAccountFacts* Facts) {
    (void)ModelId;
    memset(Facts, 0, sizeof(*Facts));
    Facts->LoginRevision = Fresh ? 2u : 1u;
}
static bool Pin(xcancel* Cancel,MdoModelOnlineAccess* Access) {
    Lease* L=xrtCalloc(1u,sizeof(*L));if(!L)return false;
    L->Cancel=xrtCancelChild(Cancel);L->Watch=xrtCancelWatch(AccountCancel,CancelLease,L->Cancel);
    Access->Cancel=L->Cancel;Access->Handle=L;Access->MemberId=1u;
    ++Acquired;return L->Cancel&&L->Watch;
}
static bool Acquire(xcancel* Cancel,uint64 Deadline,MdoModelOnlineAccess* Access) {
    if (Fresh && !strcmp(Case,"deadline")) {
        while (!MdoDeadlineExpired(Deadline)) xrtSleep(1u);
        return false;
    }
    if ((Cancel && xrtCancelRequested(Cancel)) || xrtCancelRequested(AccountCancel)) return false;
    if(!strncmp(Case,"wait-",5)){
        ++Waits;
        if(!strcmp(Case,"wait-exhausted")||Waits<=3u)return false;
        Fresh=true;
    }
    Lease* L=xrtCalloc(1u,sizeof(*L)); if (!L) return false;
    L->Cancel=xrtCancelChild(Cancel);
    L->Watch=xrtCancelWatch(AccountCancel,CancelLease,L->Cancel);
    if (!L->Cancel || !L->Watch) {
        xrtCancelUnwatch(L->Watch);xrtCancelDestroy(L->Cancel);xrtFree(L);return false;
    }
    Access->Token=Fresh?"fresh-fixture-token":"expired-fixture-token";
    Access->Cancel=L->Cancel; Access->Handle=L; Access->MemberId=1u; ++Acquired; return true;
}
static void Release(MdoModelOnlineAccess* Access,int Status) {
    Lease* L=Access->Handle;
    if (Status==401 || (Status==503 && !strcmp(Case,"backoff-expiry"))) Fresh=true;
    if (Status==401 && !strcmp(Case,"cancel")) xrtCancelRequest(AccountCancel);
    xrtCancelUnwatch(L->Watch); xrtCancelDestroy(L->Cancel); xrtFree(L);
    memset(Access,0,sizeof(*Access)); ++Released;
}
void ServiceInit(XS_HostInfo* Host) {
    (void)Host;
    if (!MdoBootstrapInit(Host)) {
        printf("init_failed=1\nprobe_done=1\n"); return;
    }
    MdoModelOnlineAuthority Authority={getenv("MDO_AUTH_FIXTURE_ORIGIN"),Acquire,Release,State,Pin,RecoveryFacts};
    MdoModelManagerSetOnlineAuthority(&Authority);
    xvalue* Online=xrtJsonParse(xrtStrView("{\"version\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"models\":[{\"id\":\"ornith-1.5-35b\",\"title\":\"Fixture\",\"available\":true,\"member_only\":true,\"free\":false,\"vision\":false,\"output_limit_field\":\"max_tokens\",\"tool_calling\":true,\"context_window\":240128,\"max_output\":16384,\"reasoning_efforts\":\"none\",\"default_protocol\":\"chat\",\"protocols\":[\"chat\"]}]}"));
    if(!MdoModelManagerSetOnlineCatalog(Online))printf("catalog_failed=1\n");xrtValueRelease(Online);
    MdoModelCatalog* Catalog=MdoModelCatalogSnapshot();
    MdoModelClientOptions Options;MdoModelClientOptionsInit(&Options);
    Options.ModelId="mdo-online.ornith-1.5-35b";
    Options.Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;Options.MaxOutputTokens=64u;
    const char* Names[]={"renew","expired-again","backoff-expiry","business","budget",
        "cancel","deadline","partial","hook-stop","preexpired","cancelled","nullable-error",
        "wait-recover","wait-exhausted","wait-reset","wait-unavailable","wait-ready","login-code-403"};
    for (unsigned i=0;i<sizeof(Names)/sizeof(Names[0]);++i) {
        Case=Names[i];Fresh=false;Acquired=Released=Waits=0u;
        AccountCancel=xrtCancelCreate();xcancel* UserCancel=xrtCancelCreate();
        xllm_error Error;xllmErrorInit(&Error);
        int Result=-1;
        unsigned Calls=0;
        OnlineObservation O={0};O.Stop=!strcmp(Case,"hook-stop");
        uint64 Started=MdoMonotonicUs();
        if (!strcmp(Case,"partial") || !strcmp(Case,"nullable-error") ||
            !strcmp(Case,"preexpired") || !strcmp(Case,"cancelled")) {
            xllm_request Request;xllmRequestInit(&Request);
            xllmRequestAddTextMessage(&Request,XLLM_ROLE_USER,Case);Request.uMaxOutputTokens=64u;
            Request.bStream=!strcmp(Case,"partial");
            Request.pCancel=UserCancel;RequestDeadline=MDO_DEADLINE_NEVER;
            if(!strcmp(Case,"preexpired"))RequestDeadline=MdoMonotonicUs()-1u;
            if(!strcmp(Case,"cancelled"))xrtCancelRequest(UserCancel);
            Request.uDeadline=RequestDeadline;
            xllm_response* Response=NULL;
            Result=MdoModelGenerate(Catalog,NULL,&Options,&Request,NULL,&Response,
                !strcmp(Case,"nullable-error")?NULL:&Error);
            Calls=Error.tDiagnostics.uAttemptCount;
            if(Request.pCancel!=UserCancel || Request.uDeadline!=RequestDeadline ||
               Request.iMessageCount!=1u || Request.uMaxOutputTokens!=64u)printf("request_mutated=1\n");
            xllmResponseDestroy(Response);xllmRequestUnit(&Request);
        } else {
            MdoAgentSession* S=OnlineSession();
            uint64 Deadline=MdoDeadlineAfterUs(!strcmp(Case,"deadline")?350000u:8000000u);
            Result=OnlineRun(S,Case,UserCancel,Deadline,&O,&Calls,&Error);
            MdoAgentSessionRelease(S);
        }
        printf("case=%s result=%d kind=%s attempts=%u acquired=%u released=%u deltas=%u retries=%u waits=%u login=%u ms=%llu\n",
            Case,Result,MdoModelErrorKind(&Error),Calls,Acquired,Released,
            O.Deltas,O.Retries,Waits,O.Waits,(unsigned long long)((MdoMonotonicUs()-Started)/1000u));
        xrtCancelDestroy(UserCancel);xrtCancelDestroy(AccountCancel);
    }
    MdoModelCatalogRelease(Catalog);MdoModelManagerSetOnlineAuthority(NULL);

    printf("probe_done=1\n");
}
'''

class Model(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    calls = Counter()
    tokens: dict[str, list[str]] = {}
    def log_message(self, *_): pass
    def handle(self):
        try: super().handle()
        except (ConnectionResetError, BrokenPipeError): pass
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        name = body["messages"][-1]["content"]
        self.calls[name] += 1
        attempt = self.calls[name]
        token = self.headers.get("Authorization", "")
        self.tokens.setdefault(name, []).append(token)
        if name == "partial":
            assert body.get("stream") is True,body
            self.send_response(200);self.send_header("Content-Type", "text/event-stream")
            self.send_header("Transfer-Encoding", "chunked");self.send_header("Connection","close");self.end_headers()
            chunk = {"id":"partial","model":"ornith-1.5-35b","choices":[{"index":0,"delta":{"content":"unfinished fixture reply"},"finish_reason":None}]}
            data = ("data: " + json.dumps(chunk) + "\n\n").encode()
            self.wfile.write(f"{len(data):x}\r\n".encode() + data + b"\r\n")
            self.wfile.flush();self.close_connection=True;return
        status, code = 200, ""
        if name == "business": status, code = 401, "upstream_configuration_error"
        elif name == "login-code-403" and token != "Bearer fresh-fixture-token": status, code = 403, "login_required"
        elif name == "budget": status, code = (503,"unavailable") if attempt < 3 else (401,"invalid_token")
        elif name == "expired-again": status, code = 401, "invalid_token"
        elif name == "backoff-expiry":
            if attempt == 1: status, code = 503, "unavailable"
            elif token != "Bearer fresh-fixture-token": status, code = 401, "invalid_token"
        elif token != "Bearer fresh-fixture-token": status, code = 401, "invalid_token"
        value = {"error":{"code":code,"message":"fixture rejection"}} if status != 200 else {
            "id":"fixture-reply","choices":[{"message":{"role":"assistant","content":"fixture completed"},"finish_reason":"stop"}],
            "usage":{"prompt_tokens":1,"completion_tokens":1,"total_tokens":2}}
        data = json.dumps(value).encode()
        self.send_response(status);self.send_header("Content-Type","application/json")
        self.send_header("Content-Length",str(len(data)));self.send_header("Connection","close")
        self.end_headers();self.wfile.write(data)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT/".build/host/xs.exe")
    parser.add_argument("--record", type=Path)
    args = parser.parse_args()
    Model.calls=Counter();Model.tokens={}
    server = ThreadingHTTPServer(("127.0.0.1",0),Model)
    worker = threading.Thread(target=server.serve_forever,daemon=True);worker.start()
    try:
        with tempfile.TemporaryDirectory(prefix="online-auth-retry-",dir=ROOT/".build") as raw:
            base=Path(raw);site=base/"site";write_site(site)
            defaults=site/"default-home/config/defaults.json"
            config=json.loads(defaults.read_bytes())
            config["settings"]["agent"]["recovery_retries"]=3
            defaults.write_text(json.dumps(config),encoding="utf8")
            (site/"online-model-run.h").write_bytes((ROOT/"tests/fixtures/online-model-run.h").read_bytes())
            (site/"probe.c").write_text(PROBE,encoding="utf-8")
            output=run_probe(args.host.resolve(),site,base/"home",{
                "MDO_AUTH_FIXTURE_ORIGIN":f"http://127.0.0.1:{server.server_port}"},timeout_seconds=30)
        print(output[output.find("case="):output.find("probe_done=")])
        assert "init_failed" not in output and "catalog_failed" not in output and "probe_done=1" in output and not any(key in output for key in ("request_mutated=1","client_failed","bad_result")),output
        expected={"renew":(0,"unknown",2),"expired-again":(-1,"authentication_failed",2),
            "backoff-expiry":(0,"unknown",2),"business":(-1,"service_configuration",1),
            "budget":(-1,"authentication_failed",4),"cancel":(-2,"unknown",1),
            "deadline":(-4,"timeout",1),"partial":(-1,"network",1),
            "hook-stop":(-2,"unknown",1),"preexpired":(-2,"timeout",0),
            "cancelled":(-3,"cancelled",0),"nullable-error":(-1,"unknown",1),
            "wait-recover":(0,"unknown",1),"wait-exhausted":(-1,"profile_login_pending",0),
            "wait-reset":(0,"unknown",1),"wait-unavailable":(0,"unknown",1),
            "wait-ready":(0,"unknown",1),"login-code-403":(0,"unknown",2)}
        for name,(result,kind,count) in expected.items():
            line=next(line for line in output.splitlines() if line.startswith(f"case={name} "))
            fields=dict(part.split("=",1) for part in line.split())
            assert (int(fields["result"]),fields["kind"],Model.calls[name])==(result,kind,count),(line,Model.calls)
            assert fields["acquired"]==fields["released"],line
            if name != "nullable-error": assert int(fields["attempts"])==count,line
            if name in ("budget","wait-exhausted"):
                assert fields["retries"]=="3",line
            if name=="expired-again":assert fields["retries"]=="1",line
            if name.startswith("wait-"):
                assert fields["waits"]=="4" and fields["login"]=="3",line
            if name=="renew":assert fields["login"]=="1",line
        for name in ("renew","backoff-expiry","login-code-403"):
            assert Model.tokens[name]==["Bearer expired-fixture-token","Bearer fresh-fixture-token"],name
        assert Model.tokens["expired-again"]==["Bearer expired-fixture-token"]+["Bearer fresh-fixture-token"]
        record={"passed":True,"cases":expected,"http_requests":dict(Model.calls),"output":output[output.find("case="):output.find("probe_done=")],
            "scope":"loopback HTTP, real product completion, simulated authority; no website or private credentials"}
        if args.record:
            args.record.parent.mkdir(parents=True,exist_ok=True);args.record.write_text(json.dumps(record,indent=2)+"\n")
        print("Online token recovery, persistent connection recovery, cancellation and deadline: PASS")
    finally:
        server.shutdown();server.server_close();worker.join(timeout=3)

if __name__=="__main__":main()

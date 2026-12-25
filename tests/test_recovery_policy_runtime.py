"""Bounded online admission, cancellation and rejection policy through xwork."""
from __future__ import annotations

import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import tempfile
import threading
import time

from test_agent_runtime import ROOT, write_site
from test_model_runtime import run_probe


PROBE=r'''
#include "recovery-agent.h"

static bool Pin(xcancel *parent, MdoModelOnlineAccess *access)
{
    access->MemberId=7;
    access->Cancel=xrtCancelChild(parent);
    return access->Cancel!=NULL;
}

static bool Acquire(xcancel *parent,uint64 until,MdoModelOnlineAccess *access)
{
    (void)until;
    access->Token="loopback-only";
    return Pin(parent,access);
}
static void Release(MdoModelOnlineAccess *access,int status)
{
    (void)status;
    xrtCancelDestroy(access->Cancel);
}
static MdoModelLoginState Ready(void) {return MDO_MODEL_LOGIN_READY;}

void ServiceInit(XS_HostInfo* host)
{
    bool ok=MdoBootstrapInit(host) && MdoRecoveryRetryLimit()==10;
    ok=ok&&MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":2}}}")) &&
        !MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView("{\"schema_version\":1,\"patch\":{\"agent\":{\"recovery_retries\":101}}}")) &&
        MdoRecoveryRetryLimit()==2;
    MdoModelOnlineAuthority authority={getenv("POLICY_ORIGIN"),Acquire,Release,Ready,Pin};
    MdoModelManagerSetOnlineAuthority(&authority);
    xvalue* catalog=xrtJsonParse(xrtStrView(getenv("POLICY_CATALOG")));
    ok=ok&&MdoModelManagerSetOnlineCatalog(catalog);
    xrtValueRelease(catalog);
    cstr model="mdo-online.policy";
    uint8 stamp[32];
    ok=ok&&!MdoModelRecoveryStamp(model,MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS,stamp);
    #define RUN(name, status, kind, calls, waits) \
        ok=FixtureAttempt(name,model,MdoDeadlineAfterUs(5000000u),false,status,kind,calls,waits,0)&&ok
    RUN("unavailable",XWORK_RESULT_ERROR,"service_unavailable",3,2);
    RUN("after-failure",XWORK_RESULT_OK,"unknown",1,0);
    ok=FixtureAttempt("empty",model,MdoDeadlineAfterUs(5000000u),false,
        XWORK_RESULT_ERROR,"empty_response",2,0,1)&&ok;
    ok=FixtureAttempt("empty-recover",model,MdoDeadlineAfterUs(5000000u),false,
        XWORK_RESULT_OK,"unknown",2,0,1)&&ok;
    RUN("quota",XWORK_RESULT_ERROR,"service_quota_exceeded",1,0);
    RUN("quota-hint",XWORK_RESULT_ERROR,"service_quota_exceeded",1,0);
    RUN("balance",XWORK_RESULT_ERROR,"insufficient_balance",1,0);
    RUN("membership",XWORK_RESULT_ERROR,"membership_required",1,0);
    RUN("login",XWORK_RESULT_ERROR,"login_required",2,1);
    RUN("mixed",XWORK_RESULT_OK,"unknown",3,2);
    RUN("upstream-delay",XWORK_RESULT_OK,"unknown",2,1);
    ok=FixtureAttempt("stop",model,MdoDeadlineAfterUs(5000000u),true,
        XWORK_RESULT_CANCELLED,NULL,1,1,0)&&ok;
    /* Another run left a cooldown. Check membership/model isolation
     * and reject a deadline too short to reach the next legal exchange. */
    uint64 now=MdoMonotonicUs();
    ok=ok && MdoModelsCooldown(7,model,now,0)>now &&
        !MdoModelsCooldown(8,model,now,0) && !MdoModelsCooldown(7,"other",now,0);
    ok=FixtureAttempt("short",model,MdoDeadlineAfterUs(350000u),false,
        XWORK_RESULT_ERROR,"rate_limited",0,0,0)&&ok;
    RUN("cooled",XWORK_RESULT_OK,"unknown",1,1);
    #undef RUN
    printf("policy_passed=%d\nprobe_done=1\n",ok);
}
'''


class Endpoint(BaseHTTPRequestHandler):
    def log_message(self,*_):
        pass

    def do_POST(self):
        body=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages=body["messages"]
        name=messages[-1]["content"]
        if name.startswith("The previous generation had no visible answer"):
            assert messages[-1]["role"]=="user"
            name=messages[-2]["content"]
            assert messages[:-1]==self.server.originals[name]
            assert self.server.calls[name]==1
        elif name in ("empty","empty-recover"):
            assert name not in self.server.originals
            self.server.originals[name]=messages
        self.server.calls[name]+=1
        n=self.server.calls[name]
        self.server.times.setdefault(name,[]).append(time.monotonic())
        assert self.headers.get("Authorization")=="Bearer loopback-only"
        error={
            "unavailable":(503,"server_error"), "quota":(429,"upstream_quota_exceeded"),
            "quota-hint":(429,"upstream_quota_exceeded"),"balance":(402,"insufficient_balance"),
            "membership":(403,"membership_required"),"login":(401,"login_required"),
            "stop":(429,"rate_limit_exceeded"),
        }.get(name)
        if name=="upstream-delay" and n==1:
            error=(429,"rate_limit_exceeded")
        if name=="mixed" and n==2:
            error=(401,"login_required")
        if error:
            status,code=error
            data=json.dumps(dict(error=dict(code=code,message="fixture refusal"))).encode()
            mime="application/json"
        else:
            status,mime=200,"text/event-stream"
            partial=name=="mixed" and n==1
            empty=name=="empty" or (name=="empty-recover" and n==1)
            text="unfinished" if partial else "" if empty else "fixture ok"
            chunk=dict(choices=[dict(index=0,delta=dict(content=text),finish_reason=None if partial else "stop")])
            data=("data: "+json.dumps(chunk)+"\n\n"+("" if partial else "data: [DONE]\n\n")).encode()
        self.send_response(status)
        if name in ("quota-hint","upstream-delay","stop"):
            self.send_header("Retry-After-Ms","1100" if name=="stop" else "250")
        self.send_header("Content-Length",str(len(data)))
        self.send_header("Content-Type",mime)
        self.end_headers()
        self.wfile.write(data)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host",type=Path,default=ROOT/".build/host/xs.exe")
    args=parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1",0),Endpoint) as server, tempfile.TemporaryDirectory(
            prefix="recovery-policy-",dir=ROOT/".build") as raw:
        base=Path(raw)
        site=base/"site"
        write_site(site)
        shutil.copy2(ROOT/"tests/fixtures/recovery-agent.h",site/"recovery-agent.h")
        (site/"probe.c").write_text(PROBE,encoding="utf-8")
        catalog=dict(version="b"*64,models=[dict(id="policy",title="Policy",available=True,
            member_only=True,free=False,vision=False,output_limit_field="max_tokens",
            tool_calling=True,context_window=240128,max_output=16384,reasoning_efforts="none",
            default_protocol="chat",protocols=["chat"])])
        server.calls,server.times,server.originals=Counter(),{},{}
        threading.Thread(target=server.serve_forever,daemon=True).start()
        try:
            output=run_probe(args.host.resolve(),site,base/"home",dict(
                POLICY_ORIGIN=f"http://127.0.0.1:{server.server_port}",POLICY_CATALOG=json.dumps(catalog)),
                timeout_seconds=25)
        finally:
            server.shutdown()
        assert "policy_passed=1" in output,output[-2200:]
        counts={"unavailable":3,"after-failure":1,"empty":2,"empty-recover":2,"quota":1,"quota-hint":1,"balance":1,
                "membership":1,"login":2,"mixed":3,"upstream-delay":2,"stop":1,"cooled":1}
        assert server.calls==counts,server.calls
        times=server.times
        assert times["upstream-delay"][1]-times["upstream-delay"][0]>=.24
        assert times["cooled"][0]-times["stop"][0]>=1.09
        print("PASS online retry budget, quota refusal, credential and stream recovery, cooldown isolation, cancellation and deadline")


if __name__=="__main__":
    main()

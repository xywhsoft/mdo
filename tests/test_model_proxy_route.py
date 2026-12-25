"""Exercise product model leases across transport revision changes without sending a request."""
import argparse
import json
import os
from pathlib import Path
import tempfile
from unittest.mock import patch

from test_agent_runtime import ROOT, PROBE_SOURCE, run_probe, write_site


PROBE = PROBE_SOURCE.split("typedef struct ProbeOwner")[0] + r"""
static unsigned Failures;
#define CHECK(X) do { if(!(X)){ ++Failures; printf("lease_failed=%u %s\n",__LINE__,#X); } } while(0)

static bool SetProxy(const char* Json)
{
    char* Patch=xrtFormat("{\"schema_version\":1,\"patch\":{\"transport\":{\"proxy\":%s}}}",Json);
    bool Ok=Patch && MdoConfigImport(MDO_CONFIG_SETTINGS,xrtStrView(Patch));
    xrtFree(Patch);
    return Ok;
}

static void Release(xwork_model_route* Route)
{
    if(Route->Release)Route->Release(Route->pLease,XLLM_RESULT_CANCELLED,NULL,0,NULL);
    memset(Route,0,sizeof(*Route));
}

static bool Lease(MdoAgentOwner* Owner,xwork_model_route* Route,bool Owned)
{
    xwork_model_attempt Attempt={0};
    xllm_error Error={0};
    Attempt.sModel=Owner->Routes->WireModel;
    Attempt.uDeadline=XLLM_DEADLINE_NEVER;
    bool Ok=MdoAgentsAcquireModel(Owner,&Attempt,Route,&Error);
    if(!Ok){printf("acquire_error=%s code=%d message=%s\n",Error.sProviderCode,Error.eCode,Error.sMessage);return false;}
    MdoAgentModelLease* Lease=Route->pLease;
    MdoModelLease* Provider=Lease?Lease->Provider.pLease:NULL;
    return Route->pClient && Route->Release && Provider &&
        (Owned ? Provider->Owned==Route->pClient && Route->pClient!=Owner->Routes->Client :
                 !Provider->Owned && Route->pClient==Owner->Routes->Client);
}

void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    char Why[512]={0};
    CHECK(MdoHomeInit() && MdoExtensionsInit() && MdoExtensionsSeedBuiltins(Why) &&
        MdoProjectLifecycleInit() && MdoConfigInit() && MdoModelManagerInit());
    MdoAgentOwner Owner={0};
    MdoAgentRoute Routes[2]={{0}};
    Owner.Models=MdoModelCatalogSnapshot();
    Owner.RouteLock=xrtMutexCreate();
    Owner.InstanceLock=xrtMutexCreate();
    Owner.Routes=Routes;Owner.RouteCount=1;
    Routes[0].ModelId=Routes[0].WireModel="ornith-1.5-35b";
    Routes[0].Protocol=MDO_MODEL_PROTOCOL_OPENAI_CHAT_COMPLETIONS;
    Routes[0].ReasoningEffort="medium";Routes[0].MaxOutputTokens=1024;
    Owner.RootModel.Info.Id=Routes[0].ModelId;
    Owner.RootModel.Protocol=Routes[0].Protocol;
    Owner.RootModel.MaxOutputTokens=1024;
    strcpy(Owner.RootModel.ReasoningEffort,"medium");
    CHECK(SetProxy("{\"kind\":\"none\"}"));
    xwork_model_route Original={0},Next={0},Parallel={0};
    CHECK(Lease(&Owner,&Original,false));
    xllm_client* Cached=Original.pClient;
    uint64 Revision=Routes[0].ClientTransportRevision;
    CHECK(Cached && Lease(&Owner,&Next,false) && Next.pClient==Cached);
    Release(&Next);
    CHECK(SetProxy("{\"kind\":\"system\"}"));
    CHECK(MdoModelUsesSystemProxy(Owner.Models,Routes[0].ModelId));
    CHECK(Lease(&Owner,&Next,true) && Lease(&Owner,&Parallel,true) && Next.pClient!=Parallel.pClient);
    Release(&Next);Release(&Parallel);
    CHECK(SetProxy("{\"kind\":\"socks5\",\"host\":\"127.0.0.1\",\"port\":1080}"));
    CHECK(Lease(&Owner,&Next,true));
    Release(&Next);
    CHECK(SetProxy("{\"kind\":\"socks5\",\"host\":\"127.0.0.1\",\"port\":1080,\"user\":\"qa\","
                   "\"credential\":{\"secret_ref\":\"env:MDO_ABSENT_PROXY_SECRET\"}}"));
    CHECK(!Lease(&Owner,&Next,true) && !Next.pClient);
    Release(&Next);
    CHECK(SetProxy("{\"kind\":\"none\"}"));
    CHECK(Lease(&Owner,&Next,true));
    Release(&Next);
    CHECK(Original.pClient==Cached && Cached==Routes[0].Client && Routes[0].ClientTransportRevision==Revision);
    Routes[1]=Routes[0]; Owner.RouteCount=2;
    CHECK(!Lease(&Owner,&Next,false));
    Release(&Next);Release(&Original);
    xllmClientDestroy(Cached);
    xrtMutexDestroy(Owner.RouteLock);xrtMutexDestroy(Owner.InstanceLock);
    MdoModelCatalogRelease(Owner.Models);
    MdoModelManagerUnit();MdoConfigUnit();MdoProjectLifecycleUnit();MdoHomeUnit();
    printf("lease_failures=%u\nprobe_done=1\n",Failures);fflush(stdout);
}
void ServiceUnit(XS_HostInfo* Host){(void)Host;}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="model-route-", dir=ROOT / ".build") as raw:
        site = Path(raw) / "site"
        write_site(site)
        path = site / "default-home/config/defaults.json"
        config = json.loads(path.read_text(encoding="utf-8"))
        config["models"]["providers"][0]["endpoints"]["chat_completions"] = "https://127.0.0.1:9/v1/chat/completions"
        config["models"]["items"][0]["proxy"] = {"kind": "global"}
        path.write_text(json.dumps(config), encoding="utf-8")
        (site / "probe.c").write_text(PROBE, encoding="utf-8")
        with patch.dict(os.environ, {"MDO_ORNITH_API_KEY": "fixture-only"}):
            os.environ.pop("MDO_ABSENT_PROXY_SECRET", None)
            result = run_probe(args.host.resolve(), site, Path(raw) / "home")
        assert "lease_failures=0" in result and "acquire_error=model_route" in result, result
    print("Agent proxy refresh, separate leases, ambiguous routes and shared client lifetime: PASS")


if __name__ == "__main__":
    main()

"""Replace a recovery checkpoint between lookup and open in a disposable XS."""
import argparse
from pathlib import Path
import tempfile

from test_run_manager_runtime import ROOT, run_probe, write_site


PROBE = r'''
static const char* Replacement;
#define ServiceInit FixtureProductServiceInit
#define ServiceUnit FixtureProductServiceUnit
#include "generated/mdo_unity.c"
#undef ServiceInit
#undef ServiceUnit
bool MdoUpdateBlocked(void) { return false; }
bool MdoUpdateInstalling(void) { return false; }

#define REQUIRE(x) do { if (!(x)) { printf("failed at %d: %s\n",__LINE__,#x); return false; } } while(0)
static bool Probe(void) {
    MdoTurnRecovery V={0}, Out={0};
    char Path[MDO_SESSION_PATH_CAPACITY], Small[1024], Large[1024];
    strcpy(V.Id,"turn"); strcpy(V.Attempt,"attempt"); strcpy(V.State,"running");
    strcpy(V.Action,"continue"); strcpy(V.Reason,"running");
    V.Calls=1;
    REQUIRE(MdoTurnEncode(&V,Small)>0);
    V.Calls=12345; V.Tokens=123456;
    REQUIRE(MdoTurnEncode(&V,Large)>0);
    REQUIRE(MdoTurnPath("default","sample",Path));
    REQUIRE(MdoHomeAtomicWrite(Path,Small,strlen(Small),false));
    Replacement=Large;
    REQUIRE(MdoTurnRead("default","sample",&Out) && Out.Calls==12345 && Out.Tokens==123456);
    Replacement=Small;
    REQUIRE(MdoTurnRead("default","sample",&Out) && Out.Calls==1 && Out.Tokens==0);
    REQUIRE(MdoHomeRemove(Path,false) && MdoTurnLedgerPath("default","sample",Path));
    REQUIRE(MdoHomeAtomicWrite(Path,Small,strlen(Small),false));
    Replacement=Large;
    REQUIRE(MdoTurnRead("default","sample",&Out) && Out.Calls==12345 && !strcmp(Out.State,"paused"));
    Replacement="{";
    REQUIRE(!MdoTurnRead("default","sample",&Out) && !Out.Id[0]);
    char TooBig[1025];
    memset(TooBig,' ',1024); memcpy(TooBig,Small,strlen(Small)); TooBig[1024]=0;
    Replacement=TooBig;
    REQUIRE(!MdoTurnRead("default","sample",&Out) && !Out.Id[0]);
    return true;
}
void ServiceInit(XS_HostInfo* Host) {
    bool Ok=MdoHomeInit() && Probe();
    MdoHomeUnit();
    printf("turn_snapshot=%d\nprobe_done=1\n",Ok); fflush(stdout);
}
void ServiceUnit(XS_HostInfo* Host) { (void)Host; }
'''


def check(host):
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="turn-snapshot-", dir=ROOT / ".build") as raw:
        base = Path(raw)
        site = base / "site"
        write_site(site)
        (site / "probe.c").write_text(PROBE, encoding="utf-8")
        path = site / "src/runs/turn_store.inc.c"
        source = path.read_text(encoding="utf-8")
        anchor = "    xfile File = MdoHomeOpenRead(Path);"
        assert source.count(anchor) == 1
        path.write_text(source.replace(anchor, """
    if (Replacement && !MdoHomeAtomicWrite(Path,Replacement,strlen(Replacement),false)) return false;
""" + anchor), encoding="utf-8")
        output = run_probe(host.resolve(), site, base / "home")
        assert "turn_snapshot=1" in output, output[-1800:]
        print("PASS replacement, ledger fallback and invalid checkpoint bounds")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

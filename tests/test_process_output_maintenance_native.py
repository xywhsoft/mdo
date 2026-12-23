"""Exercise incremental log collection on isolated, idle session directories."""
import argparse
import json
from pathlib import Path
import tempfile
import time

from native_product_runner import product


ROOT = Path(__file__).resolve().parents[1]
CONTRACT = r'''
xvalue* QaProductContract(const xvalue* P,xvfs V){
    xvalue* Result=xrtValueObject();
    bool Home=QaProductHome(SdkField(P,"root"),SdkField(P,"app"),V);
    unsigned Batches=0;
    bool More=Home;
    while (More && Batches<20) {
        More=MdoSessionCollectProcessOutputs(1048576,86400);
        ++Batches;
    }
    xrtValueObjectSetNew(Result,XRT_STR_LITERAL("home"),xrtValueBool(Home));
    xrtValueObjectSetNew(Result,XRT_STR_LITERAL("bounded"),xrtValueBool(Batches>1 && !More));
    xrtValueObjectSetNew(Result,XRT_STR_LITERAL("closed"),
        xrtValueBool(!g_MdoSessions.OutputSessions && !g_MdoSessions.OutputProjects));
    if (Home) MdoHomeUnit();
    return Result;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True)
    parser.add_argument("--home", type=Path, required=True)
    parser.add_argument("--project", default="default")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT / ".build") as tmp:
        base = Path(tmp)
        fixture = base / "home"
        sessions = fixture / "sessions"
        now = int(time.time() * 1000)

        def log(project, session, timestamp):
            folder = sessions / project / session / "artifacts" / "process" / ("a" * 32)
            folder.mkdir(parents=True)
            (folder / ".receipt.json").write_text(json.dumps({
                "format": 1, "limit": 65536, "ended_ms": timestamp,
            }), encoding="ascii")
            path = folder / "stdout.log"
            path.write_bytes(b"fixture")
            return path

        old = [log("project" + str(i % 3), f"idle{i}", 1) for i in range(19)]
        keep = [log("default", "recent", now), log(".invalid", "skipped", 1),
                log("default", ".skipped", 1)]
        missing = sessions / "default" / "empty"
        missing.mkdir()
        invalid = log("default", "unknown", 1)
        invalid.with_name(".receipt.json").write_bytes(b"invalid")
        keep.append(invalid)
        extra = old[-1].with_name("unrelated.txt")
        extra.write_bytes(b"fixture")
        keep.append(extra)
        result = product(args, fixture, CONTRACT, base / "result.json")
        assert result == {"home": True, "bounded": True, "closed": True}, result
        assert not (missing / "artifacts").exists()
        assert not any(path.exists() for path in old)
        assert all(path.read_bytes() == b"fixture" for path in keep)
    print("PASS incremental process output collection, idle sessions and unrelated files")


if __name__ == "__main__":
    main()

"""Stop disposable TCC hosts at durable boundaries. No test hooks in product."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import time

from service_fixture import free_port, isolated, until
from test_service_access_runtime import change, provision
from test_service_runs_runtime import submit, task, finished, http


# Markers are added to a temporary copy of the unity build only.
POINTS = {
    "pre_intent": ("service/runs.c", "    MdoTurnSubmission Input="),
    "intent": ("service/sessions.c", "    if (!Entry) {\n        xvalue* Items ="),
    "reservation": ("service/sessions.c", "    if (!MdoServiceNativeSession(P,Agent,Id,Title,"),
    "bound": ("service/runs.c", "    if (T->Repeated) {\n        xvalue* Prior=NULL;"),
    "index": ("service/index.inc.c", "    xrtValueRelease(Page);\n    return Ok;\n}\n\nstatic bool MdoServiceDecimal"),
    "staging": ("service/runs.c", "    Input.Text=xrtStrView(Prompt);"),
    "published": ("service/runs.c", "    return MdoServiceSealJob(Id,T->Intent)"),
    "claim": ("application/turn_start.c", "    bool Started = MdoRunStartWithOutcome("),
    "reserved": ("runs/manager.c", "    RuntimeOptions.PrepareNewTurn ="),
    "prepared": ("runs/manager.c", "    if (!Member && !MdoTurnSave(Reserved.ProjectId"),
    "launch": ("runs/manager.c", "    if ( !MdoAgentRunStart(Run, Error) )"),
    "settling": ("service/job.c", "    Ok = Ok && MdoServiceJobWrite(Work->Id,true,Record);"),
    "settled": ("service/job.c", "    xrtValueRelease(Usage);"),
}

REPLAYABLE = {"pre_intent", "intent", "reservation", "bound", "index", "staging", "published", "settled"}


def inject(f):
    for name, (file, anchor) in POINTS.items():
        path = f.base / "src" / file
        source = path.read_text(encoding="utf-8")
        assert source.count(anchor) == 1, anchor
        hook = f'''    {{ xfileinfo stat; bool exists=false;
      if (MdoHomeExternalStat("service/break-{name}", &exists, &stat) && exists) {{
        (void)MdoHomeAtomicWrite("service/paused-{name}","1",1,false);
        xrtSleep(30000);
      }}
    }}
'''
        path.write_text(source.replace(anchor, hook + anchor), encoding="utf-8")


def check(host, names):
    with isolated(host, prepare=inject) as f, ThreadPoolExecutor(max_workers=1) as pool:
        port = free_port()
        app, _, key = provision(f)
        change(f,"configure",enabled=True,port=port)
        directory = f.home / "service/apps" / app["id"]
        for position, name in enumerate(names):
            before = len(f.model.calls)
            marker = f.home / "service" / ("break-"+name)
            marker.touch()
            body = dict(input="fixture "+name, external_id=name)
            pending = pool.submit(submit, port,key,name,body)
            until((f.home / "service" / ("paused-"+name)).exists)
            if name=="published":
                # Give a woken dispatcher a chance to observe the unsealed item.
                time.sleep(.4)
                assert len(f.model.calls)==before
            f.stop()
            pending.exception(timeout=3)  # Connection closed or reply already sent.
            marker.unlink()
            f.start()
            if name in {"index", "staging"}:
                # An index page can reach disk before the visibility watermark.
                runs = http(port, key, "/service/v1/runs?limit=50")["items"]
                assert len(runs) == position + (name == "staging"), (name, len(runs))
            complete = name == "settled"
            resp = submit(port,key,name,body,200 if complete else 202)
            run = resp["run_id"]
            if name in REPLAYABLE:
                view = finished(port,key,run)
                assert view["status"] == "succeeded", view
                assert view["usage"]["model_calls"] == 1
            else:
                time.sleep(.5)
                view = task(port,key,run)
                assert view["status"] in {"paused","reconciling"}, view
            assert len(f.model.calls)-before == int(name in REPLAYABLE or name == "settling"), name
            index = json.loads((directory / "pending.json").read_bytes())
            assert index["total"] == position + 1 and index["items"].count(run) == 1, name
            page = json.loads((directory / "runs/0.json").read_bytes())
            assert page[str(position)] == run and list(page.values()).count(run) == 1, name
            print(name,view["status"],"PASS", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("points", nargs="*")
    args = parser.parse_args()
    check(args.host, args.points or POINTS)

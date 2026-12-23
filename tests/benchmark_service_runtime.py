"""Offline A/B comparison. The baseline must already have a matching generated unity file."""
import argparse
from contextlib import contextmanager
from concurrent.futures import ThreadPoolExecutor
import ctypes
import json
import math
import os
from pathlib import Path
import socket
import subprocess
import threading
import time

import test_api_runtime
from test_conversation_faults_native import record, line
from service_fixture import ROOT, isolated, free_port, until
from test_service_access_runtime import ADMIN, change, provision


def p95(samples):
    return round(sorted(samples)[math.ceil(.95*len(samples))-1],2)


def memory(process):
    if os.name == "nt":
        class Counters(ctypes.Structure):
            _fields_=[("size",ctypes.c_uint32), ("faults",ctypes.c_uint32),
                      ("peak",ctypes.c_size_t), ("current",ctypes.c_size_t),
                      ("other",ctypes.c_size_t*6)]
        b=Counters()
        b.size=ctypes.sizeof(b)
        assert ctypes.windll.psapi.GetProcessMemoryInfo(ctypes.c_void_p(int(process._handle)),ctypes.byref(b),b.size)
        return b.peak//1024,b.current//1024
    entries=Path(f"/proc/{process.pid}/status").read_text().splitlines()
    return tuple(int(next(row.split()[1] for row in entries if row.startswith(key))) for key in ("VmHWM:","VmRSS:"))


def long_history(f):
    sid=f.session()
    f.stop()
    file=f.home/"sessions/default"/sid/"ui-events.jsonl"
    with file.open("wb") as stream:
        for turn in range(1,501):
            for index,(kind,text) in enumerate([(0,"Question "+str(turn)),
                    (2,"## Reply "+str(turn)+"\n\n" + ("Markdown **fixture** for scrolling. " * 42)),(4,""),(10,"")]):
                item=record(sid,(turn-1)*4+index+1,kind,text)
                item.update(project_id="default",run_id=turn,agent_turn=turn,user_message_sequence=turn if not index else 0)
                stream.write(line(item))
    f.start()
    return sid


def browser_test(f, browser, sid):
    url=f"http://127.0.0.1:{f.port}/#/projects/default/sessions/{sid}"
    report=json.loads(subprocess.check_output(["node",str(ROOT/"tests/queue_browser_driver.mjs"),str(browser),
        str(f.base/"profile"),url,"1366",str(f.base/"qa.png"),str(ROOT/"tests/service_scroll_browser.js"),"desktop"],
        timeout=48))
    assert report.pop("passed"),report
    return report


@contextmanager
def saturated(f,port):
    # Occupy all six external workers with slow HTTP readers. Renew before
    # header timeout. There are no requests outside the disposable instance.
    quit_event=threading.Event()
    def worker():
        while not quit_event.is_set():
            with socket.create_connection(("127.0.0.1",port),timeout=3) as s:
                s.sendall(b"GET /service/v1/me HTTP/1.1\r\nHost: localhost\r\n")
                quit_event.wait(5)
    with ThreadPoolExecutor(max_workers=6) as pool:
        jobs=[pool.submit(worker) for _ in range(6)]
        try:
            until(lambda:f.ui("GET",ADMIN)["connections"]==6,6)
            yield
        finally:
            quit_event.set()
            for job in jobs:
                job.result()


def measure(f,count):
    submit,stop,first=[],[],[]
    for i in range(count+1):
        path="/projects/default/sessions/"+f.session()
        f.model.hold=True
        f.model.started.clear()
        f.model.release.clear()
        start=time.perf_counter()
        run=f.ui("POST",path+"/runs",dict(prompt=f"control {i}"),202)["id"]
        sent=time.perf_counter()
        until(lambda:f.ui("GET",path+"/events?limit=1")["items"])
        event=time.perf_counter()
        assert f.model.started.wait(5)
        before=time.perf_counter()
        f.ui("DELETE","/runs/"+run)
        after=time.perf_counter()
        f.model.release.set()
        assert f.finished(run)["state"]=="cancelled"
        if i:
            submit.append((sent-start)*1000)
            stop.append((after-before)*1000)
            first.append((event-start)*1000)
    queue="/projects/default/sessions/"+f.session()+"/queue"
    start=time.perf_counter()
    calls=len(f.model.calls)
    for i in range(10):
        item=f"{i+1:032x}"
        f.ui("POST",queue,dict(id=item,text=f"queue {i}",managed=True,first=False),201)
    until(lambda:not f.ui("GET",queue)["items"],45)
    assert f.finished(f.ui("GET",queue+"/"+item)["run_id"])["state"]=="succeeded"
    assert len(f.model.calls)-calls==10
    return dict(n=count,submit_p95_ms=p95(submit),stop_p95_ms=p95(stop),first_event_p95_ms=p95(first),
                turns_per_second=round(10/(time.perf_counter()-start),2))


def scenario(args,mode):
    from contextlib import nullcontext
    test_api_runtime.ROOT=args.baseline.resolve() if mode=="before" else ROOT
    with isolated(args.host) as f:
        sid=long_history(f)
        port=free_port()
        if mode in ("idle","full"):
            provision(f)
            change(f,"configure",enabled=True,port=port)
        report={"mode":mode,"initial_kib":memory(f.child)[1]}
        with saturated(f,port) if mode=="full" else nullcontext():
            report.update(measure(f,args.count))
            report.update(browser_test(f,args.browser,sid))
        start=time.perf_counter()
        if mode=="full":
            until(lambda:not f.ui("GET",ADMIN)["connections"])
            report["disconnect_ms"]=round((time.perf_counter()-start)*1000,2)
        time.sleep(.5)
        report["peak_kib"],report["settled_kib"]=memory(f.child)
        return report


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    parser.add_argument("--baseline",type=Path,required=True)
    parser.add_argument("--browser",type=Path,default=Path("C:/Program Files/Google/Chrome/Application/chrome.exe"))
    parser.add_argument("--count",type=int,default=20)
    parser.add_argument("modes",nargs="*")
    args=parser.parse_args()
    for mode in args.modes or ["before","off","idle","full"]:
        print(json.dumps(scenario(args,mode)),flush=True)

"""Run against the native group transaction, with no live account."""
import argparse
import hashlib
import json
import os
import tempfile
import zipfile
from contextlib import contextmanager
from pathlib import Path

from test_interpreter_packed import ROOT, site, start, stop, request, wait_bootstrap, release_packed_copies, write, tool


@contextmanager
def server(base, packed, home, with_port=False):
    directory,port=site(base,"site",packed)
    proc=start(directory,packed,home,{**os.environ,"USE_WEBVIEW":"0","MDO_PLUGINS_DISABLED":"1"})
    def api(action, reject=False, **data):
        code,reply=request(port,"POST","/api/v1/ecosystem",dict(action=action,**data),timeout=90)
        assert code==(422 if reject else 200),(code,str(reply)[:600])
        return reply if reject else reply["data"]
    try:
        assert wait_bootstrap(proc,port,directory/"packed.log")[0]==200
        yield (api,port) if with_port else api
    finally:
        stop(proc)
        release_packed_copies(directory/packed.name)


def apply(api, plan, reject=False):
    assert plan["ready"],plan["issues"]
    return api("apply_plan",plan_id=plan["id"],revision=plan["revision"],trust_code=True,reject=reject)


def suite(home, name):
    root=home/"suites"/name
    root.mkdir(parents=True)
    parts=[]
    for key in ["shared",name]:
        ref="external-tool:qa."+key
        deps=[] if key=="shared" else [dict(id="external-tool:qa.shared")]
        manifest=dict(id=ref,name=key,alias=key,entry="tool.json",kind="external-tools",version="1.0",
                      platforms=["any"],dependencies=deps)
        path=root/(key+".zip")
        with zipfile.ZipFile(path,"w",zipfile.ZIP_DEFLATED) as z:
            for k,v in {"extension.json":json.dumps(manifest),"tool.json":json.dumps(dict(command=key,program="test.exe",prompt="test")),"test.exe":"test"}.items():
                z.writestr(zipfile.ZipInfo(k),v)
        parts.append(dict(id=ref,name=key,archive=path.name,sha256=hashlib.sha256(path.read_bytes()).hexdigest(),optional=key==name))
    write(root/"suite.json",dict(id=name,name=name,components=parts))
    return root


def run(packed):
    with tempfile.TemporaryDirectory(dir=ROOT/".build") as temp:
        base=Path(temp)
        home=base/"home"
        a=suite(home,"first")
        suite(home,"second")
        with server(base,packed,home) as api:
            assert "first" in api("suites")
            api("suite_plan",suite="../first",reject=True)
            api("suite_plan",suite="first",selected=["bad"],reject=True)
            assert len(api("suite_plan",suite="first",selected=[])["items"])==1
            plan=api("suite_plan",suite="first")
            path=a/"first.zip"
            data=path.read_bytes()
            path.write_bytes(b"changed")
            apply(api,plan,reject=True)
            assert not api("suites")["first"].get("installed")
            path.write_bytes(data)
            apply(api,api("suite_plan",suite="first"))
            plan=api("suite_plan",suite="second")
            assert [i["operation"] for i in plan["items"][:2]]==["flags","install"],[(i["id"],i["operation"]) for i in plan["items"]]
            apply(api,plan)
            plan=api("suite_plan",suite="first",uninstall=True)
            assert {i["id"] for i in plan["items"] if i["operation"]=="remove"}=={"external-tool:qa.first"}
            apply(api,plan)
            assert len(api("suites")["second"]["installed"])==2
            assert not api("suites")["first"].get("installed")
            plan=api("suite_plan",suite="second",uninstall=True)
            assert len(plan["items"])==2 and all(i["operation"]=="remove" for i in plan["items"])
            file=home/"external-tools"/plan["items"][0]["directory_id"]/"test.exe"
            file.write_bytes(b"local edit")
            api("suite_plan",suite="second",uninstall=True,reject=True)
            file.write_bytes(b"test")
            write(tool(home,"other",dict(command="other",program="test.exe"),["shared"])/"test.exe","other")
            plan=api("suite_plan",suite="second",uninstall=True)
            assert {i["id"] for i in plan["items"] if i["operation"]=="remove"}=={"external-tool:qa.second"}
            apply(api,plan)
            assert not api("suites")["second"].get("installed")
    print("PASS suite preview, partial choice, archive tamper, shared dependency, edits and removal")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--packed",type=Path,required=True)
    run(parser.parse_args().packed.resolve())

"""Exercise the actual portable command registry with a private Python package."""
import argparse
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path
from test_packed_home_lease import ROOT, site, start, stop, request, wait_bootstrap, release_packed_copies


def write(path, data):
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_text(data if isinstance(data, str) else json.dumps(data), encoding="utf-8")


def tool(home, name, config, deps=(), version="1.0.0"):
    folder = home / "external-tools" / ("directory-" + name)
    write(folder / "extension.json", dict(kind="external-tools", id="external-tool:qa."+name,
          name=name, alias=name, entry="tool.json", platforms=["any"], version=version,
          dependencies=[dict(id="external-tool:qa."+dep) if isinstance(dep, str) else dep for dep in deps]))
    write(folder / "tool.json", dict(prompt="Fixture", **config))
    return folder


def python_tool(home):
    p = tool(home, "runtime", {"command":"qapython", "program":"python/python.exe"}, version="3.13.7+pip.26.3")
    shutil.copytree(ROOT/"tools/runtime/windows-x86_64/python",p/"python")
    # The distribution removes upstream ._pth when preparing the portable interpreter.
    (p/"python/python313._pth").unlink(missing_ok=True)
    return p


def run(packed):
    with tempfile.TemporaryDirectory(dir=ROOT/".build") as temp:
        base = Path(temp)
        home = base / "Home 中文"
        runtime=python_tool(home)/"extension.json"
        write(runtime,{**json.loads(runtime.read_text()),"runtime_abi":"cp313"})
        constraint=dict(id="external-tool:qa.runtime",min_version="3.13.7",max_version_exclusive="3.14",abi="cp313")
        cfg = dict(command="qaread", aliases=["qaalias"], interpreter=dict(ref="external-tool:qa.runtime",export="qapython"),
                   script="nested/test file.py", python_paths=["private"])
        for name,dep,mod in [("reader",[constraint],{}),
                             ("old",[{**constraint,"min_version":"3.13.8"}],{}),
                             ("next",[{**constraint,"min_version":"3.12","max_version_exclusive":"3.13.7"}],{}),
                             ("mismatch",[{**constraint,"abi":"cp312"}],{}),
                             ("malformed",[{**constraint,"min_version":"1.a"}],{}),("bad",[],{}),("missing",["runtime"],{"python_paths":["absent"]}),
                             ("escape",["runtime"],{"python_paths":["../escape"]}),("wrong",["runtime"],{"interpreter":dict(ref="external-tool:qa.runtime",export="python")})]:
            root = tool(home,name,{**cfg,**mod,**({} if name=="reader" else dict(command=name,aliases=[]))},dep)
            write(root/"private/probe.py","answer=42\n")
            write(root/"nested/test file.py","import sys,json,probe,os\nprint(json.dumps([probe.answer,sys.argv[1:],os.getcwd(),sys.flags.isolated]))")
        write(base/"probe.py","raise RuntimeError('working directory leaked')")
        directory,port = site(base,"site",packed)
        env = {**os.environ,"USE_WEBVIEW":"0","MDO_PLUGINS_DISABLED":"1"}
        process = start(directory,packed,home,env)
        def check(folder):
            state=json.loads((folder/"data/external-tools/state.json").read_text(encoding="utf-8"))
            commands=state["commands"]
            assert "qaread" in commands, [(i["alias"],i.get("error"),i.get("enabled")) for i in state["items"]]
            assert not {"old","next","mismatch","malformed","bad","missing","escape","wrong"}.intersection(commands)
            assert commands["qaread"]["target"]=="external-tools/directory-runtime/python/python.exe"
            for name in ("qaread","qaalias"):
                args=["", "x & y", "中文", "a'\"b"]
                result=subprocess.check_output([folder/"data/external-tools/bin"/(name+".exe"),*args],
                    cwd=base,env={**env,"PYTHONPATH":str(base)},timeout=15)
                assert json.loads(result)==[42,args,str(base),1],result
            assert not list((folder/"external-tools/directory-reader").rglob("*.pyc"))
        try:
            assert wait_bootstrap(process,port,directory/"packed.log")[0]==200
            check(home)
            for op in ("disable","enable"):
                ref = "external-tool:qa." + ("runtime" if op=="disable" else "reader")
                status,reply = request(port,"POST","/api/v1/ecosystem",dict(action="dependency_plan",ref=ref,operation=op,cascade=True))
                assert status==200,reply
                plan=reply["data"]
                status,reply = request(port,"POST","/api/v1/ecosystem",dict(action="apply_plan",plan_id=plan["id"],revision=plan["revision"],trust_code=True))
                assert status==200,reply
                if op=="disable":
                    assert not (home/"data/external-tools/bin/qaread.exe").exists()
        finally:
            stop(process)
            release_packed_copies(directory/packed.name)
        moved=base/"Moved Home"
        assert moved.resolve().parent==base.resolve() and home.resolve().parent==base.resolve()
        home.rename(moved)
        check(moved)
    print("PASS interpreter dependencies, aliases, argv, isolation, cascade and relocation")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--packed", type=Path, required=True)
    run(parser.parse_args().packed.resolve())

"""Exercise a released-format suite through mdo's real server and generated launchers."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from zipfile import ZipFile
from test_suites_packed import server,apply
from test_interpreter_packed import ROOT, python_tool, write, request


def digest(path):
    return hashlib.sha256(path.read_bytes()).digest()


def check_suite(base, packed, package):
    home=base/"Office 中文"
    py=python_tool(home)
    meta=py/"extension.json"
    write(meta,{**json.loads(meta.read_text("utf-8")), "id":"external-tool:mdo.python","alias":"python"})
    config=py/"tool.json"
    write(config,dict(program="python/python.exe",commands=[dict(name="python",entry="python/python.exe",args=[])],
                      prompt="Private runtime"))
    original={f.relative_to(py):digest(f) for f in py.rglob("*") if f.is_file()}
    with ZipFile(package) as z:
        z.extractall(home)
    with server(base,packed,home,with_port=True) as (api,port):
        plan=api("suite_plan",suite="mdo.office")
        assert len(plan["items"])==4 and plan["ready"], str(plan.get("issues"))[:400]
        receipt=apply(api,plan)
        assert receipt.get("runtime_ready") is not False,str(receipt)[:800]
        print("PASS installation with existing Python",flush=True)
        code,skills=request(port,"GET","/api/v1/skills?project=default",timeout=30)
        assert code==200,skills
        ids={i["id"] for i in skills["data"]["items"]}
        assert {"word","excel","pptx"}<=ids,ids
        for skill in ("word","excel","pptx"):
            code,res=request(port,"POST","/api/v1/skills/invoke?project=default",dict(id=skill,arguments="report"),timeout=30)
            assert code==200 and "office " in res["data"]["text"],str(res)[:300]
        print("PASS discovery and invocation of 3 skills",flush=True)
        bin_path=home/"data/external-tools/bin/office.exe"
        assert bin_path.is_file()
        exercise([str(bin_path)],base)
        shutil.move(home/"suites/mdo.office",base/"removed-manifest")
        plan=api("suite_plan",suite="mdo.office",uninstall=True)
        assert len(plan["items"])==4 and all(i["operation"]=="remove" for i in plan["items"])
        apply(api,plan)
        assert not bin_path.exists()
        assert {f.relative_to(py):digest(f) for f in py.rglob("*") if f.is_file()}==original
        print("PASS removal without source and unchanged interpreter",flush=True)


def exercise(command, base):
    def run(*args, bad=False, raw=False):
        proc=subprocess.run([*command,*map(str,args)],capture_output=True,cwd=base,timeout=60)
        assert (proc.returncode!=0)==bad,(args,proc.returncode,proc.stderr.decode("utf-8","replace")[-800:])
        if not bad:
            return proc.stdout.decode("utf-8").strip() if raw else json.loads(proc.stdout)

    good=run("help")
    for ext in ["docx","xlsx","pptx"]:
        old=base/("原始 文件."+ext)
        new=base/("编辑."+ext)
        spec=base/"spec.json"
        write(spec,good["create"][ext])
        assert run("create",old,"--spec",spec)["verified"]
        before=digest(old)
        run("create",old,"--spec",spec,bad=True)
        run("inspect",old)
        write(spec,good["edit"][ext])
        run("edit",old,"--spec",spec,"--output",new)
        assert run("validate",new)["verified"]
        data=run("extract",new)
        if ext=="docx":
            assert data["paragraphs"][0]=="Title" and data["tables"][0][0][0]=="Item"
        elif ext=="xlsx":
            sheet=data["sheets"][0]
            assert sheet["cells"]["B2"]==22 and sheet["cells"]["B3"]=="=SUM(B2:B2)" and sheet["formulas"]==["B3"]
        else:
            assert data["slides"][0]["title"]=="New title"
            assert data["slides"][1]["shapes"][-1]["series"]["North"]==[10,20]
        assert before==digest(old)
        write(spec,{"bogus":1})
        invalid=base/("invalid."+ext)
        run("edit",old,"--spec",spec,"--output",invalid,bad=True)
        assert not invalid.exists()
        write(invalid,"broken")
        run("validate",invalid,bad=True)
        print("PASS",ext,"create inspect edit validate extract no-overwrite invalid input",flush=True)
    write(base/"script.py","import sys,docx,pptx,openpyxl,xlsxwriter,PIL,lxml\nprint(sys.argv[1])")
    assert run("python","script.py","hello 中文",raw=True)=="hello 中文"
    write(spec,{"paragraphs":["甲"*5500]})
    run("create","long.docx","--spec",spec)
    large=run("extract","long.docx")
    assert json.loads(Path(large["path"]).read_text("utf-8"))["paragraphs"]==["甲"*5500]
    print("PASS private Python, Unicode argv and complete long output",flush=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--packed",type=Path,required=True)
    parser.add_argument("--package",type=Path,required=True)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT/".build") as tmp:
        check_suite(Path(tmp),args.packed.resolve(),args.package.resolve())

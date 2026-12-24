"""Run under Linux/WSL with the portable musl Python shipped by mdo."""
from pathlib import Path
import sys
import tempfile
import zipfile
from test_office_packed import exercise, ROOT

if __name__=="__main__":
    package=Path(sys.argv[1])
    interpreter=ROOT/"tools/runtime/linux-x86_64/python/bin/python3"
    with tempfile.TemporaryDirectory() as tmp:
        base=Path(tmp)
        with zipfile.ZipFile(package) as source:
            source.extractall(base)
        tool=base/"Office 中文"
        with zipfile.ZipFile(base/"suites/mdo.office/office.zip") as archive:
            archive.extractall(tool)
        # Match the private path and isolation flags of the generated wrapper.
        launch="import sys,runpy;sys.path[:0]=sys.argv[1:3];del sys.argv[:3];runpy.run_path(sys.argv[0],run_name='__main__')"
        exercise(["sh",str(interpreter),"-I","-B","-S","-X","utf8","-c",launch,str(tool/"packages"),
                  str(tool),str(tool/"office.py")],base)

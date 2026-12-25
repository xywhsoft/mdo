"""Exercise the ABI 2 extension writer and first-delivery behavior on the wire."""
import argparse
from pathlib import Path
import re
import shutil
import tempfile

from agent_tool_script import execute
from test_agent_runtime import ROOT


REPORT = r'''
    (void)User;(void)Tool;(void)Error;(void)Size;
    char Oversize[8194];memset(Oversize,'x',sizeof(Oversize));Oversize[sizeof(Oversize)-1]=0;
    if(Out->SetPreview(Out->Context,Oversize)||Out->SetPreview(Out->Context,"\xc3\x28")||
       !Out->SetPreview(Out->Context,"ORIGINAL-HINT")||Out->SetPreview(Out->Context,"SECOND-HINT"))
        return MDO_RESULT_ERROR;
    bool Fail=strstr(Args,"failure")!=NULL;
    if(!Out->WriteText(Out->Context,Fail?"BAD-REPORT\n":"RAW-REPORT\n"))return MDO_RESULT_LIMIT;
    if(!strstr(Args,"short")){
        char Block[257];memset(Block,'a',256);Block[256]=0;
        for(unsigned I=0;I<70;I++)if(!Out->WriteText(Out->Context,Block))return MDO_RESULT_LIMIT;
        if(!Out->WriteText(Out->Context,"\nLAST-DETAIL"))return MDO_RESULT_LIMIT;
    }
    return Out->SetSuccess(Out->Context,!Fail)?MDO_RESULT_OK:MDO_RESULT_ERROR;
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT/".build/host/xs.exe")
    host = parser.parse_args().host.resolve()
    with tempfile.TemporaryDirectory(dir=ROOT/".build", prefix="tool-context-") as raw:
        base = Path(raw)
        module = base/"home/tools/context-report"
        shutil.copytree(ROOT/"examples/tools/context-report", module)
        source = (module/"tool.c").read_text(encoding="utf-8")
        source = source[:source.index("    (void)User;")] + REPORT + source[source.index("\n}", source.index("    (void)User;")):]
        source = source.replace("#include <stdio.h>", "#include <stdio.h>\n#include <string.h>")
        source = source.replace(r'\"properties\":{}',r'\"properties\":{\"mode\":{\"type\":\"string\"}}')
        (module/"tool.c").write_text(source, encoding="utf-8")
        rows = execute(host, base, [("context_report", {"mode": mode})
                                    for mode in ("long", "long", "short", "failure")])
        paths = []
        for i in (0, 1, 3):
            row = rows[i]
            assert "SECOND-HINT" not in row and len(row.encode()) < 13000, row[:250]
            if i==3:
                assert "status: error" in row and "BAD-REPORT" in row and "ORIGINAL-HINT" not in row, row[:250]
            else:
                assert "status: success" in row and "ORIGINAL-HINT" in row and "RAW-REPORT" not in row, row[:250]
            locator = re.search(r"@results/([\w./-]+)", row)
            assert locator, row[:250]
            root = base/"home/sessions/default/script/artifacts"
            path = (root/locator.group(1)).resolve()
            assert path.is_relative_to(root.resolve())
            assert path.read_bytes() == (b"BAD-REPORT\n" if i==3 else b"RAW-REPORT\n") + b"a"*17920 + b"\nLAST-DETAIL"
            paths.append(path)
        assert len(set(paths))==3
        assert "RAW-REPORT" in rows[2] and "HINT" not in rows[2] and "@results/" not in rows[2]
        assert not (base/"home/sessions/default/script/tool-context").exists()
        print("PASS extension previews, duplicate and invalid hints, errors, original bytes and immutable restart")


if __name__ == "__main__":
    main()

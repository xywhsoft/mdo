"""Check versioned memory reads against the actual serialized tool history."""
import argparse
from pathlib import Path
import tempfile

from agent_tool_script import execute
from test_agent_runtime import ROOT


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT/".build/host/xs.exe")
    host = parser.parse_args().host.resolve()
    with tempfile.TemporaryDirectory(dir=ROOT/".build", prefix="memory-view-") as tmp:
        base = Path(tmp)
        original = "".join(f"VISIBLE-FACT-{n:03d} persisted topic\n" for n in range(1,51))
        for subdir in ("global","projects/default"):
            path = base/"home/memory"/subdir/"topic.md"
            path.parent.mkdir(parents=True)
            path.write_bytes(original.encode())

        def read(scope="project", **options):
            return "read",dict(path=f"@memory-{scope}/topic.md", **options)

        actions = [read(),read("global"),read(),read(refresh=True),read(),read(start_line=6,max_lines=15),
                   read(start_line=6,max_lines=15),read(),read("global"),read(refresh=True),read()]
        rows = execute(host,base,actions,r'''
        if(n==4){
            size_t bytes=0;
            cstr file="memory/projects/default/topic.md";
            char* old=MdoExtensionRead(file,false,8192,&bytes);
            char* line=old?strstr(old,"VISIBLE-FACT-030"):NULL;
            CHECK(line!=NULL);
            if(line){
                memcpy(line,"CHANGED-FACT-030",16);
                CHECK(MdoHomeAtomicWrite(file,old,strlen(old),false));
            }
            xrtFree(old);
        }''')
        for i in (0,1,3):
            assert "VISIBLE-FACT-001" in rows[i] and "VISIBLE-FACT-050" in rows[i],rows[i][:350]
        assert "Unchanged since full read call script-0" in rows[2],rows[2][:300]
        for i in (4,7):
            assert "Compared to full read call script-3" in rows[i] and "CHANGED-FACT-030" in rows[i],rows[i][:300]
            assert "VISIBLE-FACT-001" not in rows[i]
        assert "VISIBLE-FACT-006" in rows[5] and "VISIBLE-FACT-020" in rows[5] and "VISIBLE-FACT-021" not in rows[5],rows[5][:300]
        assert "Unchanged since range read call script-5" in rows[6],rows[6][:300]
        assert "Unchanged since full read call script-1" in rows[8],rows[8][:300]
        assert "VISIBLE-FACT-001" in rows[9] and "CHANGED-FACT-030" in rows[9]
        assert "Unchanged since full read call script-9" in rows[10]
        print("PASS memory scope, changed versions, refresh, scoped ranges and byte-exact reopening")


if __name__ == "__main__":
    main()

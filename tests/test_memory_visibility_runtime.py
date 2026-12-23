"""Project real xllm requests with and without an intact earlier memory read."""
import argparse
import tempfile
from pathlib import Path
from test_session_runtime import ROOT, PROBE_SOURCE, run_probe, write_site

PROBE = PROBE_SOURCE.split('typedef struct Probe')[0] + r"""
static bool Page(xllm_request* Q,cstr Id,cstr Scope,cstr Value,cstr Options)
{
    char Path[100],Body[4096],Args[256];
    snprintf(Path,sizeof(Path),"@memory-%s/topic.md",Scope);
    snprintf(Args,sizeof(Args),"{\"path\":\"%s\"%s}",Path,Options);
    snprintf(Body,sizeof(Body),"status: success\ntool: read\nfile: %s (%zu bytes)\n1: %s\n"
        "[complete: end of file at line 1; eof=true]\n",Path,strlen(Value),Value);
    xllm_message A;xllmMessageInit(&A,XLLM_ROLE_ASSISTANT);
    bool Ok=xllmMessageAddToolCall(&A,Id,"read",Args) && xllmRequestAddMessage(Q,&A) &&
        xllmRequestAddToolResult(Q,Id,Body);
    xllmMessageUnit(&A);return Ok;
}
static bool Has(xllm_request* Q,size_t PageIndex,cstr Marker)
{
    return Q->iMessageCount>PageIndex*2+1 && strstr(Q->pMessages[PageIndex*2+1].sContent,Marker);
}
void ServiceInit(XS_HostInfo* Host)
{
    (void)Host;
    char Long[1100];memset(Long,'A',sizeof(Long));Long[sizeof(Long)-1]=0;
    memcpy(Long,"VISIBLE_FACT",12);
    xllm_request Ledger,View,After;xllmRequestInit(&Ledger);xllmRequestInit(&After);
    bool Ok=Page(&Ledger,"p0","project",Long,"") && Page(&Ledger,"g1","global",Long,"") &&
        Page(&Ledger,"p2","project",Long,"") && Page(&Ledger,"p3","project",Long,",\"refresh\":true") &&
        Page(&Ledger,"p4","project","OTHER_VALUE","") && Page(&Ledger,"p5","project",Long,"") &&
        Page(&Ledger,"p6","project",Long,",\"offset\":0") && Page(&Ledger,"p7","project",Long,"") &&
        MdoAgentsRequestCopy(&Ledger,&View);
    if(!Ok){printf("fixture_error\nprobe_done=1\n");return;}
    MdoAgentInstance I={0};
    MdoMemoryReadStats S={0};
    MdoAgentOwner Owner={0};
    MdoContextPrepare(&Owner,&I,&View,0);
    MdoContextMemory(&I,&View,&S);
    xvalue* Preview=xrtValueObject();
    MdoContextMemoryPreview(Preview,&S);
    uint64 Reused=0;
    Ok=Has(&View,0,"VISIBLE_FACT") && Has(&View,1,"VISIBLE_FACT") &&
       Has(&View,2,"Memory unchanged") && Has(&View,3,"VISIBLE_FACT") &&
       Has(&View,4,"OTHER_VALUE") && Has(&View,5,"VISIBLE_FACT") &&
       Has(&View,6,"VISIBLE_FACT") && Has(&View,7,"Memory unchanged") &&
       Has(&Ledger,2,"VISIBLE_FACT") && Has(&Ledger,7,"VISIBLE_FACT") &&
       S.Topic==8 && S.Index==0 && S.Partial==1 && S.Changed==2 && S.Rechecked==1 &&
       MdoAgentConfigNumber(MdoAgentConfigGet(Preview,"visible_memory_reads"),"reused",0,100,&Reused) &&
       Reused==2;
    xrtValueRelease(Preview);
    printf("memory_versions=%u reused=%llu\n",Ok,(unsigned long long)Reused);
    /* Model the next render after compaction. Only the last call remains in
     * the ledger view. A summary, receipt or failed read cannot be a base. */
    bool Restored=Page(&After,"old","project",Long,"") &&
        xllmRequestAddMessage(&After,&Ledger.pMessages[14]) && xllmRequestAddMessage(&After,&Ledger.pMessages[15]);
    cstr Missing[]={"[Memory unchanged. Reuse the visible copy above.]","status: error\ntool: read\nmissing",
        "file: @memory-project/topic.md (1099 bytes)\n1: VISIBLE_FACT\n[... older tool output pruned ...]\n",
        "file: @memory-project/topic.md (1099 bytes)\n1: VISIBLE_FACT\n[truncated: more content remains]"};
    for(size_t J=0;Restored && J<sizeof(Missing)/sizeof(*Missing);J++){
        Restored=xllmMessageSetContent(&After.pMessages[1],Missing[J]);
        MdoMemoryReadStats Current={0};
        MdoContextMemory(&I,&After,&Current);
        Restored=Restored && Has(&After,1,"VISIBLE_FACT") && !Current.Reused;
    }
    bool Pinned=false;
    if(Restored && I.ContextCache){
        I.ContextCache->Pinned=xrtValueObject();
        xrtValueObjectSetNew(I.ContextCache->Pinned,XRT_STR_LITERAL("p7"),xrtValueBool(true));
        MdoMemoryReadStats Current={0};
        xllmMessageSetContent(&After.pMessages[1],Ledger.pMessages[1].sContent);
        MdoContextMemory(&I,&After,&Current);
        Pinned=Has(&After,1,"VISIBLE_FACT") && !Current.Reused;
    }
    MdoContextCacheFree(I.ContextCache);
    xllmRequestUnit(&View);xllmRequestUnit(&Ledger);xllmRequestUnit(&After);
    printf("memory_restored=%u pinned=%u\nprobe_done=1\n",Restored,Pinned);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    host = parser.parse_args().host.resolve()
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".build", prefix="memory-view-") as tmp:
        site = Path(tmp) / "site"
        write_site(site)
        (site / "probe.c").write_text(PROBE, encoding="utf-8")
        output = run_probe(host, site, Path(tmp) / "home")
        assert "memory_versions=1 reused=2" in output, output
        assert "memory_restored=1 pinned=1" in output, output
        print("PASS memory scope, changed versions, refresh, ranges, retained ledger, missing base and pinned results")


if __name__ == "__main__":
    main()

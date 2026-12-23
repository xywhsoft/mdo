"""Run the bundled executor against synthetic files and short-lived real children."""
import argparse
import json
import os
from pathlib import Path
import sys
import tempfile

from test_api_runtime import free_port
from test_model_runtime import ROOT, run_probe


STRESS = r"""
    /* Keep an unread receipt. A different owner must not lose it to eviction. */
    xvalue* R=Tool("spawn",Args("short"));
    uint64 Unread=Number(R,"task_id");
    xrtValueRelease(R);
    int Completed=0;
    for(int k=0;k<66;k++){
        if(k==12||k==64){
            xworkExecutorUnbind(&Executor);
            xworkAgentDestroy(Agent);
            xllmSessionDestroy(S);
            S=xllmSessionCreate(&SC,&LE);
            AO.pSession=S;
            Agent=xworkAgentCreateWithRuntime(Runtime,Definition,&AO,&Error);
            if(!Agent||!xworkExecutorBind(&Executor,Agent,&Error))break;
        }
        R=Tool("spawn",Args("short"));
        uint64 Id=Number(R,"task_id");
        xrtValueRelease(R);
        if(!Id||!WaitFor(Id))break;
        R=Tool("status",IdArgs(Id));
        bool Finished=R&&Bool(R,"finished")&&!strcmp(Text(R,"state"),"succeeded");
        xrtValueRelease(R);
        if(!Finished)break;
        Completed++;
    }
    Flag("recycle_across_owners",Completed==66);
    xwork_task_snapshot* Snapshot=xworkRuntimeTaskSnapshot(Runtime,0,&Error);
    size_t Count=Snapshot?xworkTaskSnapshotCount(Snapshot):0;
    bool Kept=false;
    for(size_t i=0;i<Count;i++){
        xwork_task_info Info={0};
        if(xworkTaskSnapshotTaskAt(Snapshot,i,&Info)&&Info.uTaskId==Unread&&!Info.bNoticeTaken)Kept=true;
    }
    if(Snapshot)xworkTaskSnapshotRelease(Snapshot);
    Flag("bounded_and_unread_preserved",Kept&&Count<=RC.uMaxTasks);
"""


def check(index, tool, args, marker, success=True):
    """Supply arguments as JSON strings so the C probe sees the original bytes."""
    encoded = json.dumps(json.dumps(args))
    return (f'    {{xvalue* Reply=Tool("{tool}",xrtJsonParse(xrtStrView({encoded})));'
            f'Flag("io_{index}", Last.bSuccess=={int(success)} && Last.sContent && '
            f'strstr(Last.sContent,{json.dumps(marker)})); xrtValueRelease(Reply);}}\n')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host', type=Path, required=True)
    args = p.parse_args()
    cases = [
        ('edit', {'path':'crlf.txt','edits':[{'old_text':'one\r\ntwo','new_text':'X\r\nY'}]}, 'applied 1'),
        ('edit', {'path':'crlf.txt','edits':[{'old_text':'X','new_text':'foo\r\nbar'}]}, 'applied 1'),
        ('edit', {'path':'crlf.txt','edits':[{'old_text':'foo','new_text':'XX'},
                                                {'old_text':'XX','new_text':'YY'}]}, 'original file', False),
        ('edit', {'path':'crlf.txt','edits':[{'old_text':'foo','new_text':'XXX'},
                                                {'old_text':'fo','new_text':'YY'}]}, 'overlap', False),
        ('edit', {'path':'mixed.txt','edits':[{'old_text':'a\rb\nc\r\nd','new_text':'m\nn\ro\r\np'}]}, 'applied 1'),
        ('edit', {'path':'lf.txt','edits':[{'old_text':'one\rtwo','new_text':'foo\nbar'}]}, 'applied 1'),
        ('spawn', {'argv':[sys.executable,'-V'],'stdout_path':'crlf.txt'}, 'automatic log names', False),
    ]
    base_fixture = (ROOT/'tests/fixtures/process-output-runtime.c').read_text(encoding='utf8')
    body = base_fixture[:base_fixture.index('    bool Compact=false')]
    for index, case in enumerate(cases):
        body += check(index,*case)
    body += STRESS + base_fixture[base_fixture.index('\ndone:\n    if(Executor.pUserData)'):]
    with tempfile.TemporaryDirectory(dir=ROOT/'.build', prefix='io-runtime-') as tmp:
        base = Path(tmp)
        site, work, outputs = base/'site', base/'workspace', base/'artifacts'
        work.mkdir()
        outputs.mkdir()
        (site/'web').mkdir(parents=True)
        (work/'mixed.txt').write_bytes(b'a\r\nb\rc\nd\r\nend\r')
        (work/'lf.txt').write_bytes(b'one\ntwo\n')
        (work/'crlf.txt').write_bytes(b'one\r\ntwo\r\n')
        (site/'web/index.html').write_text('QA')
        (site/'tool-catalog.h').write_bytes((ROOT/'app/include/mdo/tool_catalog.h').read_bytes())
        (site/'probe.c').write_text(body,encoding='utf8')
        (site/'xs.json').write_text(json.dumps({'services':[{
            'enabled':True,'class':'http','name':'io-fixture','ip':'127.0.0.1','port':free_port(),
            'host_default':{'enabled':True,'name':'io-test','path':'web','devlang':'c','devfile':'probe.c'}
        }]}),encoding='utf8')
        child = base/'child.py'
        child.write_text('print(123)')
        env = {'MDO_OUTPUT_PYTHON':sys.executable,'MDO_OUTPUT_CHILD':str(child),
               'MDO_OUTPUT_WORKSPACE':str(work),'MDO_OUTPUT_ARTIFACTS':str(outputs)}
        result = run_probe(args.host.resolve(),site,base/'home',env,timeout_seconds=60)
        lines = [s for s in result.splitlines() if s.startswith('process_output_report=')]
        assert lines and 'probe_done=1' in result, result[-6000:]
        checks = json.loads(lines[-1].split('=',1)[1])['checks']
        failed = [k for k,v in checks.items() if not v]
        assert not failed and len(checks)==len(cases)+4, (failed,result[-5000:])
        nl = os.linesep.encode()
        assert (work/'crlf.txt').read_bytes()==nl.join([b'foo',b'bar',b'Y',b''])
        assert (work/'mixed.txt').read_bytes()==nl.join([b'm',b'n',b'o',b'p',b'end',b''])
        assert (work/'lf.txt').read_bytes()==nl.join([b'foo',b'bar',b''])
        print('IO reliability PASS', len(checks), 'checks, byte-exact native line endings')


if __name__ == '__main__':
    main()

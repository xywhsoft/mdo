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


PREVIEW_HELPERS = r"""
static xwork_result Huge(void* U,const xwork_tool_context* C,const char* Json,
                          xwork_tool_result_writer* Writer,xwork_error* Error){
    static char Block[150001];
    memset(Block,'z',sizeof(Block)-1);
    memcpy(Block+149991,"END-MARK!",9);
    if(!xworkToolResultWriterSetSuccess(Writer,true))return XWORK_RESULT_ERROR;
    return xworkToolResultWriterWriteText(Writer,Block)?XWORK_RESULT_OK:XWORK_RESULT_LIMIT;
}

static void Saved(const char* Name,const char* ToolName,const char* Json,const char* Marker,
                  int Offset,bool Partial){
    xvalue* V=Tool(ToolName,xrtJsonParse(xrtStrView(Json)));
    const char* P=Last.sContent?strstr(Last.sContent,"@results/"):NULL;
    const char* End=P?strchr(P,']'):NULL;
    bool Ok=Last.bSuccess&&End&&strstr(End,"read(path=")&&
        (Partial?strstr(Last.sContent,"partial output"):strstr(Last.sContent,"full output"));
    xvalue* Query=xrtValueObject();
    if(Ok){
        xrtValueObjectSetNew(Query,XRT_STR_LITERAL("path"),xrtValueString(xrtStrViewN(P,(size_t)(End-P))));
        xrtValueObjectSetNew(Query,XRT_STR_LITERAL("offset"),xrtValueUInt(Offset));
    }
    xrtValueRelease(V);
    if(Ok){
        V=Tool("read",Query);
        Ok=Last.bSuccess&&Last.sContent&&strstr(Last.sContent,Marker);
        xrtValueRelease(V);
    } else xrtValueRelease(Query);
    Flag(Name,Ok);
}
"""

PREVIEWS = r"""
    xwork_tool_definition Big={0};
    Big.sName="qa_huge";Big.sDescription="Preview test";Big.sParametersJson="{\"type\":\"object\"}";
    Big.uEffects=XWORK_TOOL_EFFECT_READ;Big.OnExecuteV2=Huge;
    Flag("register_huge",xworkAgentRegisterTool(Agent,&Big,&Error));
    Big.sName="qa_limit";Big.iMaxResultBytes=2048;
    Flag("register_limit",xworkAgentRegisterTool(Agent,&Big,&Error));
    Saved("retained_generic","qa_huge","{}","END-MARK!",149980,false);
    Saved("retained_hard_limit","qa_limit","{}","2048 bytes",0,true);
    Saved("retained_ls","ls","{\"path\":\"page\",\"max_results\":1}","b.txt",0,false);
    Saved("retained_glob","glob","{\"path\":\"page\",\"pattern\":\"*.txt\",\"max_results\":1}","b.txt",0,false);
    Saved("retained_grep","grep","{\"path\":\"page\",\"pattern\":\"HIT\",\"max_results\":1}","b.txt:1:",0,false);
    Saved("retained_long_line","grep","{\"path\":\"line.txt\",\"pattern\":\"HIT\"}","END-MARK!",0,false);
"""


def check(index, tool, args, marker, success=True):
    """Supply arguments as JSON strings so the C probe sees the original bytes."""
    encoded = json.dumps(json.dumps(args))
    return (f'    {{xvalue* Reply=Tool("{tool}",xrtJsonParse(xrtStrView({encoded})));'
            f'Flag("io_{index}", Last.bSuccess=={int(success)} && Last.sContent && '
            f'strstr(Last.sContent,{json.dumps(marker)})); xrtValueRelease(Reply);}}\n')


def run_checks(host, site, home, env, expected):
    result = run_probe(host,site,home,env,timeout_seconds=60)
    lines = [s for s in result.splitlines() if s.startswith('process_output_report=')]
    assert lines and 'probe_done=1' in result, result[-6000:]
    checks = json.loads(lines[-1].split('=',1)[1])['checks']
    failed = [k for k,v in checks.items() if not v]
    lifecycle = {'agent_initialized', 'model_results_hide_private_paths',
                 'runtime_shutdown_drains_process_and_releases_owner'}
    assert lifecycle <= checks.keys()
    assert not failed and len(checks)==expected+len(lifecycle), (failed,result[-5000:])
    return len(checks)


def verify_line_endings(host, base, site, work, env, fixture):
    native = os.linesep.encode()
    bom = b'\xef\xbb\xbf'
    more_crlf = b'a\r\n'*30 + b'b\n'*20
    more_lf = b'a\n'*30 + b'b\r\n'*20
    more_cr = b'a\rb\rc\r\nd\n'
    mixed = 'start\nmiddle\rend\r\nlast'
    many = 'more\n'*80
    for policy, forced in [('SYSTEM',native), ('FORCE_CRLF',b'\r\n'), ('FORCE_LF',b'\n'),
                           ('FOLLOW_FILE',None)]:
        cases, expected = [], {}
        def write(name, original, mode, content, prevalent):
            path = work/name
            if original is not None:
                path.write_bytes(original)
            cases.append(('write',dict(path=name, mode=mode, content=content),'wrote'))
            prefix = (original or b'') if mode=='append' else b''
            sep = forced or prevalent or native
            expected[path] = (
                prefix.replace(b'\r\n',b'\n').replace(b'\r',b'\n').replace(b'\n',sep) +
                content.encode().replace(b'\r\n',b'\n').replace(b'\r',b'\n').replace(b'\n',sep))
        write('new-'+policy, None, 'create', mixed, None)
        write('new-append-'+policy, None, 'append', mixed, None)
        write('over.txt', more_crlf, 'overwrite', many, b'\r\n')
        write('append.txt', bom+more_crlf, 'append', many, b'\r\n')
        write('append-lf.txt', more_lf, 'append', 'tail\r\n'*80, b'\n')
        write('append-cr.txt', more_cr, 'append', mixed, b'\r')
        write('uniform.txt', b'foo\r\nbar', 'append', mixed, b'\r\n')
        write('empty.txt', b'', 'append', mixed, None)
        write('none.txt', b'abc', 'overwrite', mixed, None)
        write('tie.txt', b'one\ntwo\r\n', 'append', mixed, None)
        for name, original, prevalent in [('x', more_crlf, b'\r\n'), ('y', more_lf, b'\n'),
                                           ('z', more_cr, b'\r')]:
            path = work/(name+'.txt')
            path.write_bytes(bom+original+b'target\rline')
            cases.append(('edit',{'path':path.name,'edits':[
                {'old_text':'target\r\nline','new_text':many+'last'}]},'applied 1'))
            sep = forced or prevalent
            expected[path] = bom + sep.join(original.splitlines() + [b'more']*80 + [b'last'])
        for name in ('gbk.txt','garbage.txt'):
            path = work/name
            expected[path] = path.read_bytes()
            cases.append(('write',dict(path=name, mode='append', content='bad\n'),'UTF-8',False))
            cases.append(('edit',dict(path=name, edits=[dict(old_text='a',new_text='b')]),'UTF-8',False))
        body = fixture[:fixture.index('    bool Compact=false')].replace(
            'DC.sId=', 'DC.eEolPolicy=XWORK_EOL_'+policy+';DC.sId=')
        if policy == 'SYSTEM':
            body = body.replace('DC.sId=', 'DC.bAllowArtifactWrites=false;DC.sId=')
            cases.append(('ls',dict(path='page',max_results=1),'result file unavailable'))
        body += ''.join(check(i,*case) for i,case in enumerate(cases))
        body += fixture[fixture.index('\ndone:\n'):]
        (site/'probe.c').write_text(body,encoding='utf8')
        run_checks(host,site,base/('home-'+policy),env,len(cases))
        for path, content in expected.items():
            assert path.read_bytes()==content, (policy,path.name,path.read_bytes()[:100],content[:100])
        print(policy,'PASS',len(cases),'tool calls,',len(expected),'byte comparisons')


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
    cases.extend([
        ('read', {'path':'utf16.txt','max_lines':1}, 'offset=10,'),
        ('read', {'path':'utf16.txt','offset':10}, '2: next'),
        ('read', {'path':'utf16.txt','offset':5}, 'effective_offset=2'),
        ('read', {'path':'utf32.txt'}, '2: tail'),
        ('read', {'path':'wide.txt'}, '1: no-bom'),
        ('read', {'path':'utf8.txt','offset':1}, 'effective_offset=0'),
        ('read', {'path':'utf8.txt','start_line':3,'max_lines':1}, '3: next'),
        ('read', {'path':'garbage.txt'}, 'binary_data',False),
        ('read', {'path':'gbk.txt','encoding':'utf-8'}, 'invalid_encoding',False),
        ('read', {'path':'utf16.txt','offset':99999}, 'eof=true'),
        ('grep', {'path':'large.txt','pattern':'ACTUAL_TARGET'}, 'large.txt:262145:'),
        ('grep', {'path':'long-line.txt','pattern':'ACTUAL_TARGET'}, 'long-line.txt:2:'),
        ('grep', {'path':'long-line.txt','pattern':'missing'}, 'partial search'),
        ('grep', {'path':'garbage.txt','pattern':'missing'}, 'partial search'),
        ('grep', {'path':'utf32.txt','pattern':'tail'}, 'utf32.txt:2:'),
        ('grep', {'path':'utf16.txt','pattern':'next'}, 'utf16.txt:2:'),
        ('grep', {'path':'utf8.txt','pattern':'a(b'}, 'regex=false',False),
        ('grep', {'path':'utf8.txt','pattern':'a(b','regex':False}, 'utf8.txt:1:'),
        ('grep', {'path':'page','pattern':'HIT','max_results':1}, 'next_result_offset=1'),
        ('grep', {'path':'page','pattern':'HIT','result_offset':1}, 'b.txt:1:'),
        ('ls', {'path':'page','max_results':1}, 'next_result_offset=1'),
        ('ls', {'path':'page','result_offset':1}, 'b.txt'),
        ('ls', {'path':'utf8.txt'}, 'use read',False),
        ('glob', {'path':'page','pattern':'*.txt','max_results':1}, 'next_result_offset=1'),
        ('glob', {'path':'page','pattern':'*.txt','result_offset':1}, 'b.txt'),
        ('grep', {'path':'spill.txt','pattern':'HIT','max_results':300}, '@results/'),
        ('grep', {'path':'spill.txt','pattern':'HIT','max_results':300}, 'next_result_offset=300'),
        ('exec', {'argv':[sys.executable,'child.py']}, 'utf-16le'),
    ])
    cases.extend([
        ('read', {'path':'gbk.txt','encoding':'cp936','max_lines':1}, 'offset=6,'),
        ('read', {'path':'gbk.txt','encoding':'gbk','offset':6}, '2: GbkNext'),
        ('grep', {'path':'gbk.txt','pattern':'GbkNext','encoding':'gbk'}, 'gbk.txt:2:'),
        ('read', {'path':'gbk.txt'}, 'code_page=936'),
        ('read', {'path':'late.txt','offset':12288}, 'code_page=936'),
        ('grep', {'path':'late.txt','pattern':'你好'}, 'late.txt:2:'),
        ('read', {'path':'unmarked.txt'}, 'verify encoding=utf-16le'),
        ('read', {'path':'unmarked.txt','encoding':'utf-16le'}, 'encoding: utf-16le'),
        ('grep', {'path':'unmarked.txt','pattern':'中文测试'}, 'unmarked.txt:1:'),
        ('read', {'path':'utf16.txt','encoding':'utf-16be'}, 'BOM mismatch',False),
        ('read', {'path':'ambiguous.txt','encoding':'gbk'}, 'encoding: gbk'),
        ('read', {'path':'ambiguous.txt'}, 'encoding: gbk'),
        ('write', {'path':'ambiguous.txt','content':'ok'}, 'wrote'),
        ('read', {'path':'ambiguous.txt'}, '1: ok'),
        ('write', {'path':'loss.txt','content':'😀','mode':'append','encoding':'gbk'}, 'without loss',False),
        ('edit', {'path':'loss.txt','encoding':'gbk','edits':[{'old_text':'你','new_text':'😀'}]},'without loss',False),
        ('write', {'path':'bom.txt','content':'oops','encoding':'gbk'},'BOM',False),
    ])
    formats = [('utf-16le',b'\xff\xfe'),('utf-16be',b'\xfe\xff'),('utf-32le',b'\xff\xfe\0\0'),
               ('utf-32be',b'\0\0\xfe\xff'),('utf-8',b'\xef\xbb\xbf'),('gbk',b''),('utf-16le',b'')]
    for k,(codec,bom) in enumerate(formats):
        kwargs = {'path':f'encoded{k}.txt'}
        if not bom:
            kwargs['encoding']=codec
        cases.extend([
            ('edit',dict(kwargs,edits=[{'old_text':'你好\n第二行','new_text':'新\r内容'}]),'applied 1'),
            ('write',dict(kwargs,mode='append',content='\n尾'), 'wrote'),
            ('write',dict(kwargs,path=f'over{k}.txt',content='新\r\n内容'), 'wrote'),
        ])
    base_fixture = (ROOT/'tests/fixtures/process-output-runtime.c').read_text(encoding='utf8')
    # Match mdo's default. The library's AUTO retains its original file heuristic.
    body = base_fixture[:base_fixture.index('    bool Compact=false')].replace(
        'DC.sId=', 'DC.eEolPolicy=XWORK_EOL_SYSTEM;DC.sId=')
    for index, case in enumerate(cases):
        body += check(index,*case)
    body = body.replace('void ServiceInit(', PREVIEW_HELPERS+'\nvoid ServiceInit(')
    body += PREVIEWS + STRESS + base_fixture[base_fixture.index('\ndone:\n'):]
    with tempfile.TemporaryDirectory(dir=ROOT/'.build', prefix='io-runtime-') as tmp:
        base = Path(tmp)
        site, work, outputs = base/'site', base/'workspace', base/'artifacts'
        work.mkdir()
        outputs.mkdir()
        (site/'web').mkdir(parents=True)
        (work/'mixed.txt').write_bytes(b'a\r\nb\rc\nd\r\nend\r')
        (work/'lf.txt').write_bytes(b'one\ntwo\n')
        (work/'crlf.txt').write_bytes(b'one\r\ntwo\r\n')
        (work/'utf8.txt').write_bytes('你a(b\rok\r\nnext\n'.encode())
        (work/'utf16.txt').write_bytes('😀\r\nnext\n'.encode('utf-16'))
        (work/'utf32.txt').write_bytes(b'\x00\x00\xfe\xff'+'ok\rtail'.encode('utf-32be'))
        (work/'wide.txt').write_bytes('no-bom\r\n'.encode('utf-16le'))
        (work/'gbk.txt').write_bytes('你好\r\nGbkNext'.encode('gbk'))
        (work/'late.txt').write_bytes(b'x'*12287+b'\n'+'你好'.encode('gbk'))
        (work/'loss.txt').write_bytes('你好'.encode('gbk'))
        (work/'bom.txt').write_bytes('中文'.encode('utf-16'))
        (work/'unmarked.txt').write_bytes('中文测试'.encode('utf-16le'))
        (work/'ambiguous.txt').write_bytes(b'\xc3\xa9')
        for k,(codec,bom) in enumerate(formats):
            for prefix in ('encoded','over'):
                (work/f'{prefix}{k}.txt').write_bytes(bom+'你好\r\n第二行'.encode(codec))
        (work/'garbage.txt').write_bytes(b'abcd\0efghijk123')
        (work/'large.txt').write_bytes(b'1234567\n'*262144+b'ACTUAL_TARGET\n')
        (work/'long-line.txt').write_bytes(b'Z'*2100000+b'\nACTUAL_TARGET\n')
        (work/'spill.txt').write_bytes((b'HIT'+b'z'*88+b'\n')*310)
        (work/'line.txt').write_bytes(b'HIT'+b'z'*2000+b'END-MARK!')
        (work/'page').mkdir()
        for n in ('a','b'):
            (work/'page'/f'{n}.txt').write_bytes(b'HIT')
        (work/'child.py').write_text("import sys; sys.stdout.buffer.write('wide'.encode('utf-16'))")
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
        checks = run_checks(args.host.resolve(), site, base/'home', env, len(cases)+10)
        nl = os.linesep.encode()
        assert (work/'crlf.txt').read_bytes()==nl.join([b'foo',b'bar',b'Y',b''])
        assert (work/'mixed.txt').read_bytes()==nl.join([b'm',b'n',b'o',b'p',b'end',b''])
        assert (work/'lf.txt').read_bytes()==nl.join([b'foo',b'bar',b''])
        assert (work/'loss.txt').read_bytes()=='你好'.encode('gbk')
        assert (work/'bom.txt').read_bytes()=='中文'.encode('utf-16')
        for k,(codec,bom) in enumerate(formats):
            for prefix,parts in [('encoded',['新','内容','尾']),('over',['新','内容'])]:
                assert (work/f'{prefix}{k}.txt').read_bytes()==bom+os.linesep.join(parts).encode(codec), (prefix,k)
        print('IO reliability PASS', checks, 'checks, byte-exact native line endings')
        verify_line_endings(args.host.resolve(),base,site,work,env,base_fixture)


if __name__ == '__main__':
    main()

"""Inspect actual model requests, event results and session entries in disposable Homes."""
import argparse
import json
import os
import tempfile
import threading
from collections import defaultdict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from model_fixture import conversation_catalog
from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap
from test_packed_compaction_recovery import SUMMARY, CODING_SUMMARY
from test_responses_followup_runtime import api, terminal


LOAD = {'name': 'probe-skill'}
BODY = 'REUSE_BODY_V1'
ARGS = {'name': 'probe-skill', 'arguments': 'other input'}


def fixture(home):
    folder = home/'skills/probe-skill'
    (folder/'templates').mkdir(parents=True)
    (folder/'extension.json').write_text(json.dumps(dict(kind='skills', id='skill:qa.reuse',
        name='Probe Skill', alias='probe-skill', entry='SKILL.md', platforms=['any'])), encoding='utf-8')
    (folder/'templates/page.md').write_text('PAGE_MARKER', encoding='utf-8')
    path = folder/'SKILL.md'
    path.write_text('---\nname: Probe Skill\ndescription: Test invocation\nversion: 1.0.0\n'
                    'templates: [templates/page.md]\n---\n'+BODY+' $ARGUMENTS\n', encoding='utf-8')
    return path


def configure(port, peer):
    settings, headers = api(port, 'GET', '/api/v1/models/config')
    catalog = conversation_catalog()
    provider = catalog['providers'][0]
    provider.update(id='reuse', name='Reuse', builtin=False, editable=True, removable=True,
                    endpoints={'chat_completions': f'http://127.0.0.1:{peer.server_port}/v1'},
                    credential={'secret_ref': 'env:MDO_TEST_SKILL_KEY'})
    model = catalog['items'][0]
    model.update(id='reuse', name='Reuse', provider='reuse', builtin=False, free=False,
                 editable=True, removable=True, protocols=['openai-chat-completions'],
                 default_protocol='openai-chat-completions')
    model['window'].update(context_tokens=24576, max_input_tokens=24576, max_output_tokens=1024,
                           output_reserve_tokens=1024, summary_tokens=1024)
    settings['providers'].append(provider)
    settings['items'].append(model)
    settings.pop('runtime_override', None)
    api(port, 'PUT', '/api/v1/settings/models', {'schema_version': 1, 'patch': settings}, headers['etag'])


def check(base, packed, baseline, previous=None):
    home = base/'home'
    document = home/'skills/probe-skill/SKILL.md' if previous else fixture(home)
    directory, port = site(base, 'baseline' if baseline else 'site', packed)
    requests = defaultdict(list)
    summaries = []
    plans = {
        'repeat': [[LOAD]] * 8,
        'batch': [[LOAD, LOAD, ARGS], [ARGS, LOAD]],
        'change': [[LOAD]] * 5,
        'resources': [[dict(LOAD, path='templates/page.md')]] * 2 + [[{'query': 'probe'}]] * 2 +
                     [[dict(LOAD, action='validate', scope='user')]] * 2,
        'parent': [[LOAD], [dict(name='subagent.general', prompt='child', background=False)], [LOAD]],
        'child': [[LOAD], [LOAD]],
        'again': [[LOAD]],
        'guard': [[LOAD]] * 15,
        'denied': [[LOAD], [LOAD]],
        'large': [[LOAD], [LOAD]],
        'initial': [[LOAD]],
        'after': [[LOAD]],
    }

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            messages = payload['messages']
            system = messages[0]['content']
            reply = {'role': 'assistant', 'content': 'Done'}
            if system.startswith('Create a precise continuation summary'):
                summaries.append(messages)
                reply['content'] = SUMMARY if 'Return exactly these populated headings: Objective' in system else CODING_SUMMARY
            else:
                label = next(m['content'] for m in reversed(messages) if m['role'] == 'user').split()[0]
                if 'You are the general-purpose assistant working on a task delegated' in str(messages):
                    label = 'child'
                step = len(requests[label])
                requests[label].append([m['content'] for m in messages if m['role'] == 'tool'])
                if label == 'change' and step in (1, 3):
                    previous, current = (BODY, 'REUSE_BODY_V2') if step == 1 else ('1.0.0', '1.0.1')
                    document.write_text(document.read_text(encoding='utf-8').replace(previous, current), encoding='utf-8')
                if label == 'denied' and step == 1:
                    document.write_text(document.read_text(encoding='utf-8').replace(
                        'name: Probe Skill', 'name: Probe Skill\ndisable-model-invocation: true'), encoding='utf-8')
                if step < len(plans.get(label, [])):
                    reply = {'role': 'assistant', 'tool_calls': [
                        {'id': f'{label}-{step}-{i}', 'type': 'function', 'function': {
                            'name': 'agent' if 'prompt' in args else 'skill', 'arguments': json.dumps(args)}}
                        for i, args in enumerate(plans[label][step])]}
            raw = json.dumps({'id': 'fixture', 'model': payload['model'],
                'choices': [{'index': 0, 'message': reply, 'finish_reason': 'tool_calls' if 'tool_calls' in reply else 'stop'}],
                'usage': {'prompt_tokens': len(json.dumps(messages))//4, 'completion_tokens': 10}}).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    peer = ThreadingHTTPServer(('127.0.0.1', previous[1] if previous else 0), Model)
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    env = dict(os.environ, USERPROFILE=str(base), HOME=str(base), MDO_TEST_SKILL_KEY='fixture-only', USE_WEBVIEW='0')
    process = start(directory, packed, home, env)
    try:
        _, boot = wait_bootstrap(process, port, directory/'packed.log')
        assert boot['data']['ready'], boot
        if not previous:
            configure(port, peer)

        def run(prompt, session=None):
            if not session:
                session, _ = api(port, 'POST', '/api/v1/sessions', dict(project_id='default', agent_id='mdo.default',
                    model_id='reuse', permission_profile='full-access', max_output_tokens=1024))
            path = '/api/v1/projects/default/sessions/'+session['id']
            op, _ = api(port, 'POST', path+'/runs', {'prompt': prompt})
            result = terminal(port, op)
            if prompt == 'guard':
                assert result['result'] == 'limit', result
            else:
                assert result['state'] == 'succeeded', (prompt[:20], result)
            return session

        if previous:
            meta = previous[0]
            target = home/'sessions/default'/meta['id']
            run('replay', meta)
            row = requests['replay'][0]
            assert str(row).count(BODY) == 1 and str(row).count('already_loaded') == 7
            assert (target/'snapshot.json').read_bytes().count(BODY.encode()) == 8
            print('PASS previous snapshot projected with one body, original entries intact', flush=True)

        session = run('repeat')
        counts = [str(row).count(BODY) for row in requests['repeat'][1:]]
        print('Full bodies in successive requests', counts, flush=True)
        assert counts == (list(range(1, 9)) if baseline else [1]*8), str(requests['repeat'][-1])[:500]
        storage = home/'sessions/default'/session['id']
        if baseline:
            return session, peer.server_port
        entries = json.loads((storage/'snapshot.json').read_bytes())['entries']
        results = [e['content'] for e in entries if e['role'] == 3]
        assert len(results) == 8 and BODY in results[0] and all('already_loaded' in x for x in results[1:]), results
        events = [json.loads(line) for line in (storage/'ui-events.jsonl').read_bytes().splitlines()]
        outputs = [e.get('text', '') for e in events if e['kind'] == 6]
        assert str(outputs).count(BODY) == 1 and str(outputs).count('already_loaded') == 7, str(outputs)[:350]
        run('again', session)
        assert 'already_loaded' in requests['again'][-1][-1]
        run('batch')
        batch = requests['batch'][-1]
        assert [BODY in text for text in batch] == [True, False, True, False, False], batch
        assert 'other input' in batch[2]
        run('parent')
        for key in ('child', 'parent'):
            row = requests[key][-1]
            assert BODY in row[0] and 'already_loaded' in row[-1], (key, str(row)[:350])
        run('resources')
        row = requests['resources'][-1]
        assert len(row) == 6 and all('already_loaded' not in item and 'status: success' in item for item in row), row
        assert all('PAGE_MARKER' in x for x in row[:2]) and all('"valid":true' in x for x in row[-2:])
        run('guard')
        assert len(requests['guard']) == 9, len(requests['guard'])
        print('PASS snapshot, events, follow-up, parallel batch, arguments, child isolation, pages, search, validation and loop stop', flush=True)
        session = run('initial')
        for i in range(8):
            run(f'padding{i} '+('history-note '*1000), session)
            if summaries and BODY not in str(requests[f'padding{i}'][-1]):
                break
        run('after', session)
        assert summaries and BODY not in str(requests['after'][0]) and BODY in requests['after'][-1][-1]
        print('PASS reloaded after compaction', flush=True)
        run('change')
        row = requests['change'][-1]
        assert len(row) == 5
        assert all(key in row[i] for i, key in enumerate((BODY, 'REUSE_BODY_V2', 'already_loaded', '1.0.1', 'already_loaded'))), row
        print('PASS same-length content edit and version-only edit', flush=True)
        small = document.read_bytes()
        document.write_bytes(small + b' oversized' * 1600)
        run('large')
        row = requests['large'][-1]
        assert len(row) == 2 and all('already_loaded' not in x and 'artifact' in x for x in row), str(row)[:400]
        document.write_bytes(small)
        run('denied')
        row = requests['denied'][-1]
        assert 'REUSE_BODY_V2' in row[0] and 'status: error' in row[-1] and 'explicit user selection' in row[-1], row
        print('PASS truncated results and manual-only restriction', flush=True)
    finally:
        stop(process)
        peer.shutdown()
        peer.server_close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    parser.add_argument('--baseline-packed', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='skill-reuse-', dir=ROOT/'.build') as raw:
        previous = check(Path(raw), args.baseline_packed, True) if args.baseline_packed else None
        check(Path(raw), args.packed, False, previous)

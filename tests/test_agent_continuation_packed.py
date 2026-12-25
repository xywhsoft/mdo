from model_fixture import conversation_catalog
"""Tool failure streaks and unusable generation recovery in real packed mdo."""
import argparse
import json
import os
import hashlib
import shutil
from pathlib import Path
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap, release_packed_copies
from test_responses_followup_runtime import api, setup_provider, terminal


class Model(BaseHTTPRequestHandler):
    counts = {}
    requests = {}
    interrupted = threading.Event()
    release = threading.Event()

    def log_message(self, *_): pass

    def do_POST(self):
        payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        user = next(x['content'] for x in payload['input'] if x.get('role') == 'user')
        label = user if isinstance(user, str) else user[0]['text']
        step = self.counts.get(label, 0)
        self.counts[label] = step + 1
        self.requests.setdefault(label, []).append(payload)

        def call(tool='read', args=None, suffix=''):
            return {'type': 'function_call', 'name': tool, 'call_id': f'{label}-{step}{suffix}',
                    'arguments': json.dumps(args or {'path': 'missing-fixture.txt'})}

        output = [{'type': 'message', 'role': 'assistant', 'content': [
            {'type': 'output_text', 'text': 'Continuation completed'}]}]
        if label == 'nine-identical-failures' and step < 9:
            output = [call()]
        elif label == 'ten-identical-failures' and step < 10:
            output = [call()]
        elif label == 'invalid-task-then-correct' and step < 2:
            output = [call('wait', {'task_id': 32}) if not step else call(args={'path': 'utf8.txt'})]
        elif label == 'repeat-exec' and step < 10:
            output = [call('exec', {'argv': ['cmd.exe', '/c', 'echo ok'] if os.name == 'nt' else ['echo', 'ok']})]
        elif label == 'varying-failures' and step < 9:
            output = [call(args={'path': f'missing-{step}.txt'})]
        elif label == 'failure-reset' and step < 29:
            output = [call(args={'path': 'utf8.txt'})] if step in (9, 19) else [call()]
        elif label in ('successful-repeated-read','task-budget') and step < 24:
            output = [call(args={'path': 'utf8.txt'})]
        elif label == 'rotating-reads' and step < 24:
            output = [call(args={'path': 'utf8.txt' if step % 2 else 'same-length.txt'})]
        elif label == 'write-reset' and step < 16:
            output = [call(args={'path': 'utf8.txt'})]
            if step == 8:
                output.append(call('write', {'path':'progress.txt', 'content':'ONCE', 'mode':'append'}, '-write'))
        elif label == 'repeat-then-change' and step < 12:
            output = [call(args={'path': 'utf8.txt' if step < 6 else 'same-length.txt'})]
        elif label == 'mixed-tool-batches' and step < 12:
            output = [call(suffix='-failure'), call(args={'path': 'utf8.txt'}, suffix='-success')]
        elif label == 'boundary-batch' and step < 10:
            output = [call()] if step < 9 else [call(suffix='-failure'), call('write', {
                'path': 'boundary-marker.txt', 'content': 'EXECUTED_ONCE', 'mode': 'append'}, '-write')]
        elif label == 'utf8-midcursor' and step == 0:
            output = [call(args={'path': 'utf8.txt', 'offset': 1})]
        elif label == 'crash-journal-write':
            if step == 0:
                output = [call('write', {'path':'journal-marker.txt', 'content':'ONCE', 'mode':'append'})]
            elif step == 1:
                Model.interrupted.set()
                assert Model.release.wait(12), 'checkpoint fixture was not released'
        elif label in ('empty-then-recovery', 'tool-error-then-empty', 'write-then-empty'):
            empty_step = 0 if label == 'empty-then-recovery' else 1
            if label == 'tool-error-then-empty' and step == 0:
                output = [call()]
            elif label == 'write-then-empty' and step == 0:
                output = [call('write', {'path': 'write-once.txt', 'content': 'ONCE', 'mode': 'append'})]
            elif step == empty_step:
                output = [{'type': 'reasoning', 'id': 'rs-empty', 'summary': [
                    {'type': 'summary_text', 'text': 'Uncommitted thinking draft'}]}]
        body = {'id': f'response-{label}-{step}', 'object': 'response', 'status': 'completed',
                'model': 'fixture-followup', 'output': output,
                'usage': {'input_tokens': 8, 'output_tokens': 4, 'total_tokens': 12}}
        if label == 'write-then-empty' and step == 1:
            # Replaced streamed thinking must not survive as another reply or
            # cause the already committed write to execute again.
            events = [ {'type': 'response.created', 'response': {'id': body['id'], 'status': 'in_progress'}},
                       {'type': 'response.reasoning_summary_text.delta', 'delta': 'Uncommitted thinking draft'},
                       {'type': 'response.completed', 'response': body} ]
            raw = ''.join('data: ' + json.dumps(e) + '\n\n' for e in events).encode()
            mime = 'text/event-stream'
        else:
            raw, mime = json.dumps(body).encode(), 'application/json'
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('X-Request-Id', body['id'])
        self.send_header('Content-Length', str(len(raw)))
        try:
            self.end_headers()
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass


def run(packed, session_copy=None):
    Model.counts, Model.requests = {}, {}
    Model.interrupted.clear()
    Model.release.clear()
    model = ThreadingHTTPServer(('127.0.0.1', 0), Model)
    thread = threading.Thread(target=model.serve_forever, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix='continuation-packed-', dir=ROOT / '.build') as raw:
            base = Path(raw)
            directory, port = site(base, 'site', packed)
            home = base / 'home'
            workspace = home / 'workspace'
            workspace.mkdir(parents=True)
            (workspace / 'utf8.txt').write_text('慕晴🙂文本\n', encoding='utf-8')
            (workspace / 'same-length.txt').write_text('New file observation\n', encoding='utf-8')
            for name in ('write-once.txt', 'boundary-marker.txt'):
                (workspace / name).write_text('', encoding='utf-8')
            env = dict(os.environ, USE_WEBVIEW='0', USERPROFILE=str(base), HOME=str(base))
            process = start(directory, packed, home, env)
            try:
                _, boot = wait_bootstrap(process, port, directory / 'packed.log')
                assert boot['data']['ready'], boot
                setup_provider(port, model.server_port)
                cases = {'nine-identical-failures': (9, 'succeeded'),
                         'ten-identical-failures': (10, 'succeeded'),
                         'varying-failures': (9, 'succeeded'),
                         'failure-reset': (27, 'succeeded'),
                         'successful-repeated-read': (0, 'failed'),
                         'task-budget': (0, 'failed'),
                         'rotating-reads': (0, 'failed'),
                         'write-reset': (0, 'succeeded'),
                         'invalid-task-then-correct': (1, 'succeeded'),
                         'repeat-exec': (0, 'failed'),
                         'repeat-then-change': (0, 'succeeded'),
                         'mixed-tool-batches': (9, 'failed'),
                         'boundary-batch': (10, 'succeeded'),
                         'utf8-midcursor': (0, 'succeeded'),
                         'empty-then-recovery': (0, 'succeeded'),
                         'tool-error-then-empty': (1, 'succeeded'),
                         'write-then-empty': (0, 'succeeded')}
                for label, (failure_count, state) in cases.items():
                    if label in ('task-budget','rotating-reads'):
                        _, headers = api(port, 'GET', '/api/v1/settings')
                        api(port, 'PATCH', '/api/v1/settings/settings', {
                            'schema_version': 1, 'patch': {'agent': {
                                'max_task_model_calls': 3 if label=='task-budget' else 256}}}, headers['etag'])
                    if label in ('nine-identical-failures', 'empty-then-recovery'):
                        _, headers = api(port, 'GET', '/api/v1/settings')
                        api(port, 'PATCH', '/api/v1/settings/settings', {
                            'schema_version': 1, 'patch': {'agent': {
                                'recovery_retries': 0 if label == 'nine-identical-failures' else 10}}},
                            headers['etag'])
                    session, _ = api(port, 'POST', '/api/v1/sessions', {
                        'project_id': 'default', 'agent_id': 'mdo.default',
                        'model_id': 'fixture-followup', 'protocol': 'openai-responses',
                        'permission_profile': 'full-access', 'max_output_tokens': 1024})
                    path = '/api/v1/projects/default/sessions/' + session['id']
                    operation, _ = api(port, 'POST', path + '/runs', {'prompt': label})
                    value = terminal(port, operation)
                    storage = home / 'sessions/default' / session['id']
                    events = [json.loads(line) for line in (storage / 'ui-events.jsonl').read_text(encoding='utf-8').splitlines()]
                    errors = [e.get('text') for e in events if e.get('kind') == 11]
                    assert value['state'] == state, (label, value, errors)
                    tool_done = [e for e in events if e.get('kind') == 6]
                    assert sum(not e.get('success') for e in tool_done) == failure_count, (label, tool_done)
                    if label == 'task-budget':
                        assert value['result']=='limit' and Model.counts[label]==3 and len(tool_done)==3
                        assert any(e.get('model_error_kind')=='mdo_task_call_limit' for e in events)
                    elif state == 'failed':
                        assert value['result']=='limit' and any('without progress' in (text or '') for text in errors), (value,errors)
                        assert any(e.get('model_error_kind')=='repeated_results' for e in events)
                        expected = 10 if label=='rotating-reads' else 9
                        assert Model.counts[label] == expected, (label, Model.counts[label])
                        assert len(tool_done) == expected * (2 if label=='mixed-tool-batches' else 1)
                        assert 'without progress' in str(Model.requests[label][-1]), label
                    else:
                        assert not errors, (label, errors)
                    if label == 'write-reset':
                        assert (workspace/'progress.txt').read_text() == 'ONCE'
                    snap = json.loads((storage / 'snapshot.json').read_text(encoding='utf-8'))
                    assistants = [e for e in snap['entries'] if e.get('role') == 2]
                    assert all(e.get('content','').strip() or e.get('tool_calls') for e in assistants), label
                    calls = {c['id'] for e in assistants for c in e.get('tool_calls',[])}
                    results = {e['tool_call_id'] for e in snap['entries'] if e.get('role') == 3}
                    assert calls == results, (label, calls-results)
                    waits = [e['model_retry_after_ms'] for e in events
                             if e.get('model_error_kind') == 'waiting_tools']
                    assert waits == ([1000, 0] if label == 'ten-identical-failures' else []), (label, waits)
                    expected = {'invalid-task-then-correct': 2, 'ten-identical-failures': 10}
                    if label in expected:
                        assert len(tool_done) == expected[label] and Model.counts[label] == expected[label] + 1, label
                    for e in events:
                        if e.get('kind') == 4:
                            assert e['model_attempts'] >= 1 and e['model_http_status'] == 200, (label, e)
                            assert e['model_request_id'] and 'model_finish_reason' in e and 'model_tool_call_count' in e
                    if label in ('empty-then-recovery', 'tool-error-then-empty', 'write-then-empty'):
                        done = [e for e in events if e.get('kind') == 4]
                        assert done[-1]['model_attempts'] == 1 and value['turn_retries'] == 1, (label, done, value)
                        assert Model.counts[label] == (2 if label == 'empty-then-recovery' else 3)
                        assert 'visible answer' in str(Model.requests[label][-1]['input'][-1]), label
                        assert 'Uncommitted thinking draft' not in str(Model.requests[label][-1]), label
                        assert value['turn_calls'] == Model.counts[label], label
                    if label == 'write-then-empty':
                        assert (workspace / 'write-once.txt').read_text() == 'ONCE'
                        assert sum(e.get('tool_name') == 'write' for e in tool_done) == 1
                        assert any(e.get('kind') == 1 and e.get('text') == 'stream_restart' for e in events), events
                    if label == 'boundary-batch':
                        assert (workspace / 'boundary-marker.txt').read_text() == 'EXECUTED_ONCE'
                        assert len(tool_done) == 11
                    print(f'Packed continuation PASS: {label}; failures={failure_count}; state={state}', flush=True)
                session, _ = api(port, 'POST', '/api/v1/sessions', {
                    'project_id': 'default', 'model_id': 'fixture-followup', 'protocol': 'openai-responses',
                    'permission_profile': 'full-access', 'max_output_tokens': 1024})
                path = '/api/v1/projects/default/sessions/' + session['id']
                api(port, 'POST', path + '/runs', {'prompt': 'crash-journal-write'})
                assert Model.interrupted.wait(10), 'write did not reach the next dispatch'
                storage = home / 'sessions/default' / session['id']
                marker = workspace / 'journal-marker.txt'
                assert marker.read_text() == 'ONCE'
                assert (storage / 'journal.jsonl').stat().st_size > 0
                snap = json.loads((storage / 'snapshot.json').read_text(encoding='utf-8'))
                assert not any(e.get('role') == 3 for e in snap['entries']), 'in-flight turns rewrote the base'
                stop(process)
                process = None
                Model.release.set()
                process = start(directory, packed, home, env)
                wait_bootstrap(process, port, directory / 'packed.log')
                recovery, _ = api(port, 'GET', path + '/recovery')
                assert recovery['resume_required'] and not recovery['items'], recovery
                operation, _ = api(port, 'POST', path + '/resume', {
                    'recovery_token': recovery['recovery_token'], 'decisions': []})
                assert terminal(port, operation)['state'] == 'succeeded'
                assert marker.read_text() == 'ONCE'
                assert not (storage / 'journal.jsonl').exists()
                print('Packed continuation PASS: journal recovery retained the completed write without replay', flush=True)
                if session_copy:
                    stop(process)
                    original = (session_copy / 'snapshot.json').read_bytes()
                    original_hash = hashlib.sha256(original).hexdigest()
                    meta = json.loads((session_copy / 'meta.json').read_text(encoding='utf-8'))
                    target = home / 'sessions/default' / meta['id']
                    target.mkdir()
                    meta.update(model_id='fixture-followup', protocol='openai-responses',
                                reasoning_effort='medium', max_output_tokens=1024,
                                workspace_root=str(workspace), permission_profile='full-access')
                    (target / 'meta.json').write_text(json.dumps(meta), encoding='utf-8')
                    (target / 'snapshot.json').write_bytes(original)
                    process = start(directory, packed, home, dict(os.environ,
                        USE_WEBVIEW='0', USERPROFILE=str(base), HOME=str(base)))
                    _, boot = wait_bootstrap(process, port, directory / 'packed.log')
                    assert boot['data']['ready'], boot
                    operation, _ = api(port, 'POST', '/api/v1/projects/default/sessions/' + meta['id'] +
                                       '/runs', {'prompt':'affected-session-continue'})
                    value = terminal(port, operation)
                    assert value['state'] == 'succeeded', value
                    es = [json.loads(line) for line in (target / 'ui-events.jsonl').read_text(encoding='utf-8').splitlines()]
                    assert not any(e.get('kind') in (5,6,11) for e in es), es
                    assert Model.counts['affected-session-continue'] == 1
                    assert hashlib.sha256((session_copy / 'snapshot.json').read_bytes()).hexdigest() == original_hash
                    print('Packed continuation PASS: original affected snapshot continues; no completed tools replayed; source unchanged')
            except BaseException:
                print((directory / 'packed.log').read_text(encoding='utf-8', errors='replace')[-3000:])
                raise
            finally:
                if process:
                    stop(process)
                release_packed_copies(directory / packed.name)
    finally:
        model.shutdown(); model.server_close(); thread.join(timeout=3)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    parser.add_argument('--session-copy', type=Path)
    args = parser.parse_args()
    run(args.packed.resolve(), args.session_copy.resolve() if args.session_copy else None)

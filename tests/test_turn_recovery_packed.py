"""Run interrupted turns through the actual packed service and a loopback provider."""
import argparse
import base64
import collections
import json
import os
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap
from test_api_runtime import request
from test_responses_followup_runtime import api, setup_provider


CASES = {
    'conflict': (409, 'request_already_exists', 'check_request'),
    'balance': (402, 'insufficient_balance', 'check_allowance'),
    'restricted': (403, '1313', 'check_account'),
    'spend': (429, 'daily_spending_limit', 'check_allowance'),
    'oversize': (413, 'too_large', 'repair_context'),
    'context': (400, 'context_length_exceeded', 'repair_context'),
    'gateway': (502, 'upstream_configuration_error', 'retry_model'),
    'unsupported': (415, 'unsupported_media_type', 'repair_context'),
}


class Provider(BaseHTTPRequestHandler):
    calls = collections.Counter()
    warned = set()

    def log_message(self, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        prompts = [m['content'] for m in request['input'] if m.get('role') == 'user']
        key = prompts[-1] if isinstance(prompts[-1], str) else prompts[-1][0]['text']
        if len(prompts)>1 and ('Repeated tool results without progress' in str(prompts[-1]) or
                               'previous generation had no visible answer' in str(prompts[-1])):
            assert len(prompts)==2, prompts
            key = prompts[0] if isinstance(prompts[0], str) else prompts[0][0]['text']
        elif len(prompts) == 2 and 'draft-marker' in str(prompts[-1]):
            key = 'truncated'
            assert str(prompts).count('draft-marker') == 1
        else:
            assert len(prompts) == (2 if key == 'new-turn' else 1), prompts
        self.calls[key] += 1
        n = self.calls[key]
        if key == 'truncated' and n == 2:
            assert len(prompts) == 2 and str(prompts).count('draft-marker') == 1, prompts
        status = 200
        output = [dict(type='message', role='assistant',
                       content=[dict(type='output_text', text='OK-' + key)])]
        body = dict(id=f'resp-{key}-{n}', object='response', model='fixture-followup',
                    status='completed', output=output,
                    usage=dict(input_tokens=12, output_tokens=4, total_tokens=16))
        if key in ('truncated', 'filtered') and n == 1:
            body.update(status='incomplete', incomplete_details=dict(
                reason='content_filter' if key == 'filtered' else 'max_output_tokens'))
            output[0]['content'][0]['text'] = 'draft-marker'
        elif key in ('noop', 'mixed', 'loop'):
            write = key == 'noop' or (key == 'mixed' and n % 4 == 0)
            args = dict(path='same.txt')
            if write:
                args.update(mode='overwrite', content='same')
            if 'Repeated tool results without progress' in json.dumps(request):
                self.warned.add((key, n))
            body['output'] = [dict(type='function_call', name='write' if write else 'read',
                                   call_id=f'{key}-{n}', arguments=json.dumps(args))]
        elif key in ('empty-cap', 'empty-with-usage') and n == 1:
            body['output'] = []
            body['usage'] = dict(input_tokens=4000, output_tokens=100, total_tokens=4100)
        elif key == 'partial-usage':
            body['usage'] = dict(output_tokens=12)
        elif key == 'token-cap' and n == 1:
            body['usage'] = dict(input_tokens=99999, output_tokens=1, total_tokens=100000)
            body['output'] = [dict(type='function_call', name='write', call_id='token-marker',
                arguments=json.dumps(dict(path='budget.txt', content='x', mode='append')))]
        elif key == 'restart' and n == 1:
            body['output'] = [dict(type='function_call', name='write', call_id='append-once',
                arguments=json.dumps(dict(path='once.txt', content='x', mode='append')))]
        elif key == 'restart' and n == 2:
            status = 502
            body = dict(error=dict(code='upstream_configuration_error', message='fixture gateway'))
        elif key == 'spent' or (key == 'short-retry' and n == 1) or (key == 'timed' and n > 1):
            status = 503
            body = dict(error=dict(code='server_error', message='transient error'))
        elif key == 'metered' and n < 3:
            status = 402
            body = dict(error=dict(code='insufficient_balance', message='low balance'))
        elif key in ('auto', 'pause', 'abandon', 'timed') and n == 1:
            status = 502
            body = dict(error=dict(code='upstream_configuration_error', message='fixture gateway'))
        elif key in CASES and n == 1:
            status, code, _ = CASES[key]
            body = dict(error=dict(code=code, type=code, message='fixture ' + code))
        raw = json.dumps(body).encode()
        self.send_response(status)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def terminal(port, run):
    until = time.monotonic() + 20
    while time.monotonic() < until:
        result, _ = api(port, 'GET', '/api/v1/runs/' + run['id'])
        if result['terminal']:
            return result
        time.sleep(.12)
    raise AssertionError(result)


def create(port):
    session, _ = api(port, 'POST', '/api/v1/sessions', dict(
        project_id='default', agent_id='mdo.default', model_id='fixture-followup',
        protocol='openai-responses', permission_profile='full-access', max_output_tokens=1024))
    return '/api/v1/projects/default/sessions/' + session['id']


def audit(port, home):
    for key, (_, _, action) in CASES.items():
        path = create(port)
        run, _ = api(port, 'POST', path + '/runs', dict(prompt=key))
        first = terminal(port, run)
        assert first['turn_id'] == first['id'] and first['resume_required'], first
        assert first['turn_state'] in ('waiting', 'review') and first['recovery_action'] == action, first
        view, _ = api(port, 'GET', path + '/recovery')
        assert view['turn_id'] == first['id'] and view['turn_calls'] == 1, view
        assert view['recovery_action'] == action, view
        assert bool(view['turn_retry_at']) == (key == 'gateway'), view
        if key == 'balance':
            # Simulate an unreadable sidecar without touching the journal.
            checkpoint = home / 'sessions' / 'default' / first['session_id'] / 'turn-recovery.json'
            original = checkpoint.read_bytes()
            try:
                checkpoint.write_bytes(b'{')
                damaged, _ = api(port, 'GET', path + '/recovery')
                assert damaged['resume_required'] and not damaged['automatic_resume'], damaged
                assert damaged['recovery_action'] == 'check_storage', damaged
                assert damaged['recovery_token'] == view['recovery_token'], damaged
                status, _, _ = request(port, 'POST', path + '/resume',
                    headers={'Content-Type': 'application/json'},
                    body=json.dumps(dict(recovery_token=view['recovery_token'], decisions=[])).encode())
                assert status == 500 and Provider.calls[key] == 1, (status, Provider.calls)
            finally:
                checkpoint.write_bytes(original)
            print('PASS unreadable checkpoint preserves history and blocks unmetered retries', flush=True)
        resumed, _ = api(port, 'POST', path + '/resume',
                         dict(turn_run_id=view['turn_run_id'], recovery_token=view['recovery_token'], decisions=[]))
        done = terminal(port, resumed)
        assert done['turn_state'] == 'completed' and not done['resume_required'], done
        assert done['turn_id'] == first['id'] and done['turn_resumes'] == 1, done
        assert done['turn_calls'] == 2, done
        assert Provider.calls[key] == 2 and done['session_id'] == first['session_id'], done
        print('PASS', key, action, flush=True)


def check_timer(port, home):
    def interrupted(key):
        path = create(port)
        initial, _ = api(port, 'POST', path + '/runs', dict(prompt=key))
        first = terminal(port, initial)
        assert first['turn_retry_at'] > 0 and first['turn_state'] == 'waiting', first
        return path, first

    path, paused = interrupted('pause')
    api(port, 'POST', path + '/recovery/pause', dict(turn_run_id=paused['id']))
    view, _ = api(port, 'GET', path + '/recovery')
    assert view['turn_state'] == 'paused' and not view['turn_retry_at'], view
    closed, _ = interrupted('abandon')
    saved, _ = api(port, 'GET', closed + '/recovery')
    api(port, 'POST', closed + '/abandon',
        dict(revision=saved['revision'], last_sequence=saved['last_sequence']))
    view, _ = api(port, 'GET', closed + '/recovery')
    assert not view['resume_required'] and not view.get('turn_retry_at'), view
    _, first = interrupted('auto')
    # With no queue file, losing this wake used to leave the timer dormant.
    checkpoint = home / 'sessions' / 'default' / first['session_id'] / 'turn-recovery.json'
    original = checkpoint.read_bytes()
    try:
        checkpoint.write_bytes(b'{')
        time.sleep(max(0, first['turn_retry_at'] / 1e6 - time.time()) + 1.2)
        assert Provider.calls['auto'] == 1
    finally:
        checkpoint.write_bytes(original)
    done = await_timer(port, first)
    assert done['turn_calls'] == 2, done
    assert Provider.calls['pause'] == 1 and Provider.calls['auto'] == 2
    assert Provider.calls['abandon'] == 1
    print('PASS timer survives an unreadable checkpoint, pause, abandon and automatic recovery', flush=True)


def await_timer(port, first, state='completed'):
    until = time.monotonic() + 45
    while time.monotonic() < until:
        runs, _ = api(port, 'GET', '/api/v1/runs')
        match = [v for v in runs['items'] if v.get('turn_id') == first['id'] and v['resume']]
        if match:
            assert len(match) == 1, match
            done = terminal(port, match[0])
            assert done['turn_auto_resumes'] == 1, done
            assert done['turn_state'] == state, done
            return done
        time.sleep(.4)
    else:
        raise AssertionError(('timer did not fire', first, Provider.calls))


def check_retry_limit(port):
    def retries(value):
        _, headers = api(port, 'GET', '/api/v1/settings')
        api(port, 'PATCH', '/api/v1/settings/settings',
            dict(schema_version=1, patch=dict(agent=dict(recovery_retries=value))), headers['etag'])
    retries(1)
    run, _ = api(port, 'POST', create(port) + '/runs', dict(prompt='spent'))
    exhausted = terminal(port, run)
    assert exhausted['turn_calls'] == Provider.calls['spent'] == 2, exhausted
    assert exhausted['turn_retries'] == 1 and not exhausted['turn_retry_at'], exhausted
    run, _ = api(port, 'POST', create(port) + '/runs', dict(prompt='timed'))
    first = terminal(port, run)
    assert first['turn_retry_at'] and Provider.calls['timed'] == 1, first
    done = await_timer(port, first, 'waiting')
    assert done['turn_calls'] == Provider.calls['timed'] == 2 and not done['turn_retry_at'], done
    assert done['turn_retries'] == 0 and done['turn_auto_resumes'] == 1, done
    assert Provider.calls['spent'] == 2
    retries(10)
    print('PASS worker and timer share a single retry budget', flush=True)


def change_limit(port, limit):
    _, headers = api(port, 'GET', '/api/v1/settings')
    api(port, 'PATCH', '/api/v1/settings/settings',
        dict(schema_version=1, patch=dict(agent=dict(max_task_model_calls=limit))), headers['etag'])


def check_drafts(port):
    for key, action in [('truncated', 'continue_text'), ('filtered', 'review_filter')]:
        path = create(port)
        run, _ = api(port, 'POST', path + '/runs', dict(prompt=key))
        paused = terminal(port, run)
        assert paused['recovery_action'] == action and paused['resume_required'], paused
        assert Provider.calls[key] == 1 and not paused['turn_retry_at']
        if key == 'truncated':
            view, _ = api(port, 'GET', path + '/recovery')
            run, _ = api(port, 'POST', path + '/resume',
                         dict(recovery_token=view['recovery_token'], decisions=[]))
            done = terminal(port, run)
            assert done['turn_state'] == 'completed' and Provider.calls[key] == 2, done
    print('PASS truncated draft continues once and filter requires review', flush=True)


def check_repetition(port, home):
    change_limit(port, 18)
    (home / 'workspace' / 'same.txt').write_bytes(b'same')
    for key in ('noop', 'mixed', 'loop'):
        path = create(port)
        first, _ = api(port, 'POST', path + '/runs', dict(prompt=key))
        paused = terminal(port, first)
        assert paused['recovery_action'] == 'revise_plan' and Provider.calls[key] < 18, paused
        if key == 'loop':
            before = Provider.calls[key]
            view, _ = api(port, 'GET', path + '/recovery')
            run, _ = api(port, 'POST', path + '/resume',
                         dict(recovery_token=view['recovery_token'], decisions=[]))
            assert terminal(port, run)['recovery_action'] == 'revise_plan'
            assert Provider.calls[key] == before + 1 and (key, before + 1) in Provider.warned
    print('PASS unchanged writes, mixed checks and repeated resume', flush=True)


def check_budget(port):
    change_limit(port, 2)
    path = create(port)
    first, _ = api(port, 'POST', path + '/runs', dict(prompt='metered'))
    terminal(port, first)

    def resume():
        view, _ = api(port, 'GET', path + '/recovery')
        run, _ = api(port, 'POST', path + '/resume',
                     dict(recovery_token=view['recovery_token'], decisions=[]))
        return terminal(port, run)

    assert resume()['turn_calls'] == 2
    current, _ = api(port, 'GET', path + '/recovery')
    assert current['turn_run_id'] != first['id'], current
    status, _, raw = request(port, 'POST', path + '/resume', headers={'Content-Type': 'application/json'},
        body=json.dumps(dict(turn_run_id=first['id'], recovery_token=current['recovery_token'], decisions=[])).encode())
    assert status == 409 and json.loads(raw)['error']['code'] == 'recovery_state_conflict', (status, raw)
    same, _ = api(port, 'GET', path + '/recovery')
    assert same['turn_run_id'] == current['turn_run_id'] and same['turn_calls'] == 2, same
    print('PASS stale attempt is rejected even with the current recovery token', flush=True)
    blocked = resume()
    assert blocked['recovery_action'] == 'extend_budget' and Provider.calls['metered'] == 2, blocked
    change_limit(port, 0)
    done = resume()
    assert done['turn_calls'] == 3 and done['turn_call_limit'] == 0 and done['turn_state'] == 'completed', done
    new, _ = api(port, 'POST', path + '/runs', dict(prompt='new-turn'))
    new = terminal(port, new)
    assert new['turn_id'] != first['turn_id'] and new['turn_calls'] == 1, new
    print('PASS budget survives resumes and resets for a new turn', flush=True)


def backup_turn(port, path):
    status, _, raw = request(port, 'GET', path + '/backup')
    assert status == 200, raw[:300]
    files = {f['path']: f for f in json.loads(raw)['files']}
    assert 'turn-ledger.json' not in files
    value = json.loads(base64.b64decode(files['turn-recovery.json']['data']))
    assert not value['retry_at'] and not value['guard'], value
    return value


def check_tokens(port, home):
    def limit(value):
        _, headers = api(port, 'GET', '/api/v1/settings')
        api(port, 'PATCH', '/api/v1/settings/settings',
            dict(schema_version=1, patch=dict(agent=dict(max_task_tokens=value))), headers['etag'])
    def complete(prompt):
        run, _ = api(port, 'POST', create(port) + '/runs', dict(prompt=prompt))
        return terminal(port, run)

    limit(7500)
    blocked = complete('empty-cap')
    assert blocked['turn_tokens'] == 4100 and blocked['recovery_action'] == 'extend_tokens', blocked
    assert Provider.calls['empty-cap'] == 1 and blocked['turn_retries'] == 0
    limit(100000)
    billed = complete('empty-with-usage')
    assert billed['turn_calls'] == 2 and billed['turn_retries'] == 1 and billed['turn_tokens'] == 4116, billed
    partial = complete('partial-usage')
    assert partial['turn_estimated_tokens'] > 0 and partial['turn_tokens'] == partial['turn_estimated_tokens'] + 12, partial
    path = create(port)
    first, _ = api(port, 'POST', path + '/runs', dict(prompt='token-cap'))
    first = terminal(port, first)
    assert first['turn_tokens'] == first['turn_token_limit'] == 100000, first
    assert first['recovery_action'] == 'extend_tokens' and not first['turn_retry_at'], first
    assert Provider.calls['token-cap'] == 1
    assert backup_turn(port, path)['tokens'] == 100000
    checkpoint = home / 'sessions/default' / first['session_id'] / 'turn-recovery.json'
    checkpoint.unlink()  # loss of the primary must not start a fresh budget
    assert backup_turn(port, path)['tokens'] == 100000
    for cap in [100001, 0]:
        limit(cap)
        view, _ = api(port, 'GET', path + '/recovery')
        assert view['turn_tokens'] == 100000, view
        run, _ = api(port, 'POST', path + '/resume',
                     dict(turn_run_id=view['turn_run_id'], recovery_token=view['recovery_token'], decisions=[]))
        done = terminal(port, run)
        if cap == 100001:
            assert done['recovery_action'] == 'extend_tokens' and Provider.calls['token-cap'] == 1, done
    assert done['turn_state'] == 'completed' and done['turn_tokens'] == 100016 and done['turn_token_limit'] == 0, done
    assert done['turn_calls'] == 2 and (home / 'workspace' / 'budget.txt').read_text() == 'x'
    exported = backup_turn(port, path)
    from test_packed_backup_download import download
    files = download(port, path, home, large_attachment=False)
    assert json.loads(files['turn-recovery.json']) == exported
    assert exported['state'] == 'completed' and exported['tokens'] == 100016
    assert exported['id'] == first['turn_id'] and exported['resumes'] == 2
    print('PASS token budget survives resumes and preflight refuses oversized input', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    exe = parser.parse_args().packed.resolve()
    with tempfile.TemporaryDirectory(prefix='turn-recovery-', dir=ROOT / '.build') as tmp:
        base = Path(tmp)
        home = base / 'home'
        (home / 'workspace').mkdir(parents=True)
        app, port = site(base, 'app', exe)
        with ThreadingHTTPServer(('127.0.0.1', 0), Provider) as peer:
            threading.Thread(target=peer.serve_forever, daemon=True).start()
            env = dict(os.environ, HOME=tmp, USERPROFILE=tmp, USE_WEBVIEW='0',
                       MDO_ORNITH_RESPONSES_URL='http://127.0.0.1:1/v1')
            process = start(app, exe, home, env)
            try:
                wait_bootstrap(process, port, app / 'packed.log')
                setup_provider(port, peer.server_port)
                path = create(port)
                run, _ = api(port, 'POST', path + '/runs', dict(prompt='restart'))
                first = terminal(port, run)
                marker = home / 'workspace' / 'once.txt'
                assert first['turn_retry_at'] and marker.read_text() == 'x', first
                stop(process)
                process = start(app, exe, home, env)
                wait_bootstrap(process, port, app / 'packed.log')
                done = await_timer(port, first)
                assert done['turn_calls'] == 3 and marker.read_text() == 'x', done
                assert Provider.calls['restart'] == 3
                print('PASS restart after write: no duplicate effect or user message', flush=True)
                check_timer(port, home)
                audit(port, home)
                short, _ = api(port, 'POST', create(port) + '/runs', dict(prompt='short-retry'))
                short = terminal(port, short)
                assert short['turn_calls'] == 2 and short['turn_retries'] == 1, short
                assert short['turn_state'] == 'completed' and Provider.calls['short-retry'] == 2
                print('PASS single dispatch with separate transport retry', flush=True)
                check_retry_limit(port)
                check_tokens(port, home)
                check_drafts(port)
                check_repetition(port, home)
                check_budget(port)
            finally:
                stop(process)
                peer.shutdown()


if __name__ == '__main__':
    main()

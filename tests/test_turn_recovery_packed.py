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
        if len(prompts)>1 and 'invalid JSON arguments' in str(prompts[-1]):
            assert len(prompts)==2 and 'bad-fragment' not in str(request), prompts
            key = prompts[0] if isinstance(prompts[0], str) else prompts[0][0]['text']
        elif len(prompts)>1 and ('Repeated tool results without progress' in str(prompts[-1]) or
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
        if key == 'header-after-write' and n > 1:
            results = [item for item in request['input'] if item.get('type') == 'function_call_output']
            assert [item['call_id'] for item in results] == ['before-header'], results
        if key.startswith('tool-draft-'):
            assert 'partial-write' not in str(request)
            if n == 1 or key == 'tool-draft-persistent':
                code = {'tool-draft-quota':'insufficient_quota','tool-draft-invalid':'invalid_request_error',
                        'tool-draft-number':'1313'}.get(key,'temporary_relay_fault')
                frames = [
                    dict(type='response.output_item.added',output_index=0,item=dict(type='function_call',
                         id='fn',call_id='partial-write',name='write',arguments='')),
                    dict(type='response.function_call_arguments.delta',item_id='fn',output_index=0,
                         delta='{"path":"partial.txt","content":"never'),
                    dict(type='error',error=dict(type='server_error',code=code,message='private-fixture-detail'))]
                raw = b''.join(('data: '+json.dumps(f)+'\n\n').encode() for f in frames)
                self.send_response(200)
                self.send_header('Content-Type','text/event-stream')
                self.send_header('Content-Length',str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return
        if key == 'streak' and n >= 3:
            results = [item['call_id'] for item in request['input'] if item.get('type') == 'function_call_output']
            assert results == ['durable-write'], results
        if key == 'header-partial':
            self.wfile.write(b'HTTP/1.1 403 Forbidden\r\nContent-')
            self.close_connection = True
            return
        if ((key == 'header-after-write' and n == 2) or key.startswith('header-close-')):
            assert not self.headers.get('Idempotency-Key')
            self.close_connection = True
            return
        if key == 'written-before-cut' and n > 1:
            results = [item for item in request['input'] if item.get('type') == 'function_call_output']
            assert [item['call_id'] for item in results] == ['prior-write'], results
        stall = (key == 'stall-exhausted' or (key == 'stream-stall' and n == 1) or (key == 'streak' and n in (3,4)) or
                 (key == 'idle-receive' and n == 1))
        if (stall or (key == 'streak' and n == 1) or (key in ('stream-wrapped','stream-internal','stream-body','body-independent') and n==1)
                or key.startswith('stream-broken-') or (key=='written-before-cut' and n==2)):
            # The forwarder started an output item, but never sent text.
            raw = b'data: {"type":"response.output_item.added","output_index":0,"item":{"type":"message","id":"msg","content":[]}}\n\n'
            if key == 'idle-receive':
                raw = b': heartbeat\n\n'
            if key == 'stream-wrapped' or (key == 'streak' and n == 1):
                raw += b'data: {"type":"response.failed","response":{"error":{"type":"api_error","code":"server_error","message":"private-fixture-detail"}}}\n\n'
            if key == 'stream-internal':
                raw += b'data: {"type":"response.failed","response":{"error":{"type":"relay_failure","code":"internal_server_error","message":"private-fixture-detail"}}}\n\n'
            broken = key in ('stream-body','body-independent','written-before-cut') or key.startswith('stream-broken-')
            if broken:
                raw = b': setup\n\n'
                self.close_connection = True
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Content-Length', str(len(raw) + (100 if broken or stall else 0)))
            self.end_headers()
            self.wfile.write(raw)
            self.wfile.flush()
            if stall:
                time.sleep(6)  # fixture supplier timeout is 5 seconds
            return
        if key.startswith('stream-') and (key not in ('stream-once','stream-stall','stream-wrapped','stream-internal','stream-body') or n == 1):
            assert 'unfinished-draft' not in str(request)
            raw = b'data: {"type":"response.output_text.delta","delta":"unfinished-draft"}\n\n'
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('X-Request-Id', f'req-{key}-{n}')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return
        if key == 'truncated' and n == 2:
            assert len(prompts) == 2 and str(prompts).count('draft-marker') == 1, prompts
        status = 200
        output = [dict(type='message', role='assistant',
                       content=[dict(type='output_text', text='OK-' + key)])]
        body = dict(id=f'resp-{key}-{n}', object='response', model='fixture-followup',
                    status='completed', output=output,
                    usage=dict(input_tokens=12, output_tokens=4, total_tokens=16))
        if key == 'args-once' and n > 1:
            results = [item for item in request['input'] if item.get('type') == 'function_call_output']
            assert [item['call_id'] for item in results] == ['prior-append'], results
            assert len(prompts) == (1 if n == 2 else 2), prompts
            assert 'valid-first' not in str(request) and 'invalid-second' not in str(request)
        if key == 'args-once' and n == 1:
            body['output'] = [dict(type='function_call', name='write', call_id='prior-append',
                 arguments=json.dumps(dict(path='prior.txt', content='x', mode='append')))]
        elif key.startswith('args-') and (key != 'args-once' or n == 2):
            body['output'] = [
                dict(type='function_call', call_id='valid-first', name='write',
                     arguments=json.dumps(dict(path='must-not-exist.txt', mode='overwrite', content='bad'))),
                dict(type='function_call', call_id='invalid-second', name='read', arguments='{"path":"bad-fragment')]
        elif key in ('truncated', 'filtered') and n == 1:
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
        elif key == 'streak' and n == 2:
            body['output'] = [dict(type='function_call', name='write', call_id='durable-write',
                arguments=json.dumps(dict(path='streak.txt', content='x', mode='append')))]
        elif key == 'header-after-write' and n == 1:
            body['output'] = [dict(type='function_call', name='write', call_id='before-header',
                arguments=json.dumps(dict(path='before-header.txt', content='x', mode='append')))]
        elif key == 'written-before-cut' and n == 1:
            body['output'] = [dict(type='function_call', name='write', call_id='prior-write',
                arguments=json.dumps(dict(path='stream-once.txt', content='x', mode='append')))]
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
    path = create(port)
    run, _ = api(port, 'POST', path + '/runs', dict(prompt='spent'))
    exhausted = terminal(port, run)
    assert exhausted['turn_calls'] == Provider.calls['spent'] == 2, exhausted
    assert exhausted['turn_retries'] == 1 and not exhausted['turn_retry_at'], exhausted
    events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
    error = next(e for e in events['items'] if e['kind']=='error')
    trace = error['model_failure']['retry']
    assert trace['code']=='server_error' and trace['ordinary_left']==0, trace
    assert trace['decision']=='ordinary_exhausted' and len(trace['local_id'])==32, trace
    assert any(t.get('decision')=='retry_wait' and t['ordinary_left']==1 and
               t['local_id']==trace['local_id'] for t in
               (e.get('model_failure',{}).get('retry',{}) for e in events['items'])), events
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


def check_streams(port, home):
    def configure(normal, stream, calls=0):
        _, headers = api(port, 'GET', '/api/v1/settings')
        agent = dict(recovery_retries=normal, stream_retries=stream, max_task_model_calls=calls)
        api(port, 'PATCH', '/api/v1/settings/settings',
            dict(schema_version=1, patch=dict(agent=agent)), headers['etag'])

    def submit(name):
        path = create(port)
        run, _ = api(port, 'POST', path + '/runs', dict(prompt=name))
        return path, terminal(port, run)

    configure(0, 0)
    _, disabled = submit('tool-draft-disabled')
    assert disabled['recovery_reason']=='stream_disabled' and Provider.calls['tool-draft-disabled']==1
    _, corrected = submit('args-once')
    assert corrected['turn_state'] == 'completed' and Provider.calls['args-once'] == 3, corrected
    assert (home/'workspace/prior.txt').read_bytes() == b'x'
    assert corrected['turn_argument_corrections'] == 1, corrected
    assert not corrected['turn_retries'] and not corrected['turn_stream_retries'], corrected
    path, failed = submit('args-always')
    assert failed['turn_calls'] == 2 and failed['turn_argument_corrections'] == 1, failed
    assert failed['recovery_reason'] == 'invalid_tool_arguments' and not failed['turn_retry_at'], failed
    view, _ = api(port, 'GET', path + '/recovery')
    assert view['turn_argument_corrections'] == 1 and view['recovery_action'] == 'retry_model', view
    events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
    assert not any(e['kind'] == 'tool_start' for e in events['items']), events
    assert any(e.get('model_error_kind') == 'invalid_tool_arguments' for e in events['items']), events
    run, _ = api(port, 'POST', path + '/resume',
                 dict(turn_run_id=view['turn_run_id'], recovery_token=view['recovery_token'], decisions=[]))
    again = terminal(port, run)
    assert again['turn_argument_corrections'] == 1 and Provider.calls['args-always'] == 3, again
    configure(0, 0, 1)
    _, capped = submit('args-limit')
    assert capped['recovery_action'] == 'extend_budget' and Provider.calls['args-limit'] == 1, capped
    assert not capped['turn_argument_corrections'] and not (home/'workspace/must-not-exist.txt').exists()
    print('PASS malformed tool batch suppressed, one correction, manual resume and task cap', flush=True)
    configure(0, 1)
    for key in ('tool-draft-recover','tool-draft-persistent','tool-draft-quota','tool-draft-invalid','tool-draft-number'):
        path, result = submit(key)
        events, _ = api(port,'GET',path+'/events?after=0&limit=32')
        assert not result['tool_calls'] and not (home/'workspace/partial.txt').exists()
        assert 'private-fixture-detail' not in str(events) and 'temporary_relay_fault' not in str(events)
        assert not any(e['kind']=='tool_start' for e in events['items'])
        failures = [e['model_failure'] for e in events['items'] if e.get('model_failure')]
        if key in ('tool-draft-recover','tool-draft-persistent'):
            assert Provider.calls[key]==2 and result['turn_stream_retries']==1 and not result['turn_retries'], result
            assert failures[0]['progress']=='tool' and failures[0]['retry']['decision']=='stream_wait'
            if key=='tool-draft-recover':
                assert result['state']=='succeeded' and not result['turn_stream_retry_streak']
            else:
                assert result['recovery_reason']=='stream_exhausted' and not result['turn_retry_at']
                assert failures[-1]['retry']['stream_used']==1 and failures[-1]['reason']=='stream_exhausted'
        else:
            assert Provider.calls[key]==1 and not result['turn_stream_retries'] and not result['turn_retry_at'], result
    print('PASS partial tool server fault, refusals, opt-out and exhaustion',flush=True)
    configure(10,2)
    path, done = submit('streak')
    assert done['state']=='succeeded' and done['turn_stream_retries']==3 and not done['turn_stream_retry_streak'], done
    assert Provider.calls['streak']==5 and done['tool_calls']==1 and not done['turn_retries']
    assert (home/'workspace/streak.txt').read_bytes()==b'x'
    events,_=api(port,'GET',path+'/events?after=0&limit=32')
    waits=[e for e in events['items'] if e.get('model_retry_after_ms')]
    assert [e['model_failure']['retry']['stream_used'] for e in waits]==[0,0,1]
    assert [e['model_retry_after_ms'] for e in waits[-2:]]==[1000,2000]
    _,done=submit('idle-receive')
    assert done['state']=='succeeded' and done['turn_stream_retries']==1 and Provider.calls['idle-receive']==2,done
    print('PASS success replenishes stream streak, idle HTTP 200 recovers, committed tool runs once',flush=True)
    configure(0,1)
    path, failed = submit('stall-exhausted')
    assert failed['state']=='timed_out' and failed['recovery_reason']=='stream_timeout',failed
    assert failed['turn_stream_retry_streak']==1 and not failed['turn_retry_at'] and Provider.calls['stall-exhausted']==2
    events,_=api(port,'GET',path+'/events?after=0&limit=32')
    failure=next(e['model_failure'] for e in events['items'] if e['kind']=='error')
    assert failure['retry']['decision']=='stream_exhausted' and failure['retry']['stream_used']==1,failure
    assert not failure['retry']['stream_left'] and failure['reason']=='stream_timeout',failure
    print('PASS exhausted receive timeout reports the actual regenerated count',flush=True)
    _, done = submit('stream-once')
    assert done['turn_retries'] == 0 and done['turn_stream_retries'] == 1, done
    assert done['turn_state'] == 'completed' and Provider.calls['stream-once'] == 2, done
    for key in ('stream-stall','stream-wrapped','stream-internal','stream-body'):
        path, done = submit(key)
        assert done['turn_state']=='completed' and Provider.calls[key]==2, done
        assert done['turn_retries']==0 and done['turn_stream_retries']==1, done
        events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
        assert 'private-fixture-detail' not in str(events)
        f = next(e['model_failure'] for e in events['items'] if e.get('model_failure'))
        assert f['progress']=='none' and f['retry']['decision']=='stream_wait', f
        assert f['retry']['stream_left']==1 and f['retry']['ordinary_left']==0, f
        if key=='stream-wrapped':
            assert f['retry']['code']=='server_error' and f['retry']['type']=='api_error', f
        elif key=='stream-stall':
            assert f['duration_ms']>=4800 and f['response_status']==200, f
        elif key=='stream-internal':
            assert f['retry']['code']=='internal_server_error', f
        else:
            assert f['response_status']==200, f
    path, done = submit('written-before-cut')
    assert done['turn_state']=='completed' and Provider.calls['written-before-cut']==3, done
    assert done['turn_stream_retries']==1 and not done['turn_retries'], done
    assert (home/'workspace/stream-once.txt').read_bytes()==b'x'
    events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
    assert sum(e['kind']=='tool_start' for e in events['items'])==1, events
    assert sum(e['kind']=='tool_done' and e['success'] for e in events['items'])==1, events
    print('PASS broken HTTP body after append: exact tool receipt reused, no replay', flush=True)
    def cut_reason(path, reason):
        events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
        failure = next(e['model_failure'] for e in events['items'] if e['kind']=='error')
        assert failure['reason']==failure['retry']['decision']==reason, failure
        assert not failure['delivered'] and failure['response_status']==200, failure
    path, cut = submit('stream-broken-limit')
    cut_reason(path, 'stream_exhausted')
    assert cut['recovery_reason']=='stream_exhausted' and Provider.calls['stream-broken-limit']==2, cut
    assert cut['turn_stream_retries']==1 and not cut['turn_retry_at'], cut
    configure(3, 0)
    path, cut = submit('stream-broken-disabled')
    cut_reason(path, 'stream_disabled')
    assert Provider.calls['stream-broken-disabled']==1 and not cut['turn_retry_at'], cut
    assert not cut['turn_stream_retries'] and not cut['turn_retries'], cut
    configure(0, 1)
    path, failed = submit('stream-cut')
    assert failed['recovery_reason'] == 'stream_exhausted' and not failed['turn_retry_at'], failed
    view, _ = api(port, 'GET', path + '/recovery')
    assert view['turn_stream_retries'] == 1 and view['turn_retries'] == 0, view
    events, _ = api(port, 'GET', path + '/events?after=0&limit=32')
    error = next(item for item in events['items'] if item['kind'] == 'error')
    failure = error['model_failure']
    assert failure['request_id'] == 'req-stream-cut-2' and failure['reason'] == 'stream_exhausted', error
    assert failure['response_status'] == 200 and failure['progress'] == 'text', error
    assert failure['retry']['stream_left']==0 and failure['retry']['decision']=='stream_exhausted', error
    assert len({e['model_failure']['retry']['local_id'] for e in events['items']
                if e.get('model_failure',{}).get('retry')})==2, events
    run, _ = api(port, 'POST', path + '/resume',
                 dict(turn_run_id=view['turn_run_id'], recovery_token=view['recovery_token'], decisions=[]))
    again = terminal(port, run)
    assert again['turn_stream_retries'] == 1 and Provider.calls['stream-cut'] == 3, again
    configure(1, 0)
    _, disabled = submit('stream-off')
    assert disabled['recovery_reason'] == 'stream_disabled' and Provider.calls['stream-off'] == 1, disabled
    configure(0, 2, 1)
    _, capped = submit('stream-cap')
    assert capped['recovery_action'] == 'extend_budget' and Provider.calls['stream-cap'] == 1, capped
    assert not capped['turn_stream_retries'] and not capped['turn_retry_at'], capped
    configure(10, 2)
    print('PASS separate stream retries, failure receipts, manual resume and task call cap', flush=True)


def check_header_eof(port, home):
    def configure(stream=2, enabled=True, calls=0, ordinary=10, tokens=0):
        _, headers = api(port, 'GET', '/api/v1/settings')
        agent = dict(recovery_retries=ordinary, stream_retries=stream, max_task_model_calls=calls,
                     regenerate_on_header_eof=enabled, max_task_tokens=tokens)
        api(port, 'PATCH', '/api/v1/settings/settings', dict(schema_version=1, patch=dict(agent=agent)), headers['etag'])

    def start_case(key):
        path = create(port)
        run, _ = api(port, 'POST', path + '/runs', dict(prompt=key))
        return path, run

    def events(path):
        response, _ = api(port, 'GET', path + '/events?after=0&limit=32')
        return response['items']

    path, run = start_case('header-after-write')
    done = terminal(port, run)
    assert done['state'] == 'succeeded' and Provider.calls['header-after-write'] == 3, done
    assert done['turn_calls'] == 3 and done['turn_stream_retries'] == 1 and not done['turn_retries'], done
    assert done['turn_estimated_tokens'] > 0 and (home/'workspace/before-header.txt').read_bytes() == b'x'
    history = events(path)
    assert sum(x['kind'] == 'tool_done' and x['success'] for x in history) == 1
    wait = next(x for x in history if x.get('model_retry_after_ms'))
    f = wait['model_failure']
    assert wait['model_wait_kind'] == 'waiting_stream' and wait['model_retry_after_ms'] >= 1000, wait
    assert f['transport_phase'] == 'headers' and f['transport_error'] == 'unexpected_eof'
    assert f['retry']['decision'] == 'stream_wait' and f['retry']['ordinary_left'] == 10
    assert f['retry']['stream_left'] == 2 and not f['response_status'] and not f['delivered']
    print('PASS EOF before headers: committed write and its receipt reused exactly once', flush=True)

    for key, settings, count, reason in (
        ('header-close-limit', dict(ordinary=0), 3, 'stream_exhausted'),
        ('header-close-off', dict(enabled=False), 1, 'header_eof_disabled'),
        ('header-close-zero', dict(stream=0), 1, 'stream_disabled'),
        ('header-partial', {}, 1, 'network'),
        ('header-close-budget', dict(calls=1), 1, 'mdo_task_call_limit'),
        ('header-close-tokens', dict(tokens=7500), 1, 'mdo_task_token_limit'),
    ):
        configure(**settings)
        path, run = start_case(key)
        done = terminal(port, run)
        assert done['recovery_reason'] == reason and Provider.calls[key] == count, (key, done)
        assert not done['turn_retry_at'] and not done['turn_retries'] and not done['turn_auto_resumes']
        assert done['turn_stream_retries'] == count-1
        history = events(path)
        if reason in ('header_eof_disabled', 'stream_disabled', 'stream_exhausted'):
            failure = next(x['model_failure'] for x in history if x['kind'] == 'error')
            assert failure['retry']['decision'] == failure['reason'] == reason, failure
        if reason == 'stream_exhausted':
            waits = [x['model_retry_after_ms'] for x in history if x.get('model_retry_after_ms')]
            assert waits == [1000, 2000], waits
            view, _ = api(port, 'GET', path + '/recovery')
            resumed, _ = api(port, 'POST', path + '/resume',
                dict(turn_run_id=view['turn_run_id'], recovery_token=view['recovery_token'], decisions=[]))
            again = terminal(port, resumed)
            assert again['turn_stream_retries'] == 2 and Provider.calls[key] == 4, again
    configure(enabled=False)
    path, run = start_case('body-independent')
    done = terminal(port, run)
    assert done['state'] == 'succeeded' and done['turn_stream_retries'] == 1
    assert Provider.calls['body-independent'] == 2
    configure()
    path, run = start_case('header-close-stop')
    deadline = time.monotonic() + 10
    while True:
        current, _ = api(port, 'GET', '/api/v1/runs/' + run['id'])
        if current['execution_state'] == 'waiting_stream':
            break
        assert not current['terminal'] and time.monotonic() < deadline, current
        time.sleep(.04)
    api(port, 'DELETE', '/api/v1/runs/' + run['id'])
    stopped = terminal(port, run)
    assert stopped['state'] == 'cancelled' and not stopped['turn_retry_at'] and not stopped['turn_stream_retries']
    assert Provider.calls['header-close-stop'] == 1
    print('PASS header EOF backoff, exhaustion, resume, opt-out, partial headers, task cap and stop', flush=True)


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
                check_streams(port, home)
                check_header_eof(port, home)
                check_tokens(port, home)
                check_drafts(port)
                check_repetition(port, home)
                check_budget(port)
            finally:
                stop(process)
                peer.shutdown()


if __name__ == '__main__':
    main()

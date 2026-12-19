"""Run interrupted turns through the actual packed service and a loopback provider."""
import argparse
import collections
import json
import os
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap
from test_responses_followup_runtime import api, setup_provider


CASES = {
    'conflict': (409, 'request_already_exists', 'check_request'),
    'balance': (402, 'insufficient_balance', 'check_allowance'),
    'restricted': (403, '1313', 'check_account'),
    'spend': (429, 'daily_spending_limit', 'check_allowance'),
    'oversize': (413, 'too_large', 'repair_context'),
    'context': (400, 'context_length_exceeded', 'repair_context'),
    'gateway': (502, 'upstream_configuration_error', 'retry_model'),
}


class Provider(BaseHTTPRequestHandler):
    calls = collections.Counter()

    def log_message(self, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        prompts = [m['content'] for m in request['input'] if m.get('role') == 'user']
        assert len(prompts) == 1, prompts
        key = prompts[0] if isinstance(prompts[0], str) else prompts[0][0]['text']
        self.calls[key] += 1
        n = self.calls[key]
        status = 200
        output = [dict(type='message', role='assistant',
                       content=[dict(type='output_text', text='OK-' + key)])]
        body = dict(id=f'resp-{key}-{n}', object='response', model='fixture-followup',
                    status='completed', output=output,
                    usage=dict(input_tokens=12, output_tokens=4, total_tokens=16))
        if key in CASES and n == 1:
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
        resumed, _ = api(port, 'POST', path + '/resume',
                         dict(recovery_token=view['recovery_token'], decisions=[]))
        done = terminal(port, resumed)
        assert done['turn_state'] == 'completed' and not done['resume_required'], done
        assert Provider.calls[key] == 2 and done['session_id'] == first['session_id'], done
        print('PASS', key, action, flush=True)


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
                audit(port, home)
            finally:
                stop(process)
                peer.shutdown()


if __name__ == '__main__':
    main()

"""Exercise actual writes, immutable diffs and guarded undo in an isolated packed installation."""
import argparse
import gzip
import json
import os
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from test_api_runtime import request
from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap
from test_responses_followup_runtime import api, setup_provider
from test_turn_recovery_packed import create, terminal


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers['Content-Length']))
        server = self.server
        n = server.step
        server.step += 1
        writes = [('新.txt', 'new'), ('notes.txt', 'one\n'), ('notes.txt', 'two\n')]
        if getattr(server, 'script', None):
            step = server.script.pop(0)
            if step == 402:
                self.send_response(402)
                self.send_header('Content-Type', 'application/json')
                self.end_headers()
                self.wfile.write(b'{"error":{"code":"insufficient_balance","message":"fixture"}}')
                return
            writes = [('chain.txt', step)] if step else []
            n = 0 if step else 1
        if n < len(writes):
            path, text = writes[n]
            output = [dict(type='function_call', name='write', call_id=f'append-{server.step}',
                           arguments=json.dumps(dict(path=path, content=text, mode='append')))]
        else:
            if server.conflict:
                (server.folder / 'notes.txt').write_bytes(b'my later edit')
            output = [dict(type='message', role='assistant', content=[dict(type='output_text', text='done')])]
        raw = json.dumps(dict(id=f'resp-{n}', object='response', model='fixture-followup',
                              status='completed', output=output,
                              usage=dict(input_tokens=10, output_tokens=4, total_tokens=14))).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def exercise(peer, home, port, conflict):
    peer.step, peer.conflict = 0, conflict
    folder = home / 'workspace'
    peer.folder = folder
    notes, added = folder / 'notes.txt', folder / '新.txt'
    before = '用户的修改\r\n'.encode()
    notes.write_bytes(before)
    path = create(port)
    run, _ = api(port, 'POST', path + '/runs', dict(prompt='append the text'))
    done = terminal(port, run)
    assert done['turn_state'] == 'completed', done
    sid = path.split('/')[-1]
    session = home / 'workbench-baselines/default/sessions' / sid
    until = time.monotonic() + 10
    while not list((session / 'turns').glob('*.json')) and time.monotonic() < until:
        time.sleep(.1)
    receipt, = (session / 'turns').glob('*.json')
    turn = int(receipt.stem)

    def call(method, status=200, context=None, **params):
        payload = dict(method='changes.' + method, params=dict(scope='turn', turn=turn, **params),
                       context=dict(project='default', session=sid, **(context or {})))
        code, _, raw = request(port, 'POST', '/api/v1/application/call',
                               headers={'Content-Type': 'application/json'}, body=json.dumps(payload).encode())
        assert code == status, (code, raw[:1800])
        body = json.loads(raw)
        return body['data'] if status == 200 else body['error']['code']

    review = call('list')
    assert review.get('undo_count') == 2 and review['undo_state'] == 'ready', review
    assert all(f.get('undoable') for f in review['files']), review
    entry = next(f for f in review['files'] if f['path'] == 'notes.txt')
    assert entry['edits'] == 2 and entry['source'] == 'tool', entry
    patch = session / 'objects' / (entry['patch'] + '.gz')
    original = patch.read_bytes()
    delta = gzip.decompress(original)
    assert b'+one' in delta and b'+two' in delta and b'my later edit' not in delta, delta
    revision = review['revision']
    args = dict(confirm=True, revision=revision)
    assert call('undo', 403, revision=revision, confirm=False) == 'turn_undo_confirmation'
    assert call('undo', 403, context={'run': '1'}, **args) == 'turn_undo_confirmation'
    assert call('undo', 409, revision='a'*64, confirm=True) == 'turn_undo_stale'
    assert added.read_bytes() == b'new'
    if conflict:
        assert call('undo', 409, **args) == 'turn_undo_conflict'
        assert notes.read_bytes() == b'my later edit' and added.read_bytes() == b'new'
        assert call('list')['undo_state'] == 'ready'
        print('PASS a later edit is excluded from the patch and prevents the entire undo', flush=True)
        return
    after = notes.read_bytes()
    patch.write_bytes(b'corrupt')
    assert call('undo', 409, **args) == 'turn_undo_unavailable'
    assert notes.read_bytes() == after and added.read_bytes() == b'new'
    patch.write_bytes(original)
    # An additional name for identical bytes must still block the batch.
    alias = folder / 'other-link.txt'
    os.link(notes, alias)
    assert call('undo', 409, **args) == 'turn_undo_conflict'
    assert notes.read_bytes() == alias.read_bytes() == after and added.exists()
    alias.unlink()
    if os.name == 'nt':
        # Deny rename for the second file only. The first move must roll back.
        assert review['files'][0]['path'] == added.name
        with notes.open('rb'):
            assert call('undo', 409, **args) == 'turn_undo_conflict'
        assert call('list')['undo_state'] == 'ready'
        assert added.read_bytes() == b'new' and notes.read_bytes() == after
        assert not list(folder.glob('.mdo-undo-*'))
        print('PASS late rename failure rolls back earlier moves', flush=True)
    if peer.browser:
        subprocess.run(['node', str(ROOT/'tests/fixtures/turn-undo-browser.cjs'),
                        f'http://127.0.0.1:{port}/#/projects/default/sessions/{sid}', revision],
                       check=True, timeout=90)
    else:
        outcome = call('undo', **args)
        assert outcome == dict(undo_state='done', undo_count=2), outcome
    assert notes.read_bytes() == before and not added.exists() and not list(folder.glob('.mdo-undo-*'))
    assert call('list')['undo_state'] == 'done'
    rows = call('diff', path='notes.txt', revision=revision)['rows']
    assert [row['text'] for row in rows] == delta.decode().split('\n')[:-1], (rows, delta)
    print('PASS exact restore, added file removal, corrupt patch, stale revision and confirmation', flush=True)

    def after_restart():
        added.write_bytes(b'new')
        assert call('list')['undo_state'] == 'done'
        assert call('undo', **args)['undo_state'] == 'done'
        assert added.read_bytes() == b'new'
        added.unlink()
        print('PASS retry after restart cannot apply the undo twice', flush=True)
    return after_restart


def check_chain(peer, home, port):
    target = home / 'workspace' / 'chain.txt'
    target.write_bytes(b'base')
    path = create(port)
    sid = path.split('/')[-1]
    folder = home / 'workbench-baselines/default/sessions' / sid / 'turns'

    def review():
        return json.loads(max(folder.glob('*.json'), key=lambda p: int(p.stem)).read_bytes())

    def run(script):
        peer.script = list(script)
        worker, _ = api(port, 'POST', path + '/runs', dict(prompt='append to chain'))
        return terminal(port, worker)

    def undo(row, expected=200):
        payload = dict(method='changes.undo', context=dict(project='default', session=sid),
                       params=dict(scope='turn', turn=row['turn'], revision=row['revision'], confirm=True))
        status, _, raw = request(port, 'POST', '/api/v1/application/call',
                                 headers={'Content-Type': 'application/json'}, body=json.dumps(payload).encode())
        assert status == expected, (status, raw[:600])
        if expected == 409:
            return json.loads(raw)['error']['code']
        assert json.loads(raw)['data']['undo_state'] == 'done'

    paused = run(['X', 402, 'Y', None])
    assert paused['recovery_action'] == 'check_allowance', paused
    partial = review()
    state, _ = api(port, 'GET', path + '/recovery')
    resumed, _ = api(port, 'POST', path + '/resume', dict(recovery_token=state['recovery_token'], decisions=[]))
    assert terminal(port, resumed)['turn_state'] == 'completed'
    combined = review()
    assert combined['previous_turn'] == partial['turn'] and combined['files'][0]['edits'] == 2
    assert target.read_bytes() == b'baseXY'
    assert undo(partial, 409) == 'turn_undo_stale'
    undo(combined)
    assert target.read_bytes() == b'base'
    print('PASS one combined undo across interrupted execution', flush=True)

    assert run(['A', None])['turn_state'] == 'completed'
    first = review()
    assert run(['B', None])['turn_state'] == 'completed'
    assert target.read_bytes() == b'baseAB'
    undo(review())
    assert target.read_bytes() == b'baseA'
    peer.script = None

    def after_restart():
        undo(first)
        assert target.read_bytes() == b'base'
        assert run(['A', None])['turn_state'] == 'completed'
        first_again = review()
        assert run(['B', None])['turn_state'] == 'completed'
        undo(review())
        replacement = target.with_suffix('.replacement')
        replacement.write_bytes(b'baseA')
        replacement.replace(target)
        assert undo(first_again, 409) == 'turn_undo_conflict'
        assert target.read_bytes() == b'baseA'
        peer.script = None
        print('PASS consecutive undo after restart and same-content external replacement blocked', flush=True)
    return after_restart


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    parser.add_argument('--browser', action='store_true')
    args = parser.parse_args()
    exe = args.packed.resolve()
    with tempfile.TemporaryDirectory(prefix='turn-undo-', dir=ROOT / '.build') as tmp:
        home = Path(tmp) / 'home'
        (home / 'workspace').mkdir(parents=True)
        app, port = site(Path(tmp), 'app', exe)
        with ThreadingHTTPServer(('127.0.0.1', 0), Provider) as peer:
            peer.browser = args.browser
            threading.Thread(target=peer.serve_forever, daemon=True).start()
            env = dict(os.environ, HOME=tmp, USERPROFILE=tmp, USE_WEBVIEW='0',
                       MDO_ORNITH_RESPONSES_URL='http://127.0.0.1:1/v1')
            process = start(app, exe, home, env)
            try:
                wait_bootstrap(process, port, app / 'packed.log')
                setup_provider(port, peer.server_port)
                check = exercise(peer, home, port, False)
                chain = check_chain(peer, home, port)
                stop(process)
                process = start(app, exe, home, env)
                wait_bootstrap(process, port, app / 'packed.log')
                check()
                chain()
                exercise(peer, home, port, True)
            finally:
                stop(process)
                peer.shutdown()


if __name__ == '__main__':
    main()

"""Windows packed update through the real relay using a disposable account and Home."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer

from test_remote_manager import ROOT, PASSWORD, WebSocket, free_port, remote_website_fixture, request
from remote_website_fixture import WEBSITE_HOST
from test_remote_bridge import Rpc
from test_update_runtime import Published


def wait(probe, timeout=35):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            value = probe()
            if value:
                return value
        except (OSError, ValueError):
            pass
        time.sleep(.12)
    raise AssertionError(f'timed out at {probe}')


def run(host, website_host, base):
    website, web, _, _ = remote_website_fixture()
    port = free_port()
    site = base / 'site'
    install = base / 'install'
    install.mkdir()
    exe = install / 'mdo.exe'
    home = base / '用户目录'
    shutil.copytree(ROOT / 'app', site)
    config = json.loads((site / 'xs.json').read_text(encoding='utf-8'))
    service = config['services'][0]
    service.update({'class': 'http', 'port': port, 'ip': '127.0.0.1'})
    service.pop('window', None)
    for folder in [site, install]:
        (folder / 'xs.json').write_text(json.dumps(config), encoding='utf-8')
    publisher = ThreadingHTTPServer(('127.0.0.1', 0), Published)
    unity = site / 'generated/mdo_unity.c'
    source = unity.read_text(encoding='utf-8')
    origin = f'http://127.0.0.1:{web}'
    defines = (f'#define MDO_ACCOUNT_SERVICE_ORIGIN "{origin}"\n'
               f'#define MDO_UPDATE_ORIGIN "http://127.0.0.1:{publisher.server_port}"\n'
               f'#define MDO_DISTRIBUTION_PORT {publisher.server_port}\n'
               '#define MDO_DISTRIBUTION_HOST "127.0.0.1"\n#define MDO_DISTRIBUTION_SECURE false\n')
    for build, path in [(80000001, exe), (80000002, base / 'published.exe')]:
        unity.write_text(defines + f'#define MDO_BUILD_ID {build}u\n' + source, encoding='utf-8')
        subprocess.run([str(host), 'pack', str(site), '-o', str(path)], cwd=base, check=True,
                       stdout=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
    Published.package = path.read_bytes()
    Published.build_id = 80000002
    digest = hashlib.sha256(Published.package).hexdigest()
    threading.Thread(target=publisher.serve_forever, daemon=True).start()
    processes, clients = [], []
    env = dict(os.environ, USE_WEBVIEW='0')
    env.pop('MDO_HOME', None)

    def launch(cmd, cwd):
        with (base / 'tests.log').open('ab') as log:
            p = subprocess.Popen(cmd, cwd=cwd, stdout=log, stderr=log, env=env,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        processes.append(p)
        return p

    def api(path, body=None, expected=200):
        headers = {}
        if body is not None:
            headers['X-Mdo-Write-Token'] = request(port, 'GET', '/api/v1/remote')[1]['X-Mdo-Write-Token']
        code, _, raw = request(port, 'GET' if body is None else 'POST', '/api/v1' + path, body, headers)
        assert code == expected, (path, code)
        return json.loads(raw)['data']

    def online():
        value = api('/remote')
        return value if value['stage'] == 'online' else None

    def connect():
        job = api('/connector/devices', dict(action='connect', device_id=device, mode='control'), 202)['job']['id']
        wait(lambda: api('/connector/state')['job']['state'] == 'done')
        ticket = api('/connector/ticket', dict(job_id=job))
        sock = WebSocket(web, {'Origin': 'http://127.0.0.1:12345'}, path=ticket['path'],
                         protocol=ticket['protocol'] + ', xadmin.ticket.' + ticket['ticket'])
        clients.append(sock)
        assert json.loads(sock.recv()[1])['type'] == 'ready'
        hello = json.loads(sock.recv()[1])
        assert hello['mode'] == 'control'
        return Rpc(sock, hello)

    try:
        launch([str(website_host), str(website / 'xs.json')], website)
        wait(lambda: request(web, 'GET', '/admin/login')[0] == 200)
        assert request(web, 'POST', '/api/v1/register',
                       dict(username='remote_update_test', password=PASSWORD))[0] == 201
        # The process starts outside the executable directory with a relative Home.
        original = launch([str(exe), '--', '--home', home.name], base)
        wait(lambda: request(port, 'GET', '/api/v1/remote')[0] == 200)
        api('/account/login', dict(identifier='remote_update_test', password=PASSWORD, remember=True))
        wait(lambda: api('/account')['state'] == 'signed_in')
        account = api('/account')
        assert account['remembered']
        api('/remote', dict(name='test update', allow_remote=True), 202)
        before = wait(online)
        device = before['device_id']
        assert before['allow_remote'] and before['persistent']
        saved = (home / 'config/remote.json').read_bytes()
        rpc = connect()
        status, headers, _, _ = rpc.json('GET', '/api/v1/update')
        assert status['data']['remote_install']
        nonce = [['X-Mdo-Write-Token', headers['X-Mdo-Write-Token']]]
        route = '/api/v1/update/install'
        wait(lambda: api('/update')['status'] == 'available')
        assert rpc.json('POST', '/api/v1/update/download', {}, nonce)[2] == 200
        wait(lambda: api('/update')['ready'])
        assert rpc.json('POST', route, {}, nonce)[2] == 400
        assert rpc.json('POST', route, {'sha256': '0' * 64}, nonce)[2] == 409
        result, _ = rpc.call('POST', route, headers=nonce + [['X-Mdo-Control-Install', 'a'*64]])
        assert result['code'] == 'invalid_request'
        assert request(port, 'POST', route, {'sha256': digest},
                       dict(nonce + [['X-Mdo-Control-Install', 'a'*64]]))[0] == 403
        # A login or identity that cannot survive restart must keep the old process.
        config_path = home / 'config/remote.json'
        config_path.write_text(json.dumps({**json.loads(saved), 'allow_remote': False}), encoding='utf-8')
        refused = rpc.json('POST', route, {'sha256': digest}, nonce)
        assert refused[2] == 409 and refused[0]['error']['code'] == 'remote_restart_unavailable'
        config_path.write_bytes(saved)
        for path in [home / 'data/account/session.bin', *list((home / 'data/remote/accounts').glob('*.bin'))]:
            hidden = path.with_suffix('.fixture-offline')
            path.rename(hidden)
            try:
                refused = rpc.json('POST', route, {'sha256': digest}, nonce)
                assert refused[2] == 409 and refused[0]['error']['code'] == 'remote_restart_unavailable'
                assert not path.exists(), 'installation must not synthesize credentials or device identities'
            finally:
                hidden.rename(path)
        assert api('/update')['ready'] and original.poll() is None
        print('PASS control scope, confirmed package, persistence preflight', flush=True)
        value, _, code, _ = rpc.json('POST', route, {'sha256': digest}, nonce)
        assert code == 202, (code, value)
        first_runtime = rpc.hello['runtime_id']
        original.wait(timeout=65)
        restored = wait(online, 55)
        after = api('/account')
        assert after['remembered'] and after['state'] == 'signed_in'
        assert after['profile']['id'] == account['profile']['id']
        assert restored['allow_remote'] and restored['persistent'] and restored['device_id'] == device
        assert config_path.read_bytes() == saved
        assert not (install / home.name).exists()
        fresh = connect()
        assert fresh.hello['runtime_id'] != first_runtime
        value, headers, code, _ = fresh.json('GET', '/api/v1/update')
        assert code == 200 and value['data']['local_sha256'] == digest
        assert headers['X-Mdo-Write-Token'] != nonce[0][1]
        assert fresh.json('POST', '/api/v1/update', {}, [['X-Mdo-Write-Token', headers['X-Mdo-Write-Token']]])[2] == 200
        print('PASS new EXE, same Home, login and remote device, new runtime and authenticated control write')
    finally:
        for client in clients:
            try: client.close()
            except OSError: pass
        for proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=15)
        # Only this test's restarted executable can match the absolute path.
        subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command',
                        'Get-Process -Name mdo -ErrorAction SilentlyContinue | '
                        'Where-Object { $_.Path -eq $env:MDO_TEST_RESTART_EXE } | '
                        'ForEach-Object { $_.Kill(); $_.WaitForExit(10000) }'],
                       env=dict(env, MDO_TEST_RESTART_EXE=str(exe)), creationflags=subprocess.CREATE_NO_WINDOW)
        publisher.shutdown()
        publisher.server_close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', type=Path, default=ROOT / '.build/host/xs.exe')
    parser.add_argument('--website-host', type=Path, default=WEBSITE_HOST)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT / '.build', prefix='remote-update-') as tmp:
        run(args.host.resolve(), args.website_host.resolve(), Path(tmp))

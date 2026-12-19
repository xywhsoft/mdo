"""Live xwork tasks, mixed status/wait polls, interruptible backoff and wakeup."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_api_runtime import ROOT, free_port, wait_ready, write_site
from test_responses_followup_runtime import api, setup_provider, terminal


def check(host, folder):
    port = free_port()
    config = write_site(folder, port)
    home = folder / 'home'
    calls = {}
    release = folder / 'finish'
    waiting = threading.Event()

    class Model(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            user = next(item['content'] for item in reversed(payload['input']) if item.get('role') == 'user')
            label = user if isinstance(user, str) else user[0]['text']
            stamps = calls.setdefault(label, [])
            step = len(stamps)
            stamps.append(time.monotonic())

            def call(name, args):
                return dict(type='function_call', name=name, arguments=json.dumps(args), call_id=f'poll_{step}')

            output = [dict(type='message', role='assistant', content=[dict(type='output_text', text='Done')])]
            if not step:
                script = ("from pathlib import Path\nimport time,os,sys\nos.chdir(sys.prefix)\n"
                          "for i in range(600):\n"
                          " if Path(" + repr(str(release)) + ").exists(): break\n time.sleep(.02)")
                output = [call('spawn', {'argv': [sys.executable, '-c', script]})]
            elif step < 9:
                prior = [str(item['output']) for item in payload['input']
                         if item.get('type') == 'function_call_output']
                match = re.search(r'"?task_id"?\s*:\s*(\d+)', prior[-1])
                assert match, prior[-1]
                task = int(match[1])
                if not re.search(r'"?finished"?\s*:\s*true', prior[-1]):
                    if step == 1 or step == 4:
                        output = [call('status', {'task_id': task})]
                    else:
                        output = [call('wait', {'task_ids': [task], 'timeout_ms': step % 2})]
                    if step == 3:
                        waiting.set()
            body = json.dumps(dict(id=f'poll-{step}', object='response', status='completed',
                model='fixture-followup', output=output,
                usage=dict(input_tokens=8, output_tokens=4, total_tokens=12))).encode()
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    peer = ThreadingHTTPServer(('127.0.0.1', 0), Model)
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    with (folder/'host.log').open('wb') as log:
        process = subprocess.Popen([str(host), str(config)], cwd=folder,
            env=dict(os.environ, MDO_HOME=str(home), USE_WEBVIEW='0'),
            stdout=log, stderr=log, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    try:
        wait_ready(port, process)
        setup_provider(port, peer.server_port)
        for label in ('wake', 'cancel'):
            release.unlink(missing_ok=True)
            waiting.clear()
            session, _ = api(port, 'POST', '/api/v1/sessions', dict(project_id='default',
                agent_id='mdo.default', model_id='fixture-followup', protocol='openai-responses',
                permission_profile='full-access', max_output_tokens=1024))
            path = '/api/v1/projects/default/sessions/' + session['id']
            run, _ = api(port, 'POST', path+'/runs', {'prompt': label})
            assert waiting.wait(12), (calls, api(port, 'GET', '/api/v1/runs/'+run['id']))
            time.sleep(.25)
            stamps = calls[label]
            assert len(stamps) == 4 and stamps[3]-stamps[2] >= .90, stamps
            before = time.monotonic()
            if label == 'wake':
                release.touch()
            else:
                api(port, 'DELETE', '/api/v1/runs/'+run['id'])
            result = terminal(port, run)
            elapsed = time.monotonic()-before
            assert elapsed < 1.6, (elapsed, result)
            if label == 'wake':
                assert result['state']=='succeeded' and len(stamps)==6, (result, stamps)
            else:
                assert result['state']=='cancelled' and len(stamps)==4, (result, stamps)
            print(f'PASS {label}: {len(stamps)} requests, wake in {elapsed:.2f}s')
    except Exception:
        print((folder/'host.log').read_bytes()[-950:])
        raise
    finally:
        release.touch(exist_ok=True)
        # Let the spawned fixture release its output handles before tearing
        # down its parent and the temporary Home on Windows.
        time.sleep(.5)
        process.terminate()
        process.wait(timeout=10)
        peer.shutdown()
        peer.server_close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', type=Path, required=True)
    with tempfile.TemporaryDirectory(dir=ROOT/'.build', prefix='poll-runtime-') as tmp:
        check(parser.parse_args().host.resolve(), Path(tmp))

"""Replay an interrupted stream in a private Home, then inspect the next model request."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
from http.server import ThreadingHTTPServer

from test_api_runtime import ROOT, free_port, wait_ready, write_site
from test_conversation_groups_runtime import records
from test_responses_followup_runtime import Provider, api, setup_provider


def check(host, folder):
    port = free_port()
    config = write_site(folder, port)
    home = folder / 'home'
    peer = ThreadingHTTPServer(('127.0.0.1', 0), Provider)
    threading.Thread(target=peer.serve_forever, daemon=True).start()
    Provider.requests.clear()

    def start():
        with (folder/'host.log').open('ab') as log:
            return subprocess.Popen([str(host), str(config)], cwd=folder,
                env=dict(os.environ, MDO_HOME=str(home), USE_WEBVIEW='0'), stdout=log, stderr=log,
                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))

    process = start()
    try:
        wait_ready(port, process)
        setup_provider(port, peer.server_port)
        session, _ = api(port, 'POST', '/api/v1/sessions', dict(project_id='default',
            agent_id='mdo.default', model_id='fixture-followup', protocol='openai-responses',
            permission_profile='full-access', max_output_tokens=1024))
        sid = session['id']
        process.terminate()
        process.wait(timeout=10)
        # The visible answer only exists in the event projection, not in the ledger.
        items = records(sid)[0][:4]
        items[2].update(kind=2, text='PROPOSAL_71 draft body')
        items[3].update(kind=11, success=False, text='stream timeout', model_error_kind='timeout',
                        model_http_status=200, model_attempts=1)
        storage = home / 'sessions/default' / sid
        (storage/'ui-events.jsonl').write_text(''.join(json.dumps(i)+'\n' for i in items), encoding='utf8')
        process = start()
        wait_ready(port, process)
        url = f'http://127.0.0.1:{port}/#/projects/default/sessions/{sid}'
        subprocess.run(['node', str(ROOT/'tests/fixtures/interrupted-draft.cjs'), url],
                       cwd=ROOT, check=True, timeout=65)
        assert len(Provider.requests) == 1, len(Provider.requests)
        inputs = Provider.requests[0]['input']
        assert sum('PROPOSAL_71' in str(item) for item in inputs if item.get('role')=='user') == 1, inputs
        assert not any('PROPOSAL_71' in str(item) for item in inputs if item.get('role')=='assistant')
        print('PASS interrupted draft sent exactly once as an explicit user quote')
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=10)
        peer.shutdown()
        peer.server_close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', type=Path, required=True)
    with tempfile.TemporaryDirectory(dir=ROOT/'.build', prefix='draft-runtime-') as tmp:
        check(parser.parse_args().host.resolve(), Path(tmp))

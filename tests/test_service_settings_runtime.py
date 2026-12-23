"""Drive the installed settings shell against an isolated service instance."""
import argparse
import json
from pathlib import Path
import subprocess

from service_fixture import isolated, free_port, ROOT
from test_service_access_runtime import ADMIN


def check(host, browser, width):
    with isolated(host) as f:
        f.session()
        script = f.base / 'service-settings.js'
        port = free_port()
        source = Path(__file__).with_name('service_settings_browser.js').read_text()
        script.write_text(source.replace('__TEST_PORT__', str(port)))
        result = subprocess.run(['node', str(ROOT / "tests/queue_browser_driver.mjs"), str(browser),
            str(f.base / 'profile'), f'http://127.0.0.1:{f.port}/#/settings/service', str(width),
            str(f.base / 'qa.png'), str(script), 'desktop'], timeout=55, capture_output=True)
        assert result.returncode == 0, result.returncode
        report = json.loads(result.stdout)
        view = f.ui('GET', ADMIN)
        assert report['passed'], (report,view['revision'],view['port'],view['listening'],len(view['keys']))
        assert view['listening'] and view['port'] == port
        assert len(view['applications']) == 1 and len(view['keys']) == 2
        assert all(k['revoked'] for k in view['keys'])
        print('service settings passed', width, report['width'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', required=True, type=Path)
    parser.add_argument('--browser', type=Path, default=Path('C:/Program Files/Google/Chrome/Application/chrome.exe'))
    args = parser.parse_args()
    for w in [1366, 390]:
        check(args.host, args.browser, w)

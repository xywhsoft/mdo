"""Upgrade real, disposable Homes from a build that bundled project-explorer."""
import argparse
import json
import os
from pathlib import Path
import shutil
import tempfile

from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    parser.add_argument('--baseline-packed', type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='skill-upgrade-', dir=ROOT/'.build') as raw:
        root = Path(raw)
        env = {**os.environ, 'USERPROFILE': raw, 'MDO_ORNITH_RESPONSES_URL': 'http://127.0.0.1:1/v1'}
        old = site(root, 'baseline', args.baseline_packed)
        new = site(root, 'current', args.packed)

        def boot(server, exe, home):
            path, port = server
            process = start(path, exe, home, env)
            try:
                _, result = wait_bootstrap(process, port, path/'packed.log')
                assert result['data']['ready'], result
            finally:
                stop(process)

        original = root/'original'
        boot(old, args.baseline_packed, original)
        skill = Path('skills/project-explorer')
        entry = skill/'SKILL.md'
        state = Path('data/extensions/state.json')
        key = 'skills:project-explorer'
        assert (original/entry).is_file()
        for case in ('clean', 'edited', 'manual', 'fresh'):
            home = root/case
            if case != 'fresh':
                shutil.copytree(original, home)
            if case == 'edited':
                with (home/entry).open('ab') as output:
                    output.write(b'\nLocal notes\n')
            if case == 'manual':
                records = json.loads((home/state).read_bytes())
                del records[key]
                (home/state).write_text(json.dumps(records), encoding='utf-8')
            before = (home/entry).read_bytes() if case in ('edited', 'manual') else None
            boot(new, args.packed, home)
            if case == 'clean':
                boot(new, args.packed, home)
            if before:
                assert (home/entry).read_bytes() == before, case
            else:
                assert not (home/skill).exists(), case
                assert key not in json.loads((home/state).read_bytes())
            assert (home/'skills/skill-creator/SKILL.md').is_file()
            print('PASS', case, flush=True)


if __name__ == '__main__':
    main()

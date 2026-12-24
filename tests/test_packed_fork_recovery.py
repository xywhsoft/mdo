"""Bounded real xs/TCC fork identity, replay, conflict and restart checks."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from http.server import ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading

from manual_session_history_qa import Model
from test_api_runtime import request
from test_interrupt_runtime import until
from test_packed_home_lease import ROOT, site, start, stop, wait_bootstrap, release_packed_copies
from test_packed_queue_start_recovery import configure_model


def check_live_fork(call, model, home, source_id, browser_origin=None):
    """Run against an existing branch. The writer cannot finish until we release it."""
    path = '/projects/default/sessions/' + source_id

    def finish(run):
        result = until(lambda: (data if (data := call('GET', '/runs/' + run['id'])[0])['terminal'] else None),
                       seconds=20)
        assert result['state'] == 'succeeded', result

    first = call('GET', path + '/history')[0]['last_sequence']
    finish(call('POST', path + '/runs', {'prompt': 'completed-second-turn'}, expected=202)[0])
    previous = call('GET', path + '/history')[0]['last_sequence']
    assert 0 < first < previous
    model.hold = True
    active = call('POST', path + '/runs', {'prompt': 'live-turn-must-not-leak'}, expected=202)[0]
    try:
        assert model.entered.wait(15), 'model request never arrived'
        source = home / 'sessions/default' / source_id
        original = (source / 'snapshot.json').read_bytes()
        call('GET', path + '/history', expected=409)
        history, headers = call('GET', path + '/history?fork=1')
        assert history['last_sequence'] == previous and history['fork_only'] and 'history_token' not in history, history
        match = {'If-Match': headers['etag']}
        if browser_origin:
            subprocess.run(['node', str(ROOT / 'tests/fixtures/live-fork-browser.cjs'),
                            browser_origin, source_id, str(first)], check=True, timeout=35)
        call('POST', path + '/fork', {'title': 'unbounded'}, match, 422)
        for invalid in (previous + 1, previous - 1):
            call('POST', path + '/fork', {'through_sequence': invalid}, match, 422)
        call('POST', path + '/fork', {'through_sequence': previous},
             {'If-Match': f'"mdo-session-{source_id}-999999"'}, 412)
        for sequence, letter in ((first, '8'), (previous, '9')):
            body = {'title': 'Live branch', 'client_session_id': letter * 32, 'through_sequence': sequence}
            child, _ = call('POST', path + '/fork', body, match, 201)
            assert child['parent_session_id'] == source_id and child['forked_through_sequence'] == sequence
            assert call('POST', path + '/fork', body, match, 200)[0]['id'] == child['id']
            target = home / 'sessions/default' / child['id']
            for file in ('snapshot.json', 'ui-events.jsonl'):
                data = (target / file).read_bytes()
                assert b'Seed the fork check.' in data and b'live-turn-must-not-leak' not in data, file
                assert (b'completed-second-turn' in data) == (sequence == previous), file
            child_path = '/projects/default/sessions/' + child['id']
            assert call('GET', child_path + '/history')[0]['last_sequence'] == sequence
        assert original == (source / 'snapshot.json').read_bytes()
        assert not call('GET', '/runs/' + active['id'])[0]['terminal']
    finally:
        model.hold = False
        model.release.set()
    finish(active)
    completed = call('GET', path + '/history')[0]['last_sequence']
    assert completed > previous
    finish(call('POST', child_path + '/runs', {'prompt': 'Independent followup'}, expected=202)[0])
    assert b'Independent followup' not in (source / 'snapshot.json').read_bytes()

    # The resume event itself has no user sequence. Only the first attempt
    # owns the input, and neither attempt belongs to the historical branch.
    model.hold = True
    model.entered.clear()
    model.release = threading.Event()
    try:
        interrupted = call('POST', path + '/runs', {'prompt': 'unfinished-resume-input'}, expected=202)[0]
        assert model.entered.wait(15)
        call('DELETE', '/runs/' + interrupted['id'])
        until(lambda: call('GET', '/runs/' + interrupted['id'])[0]['terminal'], seconds=15)
        recovery = call('GET', path + '/recovery')[0]
        assert recovery['resume_required']
        model.entered.clear()
        resumed = call('POST', path + '/resume', {'decisions': [],
                       'recovery_token': recovery['recovery_token']}, expected=202)[0]
        assert model.entered.wait(15)
        history, headers = call('GET', path + '/history?fork=1')
        assert history['fork_only'] and history['last_sequence'] == completed, history
        branch = call('POST', path + '/fork', {'through_sequence': completed},
                      {'If-Match': headers['etag']}, 201)[0]
        for file in ('snapshot.json', 'ui-events.jsonl'):
            data = (home / 'sessions/default' / branch['id'] / file).read_bytes()
            assert b'live-turn-must-not-leak' in data and b'unfinished-resume-input' not in data
    finally:
        model.hold = False
        model.release.set()
    finish(resumed)


def check(packed, baseline, browser=False):
    with tempfile.TemporaryDirectory(prefix='packed-fork-', dir=ROOT / '.build') as directory:
        base = Path(directory)
        native, port = site(base, 'native', packed)
        class PausableModel(Model):
            attempts = 0

            def do_POST(self):
                # Count arrivals before the gate. The stopped connection may
                # already be gone when the held response is finally released.
                PausableModel.attempts += 1
                if self.server.hold:
                    self.server.entered.set()
                    if not self.server.release.wait(45):
                        return
                try:
                    super().do_POST()
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    pass  # The deliberately cancelled request has no reader.

        model = ThreadingHTTPServer(('127.0.0.1', 0), PausableModel)
        model.hold = False
        model.entered = threading.Event()
        model.release = threading.Event()
        worker = threading.Thread(target=model.serve_forever, daemon=True); worker.start()
        env = dict(os.environ, USE_WEBVIEW='0', USERPROFILE=str(base), MDO_QUEUE_FIXTURE_KEY='fixture-only')
        home = base / 'home'
        process = start(native, packed, home, env)
        evidence = []

        def call(method, path, body=None, headers=None, expected=200):
            status, metadata, raw = request(port, method, '/api/v1' + path,
                body=json.dumps(body).encode() if body is not None else None,
                headers={'Content-Type': 'application/json', **(headers or {})})
            result = json.loads(raw)
            assert status == expected, (status, result)
            return result.get('data'), metadata

        try:
            assert wait_bootstrap(process, port, native / 'packed.log')[1]['data']['ready']
            configure_model(port, f'http://127.0.0.1:{model.server_port}/v1')
            profile = {'project_id': 'default', 'model_id': 'queue-fixture',
                'reasoning_effort': 'none', 'permission_profile': 'balanced', 'workspace_root': str(base)}
            source, _ = call('POST', '/sessions', {**profile, 'title': 'Fork source'}, expected=201)
            path = '/projects/default/sessions/' + source['id']
            run, _ = call('POST', path + '/runs', {'prompt': 'Seed the fork check.'}, expected=202)
            result = until(lambda: (data if (data := call('GET', '/runs/' + run['id'])[0])['terminal'] else None), seconds=15)
            assert result['state'] == 'succeeded', result
            _, headers = call('GET', path)
            tag = headers['etag']; write_token = headers['x-mdo-write-token']
            snapshot = home / 'sessions/default' / source['id'] / 'snapshot.json'
            before = hashlib.sha256(snapshot.read_bytes()).hexdigest()
            body = {'title': 'Stable branch', 'through_sequence': 3, 'client_session_id': 'a' * 32}
            if baseline:
                call('POST', path + '/fork', body, {'If-Match': tag}, 422)
                legacy = {key: value for key, value in body.items() if key != 'client_session_id'}
                first, _ = call('POST', path + '/fork', legacy, {'If-Match': tag}, 201)
                second, _ = call('POST', path + '/fork', legacy, {'If-Match': tag}, 201)
                assert first['id'] != second['id']
                evidence.append({'case': 'same_legacy_post_creates_two_children', 'ids': [first['id'], second['id']]})
            else:
                first, _ = call('POST', path + '/fork', body, {'If-Match': tag}, 201)
                assert first['id'] == body['client_session_id'] and first['parent_session_id'] == source['id']
                target = home / 'sessions/default' / first['id'] / 'snapshot.json'
                target_hash = hashlib.sha256(target.read_bytes()).hexdigest()
                second, _ = call('POST', path + '/fork', body, {'If-Match': tag}, 200)
                assert second['id'] == first['id'] and target_hash == hashlib.sha256(target.read_bytes()).hexdigest()
                evidence.append({'case': 'repeat_same_child', 'statuses': [201, 200], 'id': first['id']})
                for patch in [{'title': 'Different'}, {'through_sequence': 2}]:
                    call('POST', path + '/fork', {**body, **patch}, {'If-Match': tag}, 409)
                evidence.append({'case': 'different_title_or_boundary_rejected', 'status': 409})
                for invalid in ['A' * 32, '../escape', 'short']:
                    call('POST', path + '/fork', {**body, 'client_session_id': invalid}, {'If-Match': tag}, 422)
                call('POST', path + '/fork', {'client_session_id': 'e' * 32}, {'If-Match': tag}, 422)
                call('POST', path + '/fork', body, {'If-Match': '"mdo-session-other-1"'}, 412)
                evidence.append({'case': 'invalid_identity_tail_or_owner_rejected', 'statuses': [422, 412]})
                collision, _ = call('POST', '/sessions', {**profile, 'title': 'Existing ordinary session',
                    'client_session_id': 'c' * 32}, expected=201)
                collision_meta = home / 'sessions/default' / collision['id'] / 'meta.json'
                collision_before = collision_meta.read_bytes()
                call('POST', path + '/fork', {**body, 'client_session_id': 'c' * 32}, {'If-Match': tag}, 409)
                assert collision_meta.read_bytes() == collision_before
                incomplete = home / 'sessions/default' / ('d' * 32)
                incomplete.mkdir(); (incomplete / 'marker').write_bytes(b'preserve incomplete folder')
                call('POST', path + '/fork', {**body, 'client_session_id': 'd' * 32}, {'If-Match': tag}, 409)
                assert (incomplete / 'marker').read_bytes() == b'preserve incomplete folder'
                evidence.append({'case': 'ordinary_and_incomplete_directories_untouched', 'status': 409})
                concurrent = {**body, 'client_session_id': 'b' * 32}
                def submit(_):
                    status, _, raw = request(port, 'POST', '/api/v1' + path + '/fork',
                        body=json.dumps(concurrent).encode(), headers={'Content-Type': 'application/json',
                            'If-Match': tag, 'X-Mdo-Write-Token': write_token})
                    return status, json.loads(raw)
                with ThreadPoolExecutor(max_workers=2) as pool:
                    pair = list(pool.map(submit, range(2)))
                assert sorted(status for status, _ in pair) == [200, 201], pair
                assert all(document['data']['id'] == 'b' * 32 for _, document in pair)
                evidence.append({'case': 'two_matching_submits_one_child', 'statuses': [status for status, _ in pair]})
                renamed, new_headers = call('PATCH', path, {'title': 'Source changed'}, {'If-Match': tag})
                call('POST', path + '/fork', body, {'If-Match': tag}, 200)
                call('PATCH', path, {'archived': True}, {'If-Match': new_headers['etag']})
                call('POST', path + '/fork', body, {'If-Match': tag}, 200)
                call('POST', path + '/fork', {**body, 'client_session_id': 'f' * 32}, {'If-Match': tag}, 409)
                evidence.append({'case': 'replay_reads_changed_or_archived_source_child_without_new_fork', 'status': 200})
                stop(process)
                process = start(native, packed, home, env)
                assert wait_bootstrap(process, port, native / 'packed.log')[1]['data']['ready']
                call('POST', path + '/fork', body, {'If-Match': tag, 'X-Mdo-Write-Token': write_token}, 412)
                restarted, _ = call('POST', path + '/fork', body, {'If-Match': tag}, 200)
                assert restarted['id'] == first['id'] and target_hash == hashlib.sha256(target.read_bytes()).hexdigest()
                evidence.append({'case': 'restart_replay_and_old_write_fence', 'statuses': [412, 200]})
                listing, _ = call('GET', '/sessions')
                children = [item['id'] for item in listing['items'] if item['parent_session_id'] == source['id']]
                assert sorted(children) == ['a' * 32, 'b' * 32], children
            assert before == hashlib.sha256(snapshot.read_bytes()).hexdigest()
            assert PausableModel.attempts == 1
            if not baseline:
                check_live_fork(call, model, home, first['id'], f'http://127.0.0.1:{port}' if browser else None)
                assert PausableModel.attempts == 6, PausableModel.attempts
                evidence.append({'case': 'fork_two_completed_turns_while_parent_stream_is_held', 'status': 201})
                evidence.append({'case': 'fork_excludes_all_attempts_of_resumed_turn', 'status': 201})
                if browser:
                    evidence.append({'case': 'live_timeline_click_and_navigation', 'status': 201})
            return {'baseline': baseline, 'cases': evidence, 'source_snapshot_unchanged': True,
                'model_calls': PausableModel.attempts, 'passed': True}
        finally:
            stop(process); model.shutdown(); model.server_close(); worker.join(timeout=3)
            release_packed_copies(native / packed.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    parser.add_argument('--baseline', action='store_true')
    parser.add_argument('--browser', action='store_true', help='click a historical turn using Playwright and Edge')
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    result = check(args.packed.resolve(), args.baseline, args.browser)
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f"PASS {'baseline' if args.baseline else 'fixed'} packed fork: {len(result['cases'])} cases")


if __name__ == '__main__':
    main()

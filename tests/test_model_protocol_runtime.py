"""Verify provider wire controls and tool dispatch with only loopback model requests."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from model_fixture import conversation_catalog
from test_packed_home_lease import ROOT, release_packed_copies, site, start, stop, wait_bootstrap
from test_responses_followup_runtime import api, terminal


RESPONSES = 'openai-responses'
MESSAGES = 'anthropic-messages'
CHAT = 'openai-chat-completions'
ROTATE = ('resp-key', 'resp-headers', 'gemini-headers', 'deepseek-test', 'claude-headers')
BLOCKED = {'resp-conflict', 'resp-cancelled', 'resp-inprogress', 'resp-item', 'resp-refusal',
           'resp-noargs', 'resp-badargs', 'chat-refusal', 'chat-bare', 'chat-nostop',
           'claude-refusal', 'claude-context', 'claude-nostop', 'claude-context-text',
           'claude-length-text', 'resp-filter'}
MODELS = (*ROTATE, 'resp-final', 'resp-sparse', 'resp-text', 'resp-serial', 'resp-conflict',
          'resp-cancelled', 'resp-inprogress', 'resp-item', 'resp-refusal', 'chat-refusal',
          'chat-bare', 'claude-refusal', 'claude-context', 'claude-error', 'claude-low',
          'claude-high', 'claude-input', 'kimi-k2.5', 'glm-5', 'vendor/deepseek-test',
          'custom-reasoning', 'generic-chat', 'claude-sonnet-4-5', 'claude-none', 'claude-default',
          'resp-noargs', 'resp-badargs', 'chat-nostop', 'claude-nostop', 'claude-context-text',
          'claude-length-text', 'resp-filter', 'resp-repair')
MARKER = 'MOCK_PRIVATE_STATE'
ARGS = {'path': 'task.txt'}


def protocol(name):
    if name.startswith('resp-'):
        return RESPONSES
    return MESSAGES if name.startswith('claude-') else CHAT


def stream(events):
    return 'text/event-stream', ''.join(f'data: {json.dumps(e)}\n\n' for e in events).encode()


def reply(name, first):
    if protocol(name) == RESPONSES:
        call = dict(type='function_call', id='fc', call_id='c', name='read',
                    status='completed', arguments=json.dumps(ARGS))
        reasoning = dict(type='reasoning', id='rs', encrypted_content=MARKER, summary=[])
        message = dict(type='message', role='assistant', id='msg', phase='commentary',
                       content=[dict(type='output_text', text='Checking')])
        output = [reasoning, call] if first else [
            dict(type='message', role='assistant', content=[dict(type='output_text', text='done')])]
        result = dict(id='response', status='completed', model=name, output=output)
        if first and name in ('resp-final', 'resp-conflict', 'resp-text', 'resp-sparse'):
            events = [dict(type='response.output_item.done', output_index=0, item=reasoning)]
            if name == 'resp-text':
                events.append(dict(type='response.output_item.done', output_index=1, item=message))
                output.insert(1, message)
            index = len(output) - 1
            events.append(dict(type='response.output_item.added', output_index=index,
                               item=dict(call, arguments='', status='in_progress')))
            if name != 'resp-final':
                args = {'path': 'other.txt'} if name == 'resp-conflict' else ARGS
                events.append(dict(type='response.function_call_arguments.delta', item_id='fc',
                                   output_index=index, delta=json.dumps(args)))
            if name == 'resp-sparse':
                result['output'] = [call]
            events.extend([dict(type='response.function_call_arguments.done', output_index=index,
                                item_id='fc', arguments=call['arguments']),
                           dict(type='response.output_item.done', output_index=index, item=call),
                           dict(type='response.completed', response=result)])
            return stream(events)
        if first and name == 'resp-refusal':
            message['content'] = [dict(type='refusal', refusal='Mock decline')]
            result['output'] = [message]
        if first and name in ('resp-cancelled', 'resp-inprogress'):
            result['status'] = 'cancelled' if name.endswith('cancelled') else 'in_progress'
        if first and name == 'resp-item':
            call['status'] = 'incomplete'
        if first and name == 'resp-noargs':
            del call['arguments']
        if first and name == 'resp-badargs':
            output.append(dict(call, id='fc2', call_id='c2', arguments='{"path":'))
        if first and name == 'resp-filter':
            result.update(status='incomplete', incomplete_details={'reason': 'content_filter'})
        if first and name == 'resp-repair':
            result.update(status='incomplete', incomplete_details={'reason': 'max_output_tokens'})
    elif protocol(name) == MESSAGES:
        tool = dict(type='tool_use', id='c', name='read',
                    input={'path': 'missing.txt'} if name == 'claude-error' else ARGS)
        stop = {'claude-refusal': 'refusal', 'claude-context': 'model_context_window_exceeded'}
        if first and name == 'claude-input':
            return stream([dict(type='message_start', message={'usage': {'input_tokens': 12}}),
                           dict(type='content_block_start', content_block=tool, index=0),
                           dict(type='content_block_stop', index=0),
                           dict(type='message_delta', delta={'stop_reason': 'tool_use'}),
                           dict(type='message_stop')])
        blocks = [dict(type='redacted_thinking', data=MARKER), tool] if first else [
            dict(type='text', text='done')]
        result = dict(id='a', model=name, type='message', role='assistant', content=blocks,
                      stop_reason=stop.get(name, 'tool_use') if first else 'end_turn')
        if first and name == 'claude-nostop':
            result.pop('stop_reason')
        if first and name in ('claude-context-text', 'claude-length-text'):
            result.update(content=[dict(type='text', text='PARTIAL_DRAFT')],
                          stop_reason='max_tokens' if name == 'claude-length-text' else
                          'model_context_window_exceeded')
    else:
        call = dict(id='c', type='function', function=dict(name='read', arguments=json.dumps(ARGS)))
        msg = dict(role='assistant', content=None if first else 'done')
        if first and name == 'chat-refusal':
            msg['refusal'] = 'Mock decline'
        elif first:
            msg['tool_calls'] = [call]
            if name == 'gemini-headers':
                call['extra_content'] = {'google': {'thought_signature': MARKER}}
            else:
                msg['reasoning_content'] = MARKER
            if name == 'chat-bare':
                mime, data = stream([dict(choices=[dict(index=0, delta=msg)])])
                return mime, data + b'data: [DONE]\n\n'
        result = dict(model=name, choices=[dict(index=0, message=msg,
                      finish_reason='tool_calls' if 'tool_calls' in msg else 'stop')],
                      usage=dict(prompt_tokens=2500, completion_tokens=320, total_tokens=2820,
                                 prompt_cache_hit_tokens=2150))
        if first and name == 'chat-nostop':
            result['choices'][0].pop('finish_reason')
    return 'application/json', json.dumps(result).encode()


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        name = body['model']
        history = self.server.requests.setdefault(name, [])
        history.append(body)
        auth = self.headers.get('Authorization') or self.headers.get('x-api-key')
        self.server.keys.setdefault(name, []).append(auth)
        mime, data = reply(name, len(history) == 1)
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def check(name, history, ui):
    if name in BLOCKED:
        assert len(history) == 1 and 'empty_response' not in ui, (name, len(history))
        assert 'TOOL_OK' not in ui and 'OTHER_OK' not in ui, name
        expected = ('content_filter' if name.endswith(('-refusal', '-filter')) else
                    'context_limit' if name.startswith('claude-context') else
                    'partial_length' if name == 'claude-length-text' else 'unsafe_tool_response')
        kinds = [event['model_error_kind'] for line in ui.splitlines()
                 if 'model_error_kind' in (event := json.loads(line))]
        assert expected in kinds, (name, expected, kinds)
        return
    assert len(history) == 2, (name, len(history))
    first, follow = history
    wire = json.dumps(follow)
    if name == 'resp-repair':
        assert 'TOOL_OK' not in ui and 'function_call_output' not in wire
        assert 'output token limit' in wire and MARKER not in wire
        return
    if name != 'claude-error':
        assert 'TOOL_OK' in wire and 'OTHER_OK' not in wire, name
    if name not in ('claude-input', 'generic-chat'):
        assert MARKER in wire, name
    if name == 'generic-chat':
        assert MARKER not in wire
    if name == 'resp-text':
        assert follow['input'][-3]['phase'] == 'commentary' and 'Checking' in wire
    if name == 'resp-serial':
        assert first['parallel_tool_calls'] is False
    if name == 'claude-error':
        assert follow['messages'][-1]['content'][0]['is_error'] is True
    if name == 'claude-sonnet-4-5':
        assert first['thinking'] == {'type': 'enabled', 'budget_tokens': 2047}
    if name == 'claude-default':
        assert 'thinking' not in first and 'output_config' not in first
    if name == 'claude-none':
        assert first['thinking'] == {'type': 'disabled'}
    if name in ('claude-low', 'claude-high'):
        assert first['thinking'] == {'type': 'adaptive'}
        assert first['output_config']['effort'] == name.split('-')[1]
        if name == 'claude-low':
            assert first['tool_choice']['disable_parallel_tool_use'] is True
    if name == 'deepseek-test':
        assert '"cached_input_tokens":2150' in ui and '"total_tokens":2820' in ui


def run(packed, base, server):
    directory, port = site(base, 'app', packed)
    home = base / 'home'
    (home / 'config').mkdir(parents=True)
    (home / 'workspace').mkdir()
    (home / 'workspace/task.txt').write_text('TOOL_OK')
    (home / 'workspace/other.txt').write_text('OTHER_OK')
    cat = conversation_catalog()
    url = f'http://127.0.0.1:{server.server_port}/v1/'
    cat['providers'][0]['endpoints'] = dict(chat_completions=url + 'chat/completions',
        responses=url + 'responses', anthropic_messages=url + 'messages')
    template = cat['items'][0]
    cat['items'] = []
    for name in MODELS:
        proto = protocol(name)
        item = dict(template, id=name.replace('/', '.'), name=name, wire_model=name, protocols=[proto],
                    default_protocol=proto, capabilities=list(template['capabilities']))
        if name.endswith('-headers'):
            item['headers'] = [dict(name='X-Company', value='fixture'),
                               dict(name='X-Trace', value='${request.id}')]
        if name in ('resp-serial', 'claude-low'):
            item['capabilities'].remove('parallel-tool-calls')
        if name == 'custom-reasoning':
            item['capabilities'].append('reasoning-replay')
        if name == 'claude-default':
            item.update(reasoning_efforts=['default', 'medium'], default_reasoning_effort='default')
        cat['items'].append(item)
    cat['default_model'] = cat['items'][0]['id']
    (home / 'config/models.json').write_text(json.dumps(dict(schema_version=1, patch=cat)))
    paths = {}
    try:
        for key, tenant_change in (('A', False), ('B', False), ('A', True)):
            if tenant_change:
                for item in cat['items']:
                    if item['id'] == 'resp-headers':
                        item['headers'][0]['value'] = 'other-tenant'
                (home / 'config/models.json').write_text(json.dumps(dict(schema_version=1, patch=cat)))
            env = dict(os.environ, USE_WEBVIEW='0', USERPROFILE=str(base), HOME=str(base),
                       MDO_ORNITH_API_KEY='mock-' + key)
            process = start(directory, packed, home, env)
            try:
                assert wait_bootstrap(process, port, directory / 'packed.log')[1]['data']['ready']
                if key == 'A' and not tenant_change:
                    _, hdr = api(port, 'GET', '/api/v1/settings')
                    api(port, 'PATCH', '/api/v1/settings/settings', dict(schema_version=1, patch={
                        'agent': dict(recovery_retries=1, max_task_model_calls=3)}), hdr['etag'])
                cases = ('resp-headers', 'gemini-headers') if tenant_change else ROTATE if key == 'B' else MODELS
                for name in cases:
                    if key == 'A' and not tenant_change:
                        effort = name.split('-')[1] if name in (
                            'claude-low', 'claude-high', 'claude-none', 'claude-default') else 'medium'
                        sess, _ = api(port, 'POST', '/api/v1/sessions', dict(project_id='default',
                            agent_id='mdo.default', model_id=name.replace('/', '.'), protocol=protocol(name),
                            permission_profile='read-only', reasoning_effort=effort, max_output_tokens=2048))
                        paths[name] = '/api/v1/projects/default/sessions/' + sess['id'] + '/runs'
                    task, _ = api(port, 'POST', paths[name], dict(prompt='read the test data'))
                    result = terminal(port, task)
                    assert (result['state'] == 'succeeded') == (name not in BLOCKED), (name, result)
                    history = server.requests[name]
                    if tenant_change:
                        assert server.keys[name] == ['Bearer mock-' + k for k in 'AABA']
                        assert (MARKER in json.dumps(history[-1])) == (name == 'gemini-headers'), name
                    elif key == 'B':
                        prefix = '' if protocol(name) == MESSAGES else 'Bearer '
                        assert server.keys[name] == [prefix + 'mock-' + k for k in 'AAB'], name
                        assert MARKER not in json.dumps(history[-1]), name
                    else:
                        ui = home / 'sessions/default' / sess['id'] / 'ui-events.jsonl'
                        check(name, history, ui.read_text(encoding='utf8'))
                    print('PASS', name, 'tenant' if tenant_change else 'rotate' if key == 'B' else 'wire')
            finally:
                stop(process)
    finally:
        release_packed_copies(directory / packed.name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    args = parser.parse_args()
    with ThreadingHTTPServer(('127.0.0.1', 0), Provider) as server:
        server.requests, server.keys = {}, {}
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory(dir=ROOT / '.build', prefix='protocol-test-') as temp:
                run(args.packed.resolve(), Path(temp), server)
        finally:
            server.shutdown()

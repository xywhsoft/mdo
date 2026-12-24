"""Check actual packed mdo requests against synthetic provider replies on loopback."""
from __future__ import annotations

import argparse
import json
import os
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from model_fixture import conversation_catalog
from test_packed_home_lease import ROOT, release_packed_copies, site, start, stop, wait_bootstrap
from test_responses_followup_runtime import api, terminal


PROTOCOLS = {'claude': 'anthropic-messages', 'gemini': 'openai-chat-completions',
             'gateway': 'openai-chat-completions', 'grok': 'openai-responses'}
ARGS = {'path': 'task.txt'}
CLAUDE = [
    dict(type='thinking', thinking='Checking', signature='CLAUDE_SIG'),
    dict(type='thinking', thinking='', signature='CLAUDE_EMPTY'),
    dict(type='redacted_thinking', data='CLAUDE_REDACTED'),
    dict(type='text', text='Before'),
    dict(type='tool_use', id='toolu_a', name='read', input=ARGS),
    dict(type='redacted_thinking', data='CLAUDE_SECOND'),
    dict(type='text', text='After'),
]
DETAILS = [
    dict(type='reasoning.encrypted', id='r1', data='GATEWAY_STATE', index=3,
         format='anthropic-claude-v1', extension={'keep': True}),
    dict(type='reasoning.text', id='r2', text='split text', signature='GATEWAY_SIG', index=4),
    dict(type='reasoning.summary', summary='summary', index=5),
]
GOOGLE = {'google': {'thought_signature': 'GEMINI_SIG'}}
GROK = [
    dict(type='reasoning', id='rs_a', summary=[], encrypted_content='GROK_ENCRYPTED'),
    dict(type='function_call', id='fc_a', call_id='call_a', name='read', arguments=json.dumps(ARGS)),
]
NEXT_ARGS = {'path': 'next.txt'}
CLAUDE_NEXT = [dict(type='redacted_thinking', data='CLAUDE_ONLY'),
               dict(type='tool_use', id='toolu_b', name='read', input=NEXT_ARGS)]
DETAILS_NEXT = [dict(type='reasoning.encrypted', data='GATEWAY_NEXT', index=0)]
GOOGLE_NEXT = {'google': {'thought_signature': 'GEMINI_NEXT'}}
GROK_NEXT = [dict(type='reasoning', id='rs_b', summary=[], encrypted_content='GROK_NEXT'),
             dict(type='function_call', id='fc_b', call_id='call_b', name='read', arguments=json.dumps(NEXT_ARGS))]


def claude_events():
    yield dict(type='message_start', message={'usage': {'input_tokens': 25}})
    for index, block in enumerate(CLAUDE):
        initial = dict(block)
        fragments = []
        for field in ('thinking', 'signature', 'text'):
            if field in block:
                initial[field] = ''
                value = block[field]
                fragments.extend({'type': field + '_delta', field: part}
                                 for part in (value[:3], value[3:]) if part)
        if 'input' in initial:
            initial['input'] = {}
            fragments.append(dict(type='input_json_delta', partial_json=json.dumps(ARGS)))
        yield dict(type='content_block_start', index=index, content_block=initial)
        for delta in fragments:
            yield dict(type='content_block_delta', index=index, delta=delta)
        yield dict(type='content_block_stop', index=index)
    yield dict(type='message_delta', delta={'stop_reason': 'tool_use'}, usage={'output_tokens': 12})
    yield dict(type='message_stop')


def tool(index):
    return dict(id='call_' + str(index), type='function',
                function=dict(name='read', arguments=json.dumps({'path': ('task.txt', 'other.txt')[index]})))


def chat_events(family):
    if family == 'gemini':
        # Out-of-order tool slots. Only the first parallel call gets a signature.
        yield dict(tool_calls=[dict(tool(1), index=1), dict(tool(0), index=0)])
        for value in ('GEMINI_', 'SIG', 'GEMINI_SIG'):
            yield dict(tool_calls=[dict(index=0, extra_content={'google': {'thought_signature': value}})])
    else:
        yield dict(reasoning_details=[dict(DETAILS[0], data='GATEWAY_')])
        yield dict(reasoning_details=[dict(index=3, data='STATE'),
                                      dict(type='reasoning.text', id='r2', text='split ', index=4)])
        for letter in 'text':
            yield dict(reasoning_details=[dict(index=4, text=letter)])
        yield dict(reasoning_details=[dict(index=4, signature='GATEWAY_SIG'), DETAILS[2]])
        yield dict(tool_calls=[dict(tool(0), index=0)])


def response(model, turn):
    family, transport = model.split('-')
    first = turn == 1
    using_tool = turn <= 2
    events = []
    if family == 'claude':
        result = dict(id='msg_a', type='message', role='assistant', model=model,
                      content=(CLAUDE if first else CLAUDE_NEXT) if using_tool else [dict(type='text', text='done')],
                      stop_reason='tool_use' if using_tool else 'end_turn',
                      usage=dict(input_tokens=25, output_tokens=12))
        if first:
            events = list(claude_events())
    elif family == 'grok':
        result = dict(id='resp_a', object='response', status='completed', model=model,
                      output=(GROK if first else GROK_NEXT) if using_tool else [
                          dict(type='message', role='assistant', content=[dict(type='output_text', text='done')])],
                      usage=dict(input_tokens=25, output_tokens=12))
        if first:
            events = [dict(type='response.output_item.added', output_index=1, item=GROK[1]),
                      dict(type='response.function_call_arguments.delta', item_id='fc_a',
                           delta=GROK[1]['arguments']),
                      dict(type='response.completed', response=result)]
    else:
        msg = dict(role='assistant', content=None if using_tool else 'done')
        if first:
            if family == 'gemini':
                msg['tool_calls'] = [dict(tool(0), extra_content=GOOGLE), tool(1)]
            else:
                msg.update(tool_calls=[tool(0)], reasoning_details=DETAILS)
            events = [dict(choices=[dict(index=0, delta=d)]) for d in chat_events(family)]
            events.append(dict(choices=[dict(index=0, delta={}, finish_reason='tool_calls')]))
        elif using_tool:
            call = dict(id='call_b', type='function', function=dict(name='read', arguments=json.dumps(NEXT_ARGS)))
            msg['tool_calls'] = [call]
            if family == 'gemini':
                call['extra_content'] = GOOGLE_NEXT
            else:
                msg['reasoning_details'] = DETAILS_NEXT
        result = dict(id='chatcmpl_a', object='chat.completion', model=model,
                      choices=[dict(index=0, message=msg, finish_reason='tool_calls' if using_tool else 'stop')],
                      usage=dict(prompt_tokens=25, completion_tokens=12))
    if first and transport == 'sse':
        wire = ''.join('data: ' + json.dumps(event) + '\n\n' for event in events)
        if family in ('gemini', 'gateway'):
            wire += 'data: [DONE]\n\n'
        return 'text/event-stream', wire.encode()
    return 'application/json', json.dumps(result).encode()


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        history = self.server.requests.setdefault(body['model'], [])
        history.append(body)
        mime, payload = response(body['model'], len(history))
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def verify(model, body, follow):
    family = model.split('-')[0]
    key = 'input' if family == 'grok' else 'messages'
    entries = body[key]
    assert 'TOOL_OK' in json.dumps(entries), (model, entries[-1])
    assert follow[key][:len(entries)] == entries, model
    more = follow[key][len(entries):]
    assert 'NEXT_OK' in json.dumps(more), (model, more)
    if family == 'grok':
        assert 'reasoning.encrypted_content' in body['include']
        assert entries[-3] == GROK[0]
        assert entries[-2]['call_id'] == entries[-1]['call_id'] == 'call_a'
        assert more[0] == GROK_NEXT[0] and more[1]['call_id'] == more[2]['call_id'] == 'call_b'
        return
    assistant = next(m for m in entries if m.get('role') == 'assistant')
    if family == 'claude':
        assert assistant['content'] == CLAUDE, assistant
        assert more[0]['content'] == CLAUDE_NEXT, more
    elif family == 'gemini':
        calls = assistant['tool_calls']
        assert [c['id'] for c in calls] == ['call_0', 'call_1']
        assert calls[0].get('extra_content') == GOOGLE and 'extra_content' not in calls[1], calls
        assert 'OTHER_OK' in json.dumps(entries)
        assert more[0]['tool_calls'][0]['extra_content'] == GOOGLE_NEXT
    else:
        assert assistant.get('reasoning_details') == DETAILS, assistant
        assert more[0]['reasoning_details'] == DETAILS_NEXT
    assert 'xllm_' not in json.dumps(assistant)


def run(packed, server, base):
    directory, port = site(base, 'app', packed)
    home = base / 'home'
    (home / 'config').mkdir(parents=True)
    (home / 'workspace').mkdir()
    (home / 'workspace/task.txt').write_text('TOOL_OK')
    (home / 'workspace/other.txt').write_text('OTHER_OK')
    (home / 'workspace/next.txt').write_text('NEXT_OK')
    catalog = conversation_catalog()
    endpoint = f'http://127.0.0.1:{server.server_port}/v1/'
    catalog['providers'][0]['endpoints'] = dict(chat_completions=endpoint + 'chat/completions',
        responses=endpoint + 'responses', anthropic_messages=endpoint + 'messages')
    source = catalog['items'][0]
    catalog['items'] = [dict(source, id=name, name=name, wire_model=name, protocols=[proto],
                             default_protocol=proto)
                        for family, proto in PROTOCOLS.items()
                        for name in (family + '-json', family + '-sse')]
    catalog['default_model'] = catalog['items'][0]['id']
    (home / 'config/models.json').write_text(json.dumps(dict(schema_version=1, patch=catalog)))
    env = dict(os.environ, USE_WEBVIEW='0', USERPROFILE=str(base), HOME=str(base),
               MDO_ORNITH_API_KEY='local-test')
    sessions = {}
    try:
        for reopened in (False, True):
            process = start(directory, packed, home, env)
            try:
                assert wait_bootstrap(process, port, directory / 'packed.log')[1]['data']['ready']
                if not reopened:
                    _, hdr = api(port, 'GET', '/api/v1/settings')
                    api(port, 'PATCH', '/api/v1/settings/settings', {'schema_version': 1,
                        'patch': {'agent': {'recovery_retries': 0, 'max_task_model_calls': 3}}}, hdr['etag'])
                for item in catalog['items']:
                    name = item['id']
                    if not reopened:
                        session, _ = api(port, 'POST', '/api/v1/sessions', dict(project_id='default',
                            agent_id='mdo.default', model_id=name, protocol=item['default_protocol'],
                            permission_profile='read-only', reasoning_effort='medium', max_output_tokens=2048))
                        sessions[name] = '/api/v1/projects/default/sessions/' + session['id']
                    task, _ = api(port, 'POST', sessions[name] + '/runs',
                                  dict(prompt='Continue' if reopened else 'Read the test data'))
                    result = terminal(port, task)
                    assert result['state'] == 'succeeded', (name, result)
                    history = server.requests[name]
                    assert len(history) == (4 if reopened else 3), (name, len(history))
                    if reopened:
                        key = 'input' if name.startswith('grok') else 'messages'
                        assert history[3][key][:-2] == history[2][key], name
                    else:
                        verify(name, history[1], history[2])
                    session_id = sessions[name].rsplit('/', 1)[-1]
                    ui = (home / 'sessions/default' / session_id / 'ui-events.jsonl').read_text(encoding='utf-8')
                    assert not any(prefix in ui for prefix in ('CLAUDE_', 'GEMINI_', 'GATEWAY_', 'GROK_')), name
                    print('PASS', name, 'reopen' if reopened else 'two tool rounds')
            finally:
                stop(process)
    finally:
        release_packed_copies(directory / packed.name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packed', type=Path, required=True)
    args = parser.parse_args()
    with ThreadingHTTPServer(('127.0.0.1', 0), Provider) as server:
        server.requests = {}
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory(dir=ROOT / '.build', prefix='provider-replay-') as tmp:
                run(args.packed.resolve(), server, Path(tmp))
        finally:
            server.shutdown()

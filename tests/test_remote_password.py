"""Isolated website and native host. Independent SCRAM peer for the device gate."""
import argparse
import base64
import hashlib
import hmac
import json
from pathlib import Path
import secrets
import subprocess
import time

from test_remote_manager import run, ROOT, WebSocket, WEBSITE_HOST, PASSWORD
from test_remote_bridge import Rpc


def answer(challenge, password=None, grant=None, transfer=''):
    c = challenge
    assert c['type'] == 'password_required' and c['mechanism'] == 'SCRAM-SHA-256'
    assert c['iterations'] == 600000
    client = secrets.token_hex(32)
    grant_id = grant[0] if grant else ''
    key = grant[1] if grant else hashlib.pbkdf2_hmac('sha256',password.encode(),base64.b64decode(c['salt']),c['iterations'])
    identity = '.'.join([c['owner_id'],c['device_id'],c['runtime_id'],c['peer_id'],c['mode'],transfer,grant_id])
    nonce = client+c['nonce']
    msg = f"n={identity},r={client},r={nonce},s={c['salt']},i={c['iterations']},c=biws,r={nonce}".encode()
    def mac(k,m): return hmac.digest(k,m,'sha256')
    ck = mac(key,b'Client Key')
    sk = mac(key,b'Server Key')
    proof = bytes(a^b for a,b in zip(ck,mac(hashlib.sha256(ck).digest(),msg)))
    signature = mac(sk,msg).hex()
    grant = (client,mac(sk,('mdo.resume.v1.'+signature).encode()))
    return dict(type='password_proof',proof=proof.hex(),client_nonce=client,nonce=c['nonce'],
                resume=grant_id,transfer=transfer), signature, grant


def exercise(client,hello,app,device,call,bearer,website_port,clients,browser=None,legacy=False):
    password='本机设备验证密码 '+secrets.token_hex(8)
    def change(action,status=200,**fields):
        return app('POST','/connector/password',{'action':action,**fields},status)
    def wait():
        end=time.monotonic()+12
        while time.monotonic()<end:
            snapshot=app()
            if snapshot['stage']=='online': return snapshot
            time.sleep(.05)
        raise AssertionError(snapshot)
    def connect(mode='control',locked=True):
        wait()
        listing=call(website_port,'GET','/api/v1/devices',headers=bearer)[0]['data']['devices']
        assert listing[0]['password_required']==(locked and not legacy)
        ticket=call(website_port,'POST','/api/v1/devices/ticket',
                    {'device_id':device,'role':'controller','mode':mode},bearer)[0]['data']
        ws=WebSocket(website_port,{'Origin':'http://127.0.0.1:12345'},path=ticket['path'],
                     protocol=ticket['protocol']+', xadmin.ticket.'+ticket['ticket'])
        clients.append(ws)
        ready=json.loads(ws.recv()[1])
        rpc=Rpc(ws,hello)
        c=rpc.receive()
        assert ready['type']=='ready' and c['type']==('password_required' if locked else 'hello')
        if locked: assert ready['peer_id']==c['peer_id'] and c['mode']==mode and 'direct' not in c and 'rudp' not in c
        return rpc,c
    def close(rpc):
        rpc.socket.close()
        clients.remove(rpc.socket)
        time.sleep(.12)
    def prove(rpc,c,**options):
        proof,sig,grant=answer(c,**options)
        rpc.send(proof)
        result=rpc.receive()
        assert result['type']=='password_ok' and hmac.compare_digest(result['signature'].lower(),sig)
        rpc.hello=rpc.receive()
        assert rpc.hello['type']=='hello' and rpc.hello['runtime_id']==c['runtime_id']
        return grant
    change('set',409,password='密码不足八字')
    assert not app()['password_required']
    assert change('set',password=password)['password_required']
    client.close(); clients.remove(client)
    wait()
    assert app(path='/test-remote-lifecycle')['password_required']
    if browser: browser(device,str(wait()['member_id']),password)
    rpc,c=connect()
    # Until the challenge is satisfied, no business request or signaling is accepted.
    rpc.send({'type':'live_open'})
    rpc.send({'type':'rudp_offer'})
    rpc.socket.send(2,b'MDP1'+bytes(32))
    bad,_,_=answer(c,password='incorrect')
    rpc.send(bad)
    retry=rpc.receive()
    assert retry['error']=='incorrect' and retry['nonce']!=c['nonce']
    rpc.send(bad)
    grant=prove(rpc,retry,password=password)
    rpc.begin('GET','/api/v1/connector/password')
    assert rpc.receive()['type']=='error'
    close(rpc)
    rpc,c=connect('view')
    rpc.send(answer(c,grant=grant)[0])
    retry=rpc.receive()
    assert retry['error']=='expired'
    prove(rpc,retry,password=password)
    close(rpc)
    rpc,c=connect()
    next_grant=prove(rpc,c,grant=grant)
    rpc.send({'type':'password_end'})
    assert rpc.receive()['type']=='password_ended'
    close(rpc)
    rpc,c=connect()
    rpc.send(answer(c,grant=grant)[0])
    fresh=rpc.receive()
    assert fresh['error']=='expired'
    rpc.send(answer(fresh,grant=next_grant)[0])
    assert rpc.receive()['error']=='expired'
    close(rpc)
    rpc,c=connect()
    prove(rpc,c,password=password,transfer=secrets.token_hex(16))
    rpc.begin('GET','/api/v1/remote')
    assert rpc.receive()['type']=='error'
    close(rpc)
    for i in range(4):
        rpc,c=connect('view')
        rpc.send(answer(c,password='wrong password')[0])
        retry=rpc.receive()
        assert retry['error']=='incorrect' and retry['retry_after']==(0 if i<3 else 5)
        close(rpc)
    rpc,c=connect()
    assert c['retry_after']>0
    change('remove',409,current_password='bad password')
    change('begin_reset')
    change('reset',409)
    change('set',password=password+'!',current_password=password)
    rpc.socket.close(); clients.remove(rpc.socket)
    rpc,c=connect()
    prove(rpc,c,password=password+'!')
    assert not change('remove',current_password=password+'!')['password_required']
    rpc.socket.close(); clients.remove(rpc.socket)
    rpc,_=connect(locked=False)
    assert not any(s in json.dumps(app()) for s in (password,'stored_key','server_key','password_ref'))
    print('PASS protected control/view/transfer, fresh proofs, rotation, cross-connection throttle, sealed restore and removal')
    return rpc.socket


def damaged(app, home):
    secret=secrets.token_hex(18)
    app('POST','/connector/password',{'action':'set','password':secret})
    config=(home/'config/remote.json').read_text()
    ref=json.loads(config)['password_ref']
    blob=home/f'data/remote/password-{ref}.bin'
    assert secret not in config and all(k not in blob.read_bytes() for k in (secret.encode(),b'stored_key',b'server_key'))
    blob.write_bytes(b'corrupt fixture')
    state=app(path='/test-remote-lifecycle')
    assert not state['allow_remote'] and state['password_required'] and state['password_unavailable']
    app('POST','/remote',{'allow_remote':True,'name':'broken'},409)
    app('POST','/connector/password',{'action':'begin_reset'})
    app('POST','/connector/password',{'action':'reset'},409)
    app('POST','/account/login',{'identifier':'remote_manager_two','password':PASSWORD,'remember':True})
    end=time.monotonic()+10
    while time.monotonic()<end:
        account=app(path='/account')
        if account['state']=='signed_in' and not account['busy']: break
        time.sleep(.04)
    state=app('POST','/connector/password',{'action':'reset'})
    assert not state['allow_remote'] and not state['password_required'] and not blob.exists()
    print('PASS unreadable verifier blocks re-enable, fresh owner login reset leaves listener disabled')


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--host',type=Path,default=ROOT/'.build/host/xs.exe')
    parser.add_argument('--browser',type=Path)
    parser.add_argument('--playwright',type=Path)
    parser.add_argument('--legacy-ticket',action='store_true')
    args=parser.parse_args()
    fixture={}
    def setup(site,home):
        fixture.update(site=site,home=home)
        if args.legacy_ticket:
            # Simulate the old relay's unknown-field rejection before ticket creation.
            client=site/'src/remote/service_client.c'
            source=client.read_text(encoding='utf8')
            needle='    xvalue* value = MdoAccountServiceJsonDetailed('
            assert source.count(needle)==1
            client.write_text(source.replace(needle,
                '    if (Body && xrtValueObjectHas(Body,XRT_STR_LITERAL("password_required"))) { *Status=400; return NULL; }\n'+needle),encoding='utf8')
        if args.browser:
            html=(site/'web/index.html').read_text(encoding='utf8')
            start=html.index('<section class="settings-section resource-section" id="remote-panel"')
            part=html[start:html.index('</aside>',start)+8].replace('data-settings-panel="remote" hidden','data-settings-panel="remote"')
            (site/'web/__qa_password.html').write_text('<!doctype html><meta charset="utf-8"><link rel="stylesheet" href="/css/remote.css">'+part+'</section>',encoding='utf8')
    def browser(device,owner,password):
        port=json.loads((fixture['site']/'xs.json').read_text(encoding='utf8'))['services'][0]['port']
        options=dict(deviceId=device,password=password,owner=owner,browser=str(args.browser.resolve()),
                     playwright=str(args.playwright.resolve()),url=f'http://127.0.0.1:{port}/__qa_password.html')
        subprocess.run(['node',str(ROOT/'tests/fixtures/remote-password-browser.mjs')],
                       input=json.dumps(options),text=True,check=True,timeout=65)
    run(args.host.resolve(),WEBSITE_HOST.resolve(),lambda **kw:exercise(**kw,browser=browser if args.browser else None,legacy=args.legacy_ticket),
        site_setup=setup,before_logout=lambda app:damaged(app,fixture['home']))

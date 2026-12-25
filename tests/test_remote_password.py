"""Isolated website and native host. Independent SCRAM peer for the device gate."""
import argparse
import base64
import hashlib
import hmac
import json
from pathlib import Path
import secrets
import time

from test_remote_manager import run, ROOT, WebSocket, WEBSITE_HOST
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


def exercise(client,hello,app,device,call,bearer,website_port,clients):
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
        assert listing[0]['password_required']==locked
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
    prove(rpc,c,grant=grant)
    close(rpc)
    rpc,c=connect()
    rpc.send(answer(c,grant=grant)[0])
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


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--host',type=Path,default=ROOT/'.build/host/xs.exe')
    args=parser.parse_args()
    run(args.host.resolve(),WEBSITE_HOST.resolve(),exercise)

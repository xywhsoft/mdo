import assert from "node:assert/strict";
import { createHmac, randomBytes, pbkdf2Sync, createHash } from "node:crypto";
import { createRemoteTransport } from "../app/web/js/api/remote-transport.js";

const deviceId = "d".repeat(32), runtime = "e".repeat(32), peer = "1".repeat(32);
const ticket = { path: "/api/v1/devices/connect", protocol: "xadmin.device-relay.v1",
  ticket: "a".repeat(64), payload_limit: 262123 };
const hello = { type: "hello", version: 1, runtime_id: runtime, mode: "control",
  upload_limit: 8388608, chunk_limit: 65536, window_bytes: 65536, live: true, live_limit: 2097152 };
const c = { type: "password_required", mechanism: "SCRAM-SHA-256", device_id: deviceId,
  peer_id: peer, runtime_id: runtime, owner_id: "17", mode: "control",
  salt: randomBytes(32).toString("base64"), iterations: 600000, retry_after: 0, error: "" };
const password = "🔐测试密码  " + randomBytes(12).toString("hex");
const key = pbkdf2Sync(password, Buffer.from(c.salt,"base64"), c.iterations, 32, "sha256");
let socket, asks = 0, grant, grantId = "", states = [], cancel = false, pause = false;
const mac = (k, text) => createHmac("sha256", k).update(text).digest();
function prove(request) {
  const { client_nonce: client, resume, nonce, proof } = request;
  assert.equal(nonce, c.nonce);
  assert(!JSON.stringify(request).includes(password));
  assert.equal(resume, grantId);
  const ck = mac(grant || key, "Client Key"), sk = mac(grant || key, "Server Key");
  const both = client + nonce;
  const msg = `n=17.${deviceId}.${runtime}.${peer}.control..${resume},r=${client},r=${both},s=${c.salt},i=600000,c=biws,r=${both}`;
  const sig = mac(createHash("sha256").update(ck).digest(),msg);
  assert.equal(proof, ck.map((v,i) => v ^ sig[i]).toString("hex"));
  const signature = mac(sk,msg).toString("hex");
  grant = mac(sk, "mdo.resume.v1." + signature); grantId = client;
  return signature;
}
const transport = createRemoteTransport({
  socket() {
    socket = { readyState: 1, send(data) { this.proof = JSON.parse(data); }, close() { this.readyState = 3; } };
    return socket;
  },
  onState(state) { states.push(state); },
  async askPassword(_,signal) {
    asks++;
    if (pause) return new Promise(resolve => signal.addEventListener("abort", () => resolve(password)));
    return cancel ? null : password;
  },
});
const deliver = value => socket.onmessage({ data: JSON.stringify(value) });
function start() {
  const result = transport.connect({ deviceId, owner: "17", ticket, origin: "http://127.0.0.1:9000" });
  deliver({ type: "ready", device_id: deviceId, peer_id: peer, mode: "control", version: 1, payload_limit: 262123 });
  c.nonce = randomBytes(32).toString("hex"); deliver(c);
  return result;
}
async function proof() {
  for (let i=0; i<300 && !socket.proof; i++) await new Promise(resolve => setTimeout(resolve,10));
  assert(socket.proof);
  return socket.proof;
}
let result = start();
assert.equal(transport.state(),null);
await proof();
socket.proof = null; c.nonce = randomBytes(32).toString("hex");
deliver({ ...c, error: "incorrect" });
deliver({ type: "password_ok", signature: prove(await proof()) });
deliver(hello); await result;
assert.equal(asks,2);
socket.onclose({ code: 1006 });
result = start();
deliver({ type: "password_ok", signature: prove(await proof()) });
deliver(hello); await result;
assert.equal(asks,2);
socket.onclose({ code: 1006 });
ticket.controller_generation = 2;
grant = null; grantId = "";
result = start();
deliver({ type: "password_ok", signature: prove(await proof()) });
deliver(hello); await result;
assert.equal(asks,3);
transport.close();
assert.equal(socket.proof.type,"password_end");
grant = null; grantId = "";
result = start();
await proof();
deliver({ type: "password_ok", signature: "0".repeat(64) });
await assert.rejects(result, { code: "remote_password_failed" });
assert.equal(transport.state(),null);
cancel = true;
await assert.rejects(start(), { code: "remote_password_cancelled" });
pause = true;
result = start();
deliver(hello);
await assert.rejects(result, { code: "remote_password_failed" });
assert.equal(socket.proof,undefined);
assert.equal(states.filter(s => s.connected).length,3);
console.log("PASS password challenge, retry, server signature, resume rotation, explicit close, cancellation and premature hello");

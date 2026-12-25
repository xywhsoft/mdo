// SCRAM-SHA-256 for the mdo JSON handshake. Never put passwords or resume
// material in selection state, browser storage, URLs or transfer documents.
const encoder = new TextEncoder();
const hex = bytes => Array.from(bytes, b => b.toString(16).padStart(2, "0")).join("");
const id = value => typeof value === "string" && /^[a-f0-9]{32}$/.test(value);
export function validChallenge(c, { deviceId, owner, mode, peer }) {
  return c?.type === "password_required" && c.mechanism === "SCRAM-SHA-256" &&
    c.iterations === 600000 && id(c.device_id) && c.device_id === deviceId &&
    c.owner_id === owner && /^[1-9][0-9]{0,19}$/.test(owner) && c.mode === mode &&
    ["view", "control"].includes(mode) && id(c.peer_id) && c.peer_id === peer &&
    id(c.runtime_id) && /^[0-9a-f]{64}$/.test(c.nonce) && /^[a-zA-Z0-9+/]{43}=$/.test(c.salt) &&
    Number.isInteger(c.retry_after) && c.retry_after >= 0 && c.retry_after <= 60 &&
    ["", "incorrect", "expired", "wait"].includes(c.error);
}
async function mac(key, text) {
  const secret = await crypto.subtle.importKey("raw", key, { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  return new Uint8Array(await crypto.subtle.sign("HMAC", secret, encoder.encode(text)));
}
async function derive(password, c) {
  const bytes = encoder.encode(password);
  try {
    const base = await crypto.subtle.importKey("raw", bytes, "PBKDF2", false, ["deriveBits"]);
    const salt = Uint8Array.from(atob(c.salt), ch => ch.charCodeAt(0));
    return new Uint8Array(await crypto.subtle.deriveBits({ name: "PBKDF2", salt,
      iterations: c.iterations, hash: "SHA-256" }, base, 256));
  } finally { bytes.fill(0); }
}
export async function passwordProof(c, password, grant = null, transfer = "") {
  const client = hex(crypto.getRandomValues(new Uint8Array(32)));
  const resume = grant?.id || "";
  const identity = [c.owner_id, c.device_id, c.runtime_id, c.peer_id, c.mode, transfer, resume].join(".");
  const nonce = client + c.nonce;
  const message = `n=${identity},r=${client},r=${nonce},s=${c.salt},i=${c.iterations},c=biws,r=${nonce}`;
  const key = grant?.key || await derive(password, c);
  let ck, sk;
  try {
    ck = await mac(key, "Client Key");
    sk = await mac(key, "Server Key");
    const signature = await mac(await crypto.subtle.digest("SHA-256", ck), message);
    const proof = hex(ck.map((b, i) => b ^ signature[i]));
    const expected = hex(await mac(sk, message));
    const next = await mac(sk, "mdo.resume.v1." + expected);
    return {
      request: { type: "password_proof", client_nonce: client, nonce: c.nonce, proof, transfer, resume },
      expected, grant: { key: next, id: client, identity: passwordIdentity(c, transfer) },
    };
  } finally {
    if (!grant) key.fill(0);
    ck?.fill(0); sk?.fill(0);
  }
}
export function passwordIdentity(c, transfer = "") {
  return [c.owner_id, c.device_id, c.mode, c.runtime_id, c.salt, transfer].join(".");
}

import { t as uiErrorText, t as uiText } from "../i18n.js";

import { createSha256 } from "../utils/sha256.js";
import { passwordIdentity, passwordProof, validChallenge } from "./remote-password.js";

const ID = /^[0-9a-f]{32}$/, SHA = /^[0-9a-f]{64}$/;
const WINDOW = 65536, RESPONSE_LIMIT = 96 * 1024 * 1024;
const encoder = new TextEncoder(), decoder = new TextDecoder("utf-8", { fatal: true });
const allowedHeaders = new Set(["accept", "content-type", "if-match", "if-none-match",
  "x-mdo-write-token", "x-mdo-file-name", "range", "accept-encoding"]);
export function remoteError(code, message, details = null) {
  const error = new Error(message); error.name = "RemoteError"; error.code = code; error.details = details;
  return error;
}
function randomId() {
  return [...crypto.getRandomValues(new Uint8Array(16))].map(b => b.toString(16).padStart(2, "0")).join("");
}
function digest(bytes) { const hash = createSha256(); hash.update(bytes); return hash.hex(); }
function integer(value, max = Number.MAX_SAFE_INTEGER) { return Number.isSafeInteger(value) && value >= 0 && value <= max; }
function rendezvousControl(value, nonce, runtime, fromTarget = false) {
  if (!value || typeof value !== "object" || Array.isArray(value) || value.nonce !== nonce || value.runtime_id !== runtime) return false;
  const count = Object.keys(value).length;
  if (!fromTarget && value.type === "rudp_cancel") return count === 3;
  if (fromTarget && value.type === "rudp_failed") return count === 4 && typeof value.code === "string" && /^[a-z_]{1,32}$/.test(value.code);
  if (!fromTarget && value.type === "rudp_init") return count === 5 && SHA.test(value.public_key) &&
    Array.isArray(value.families) && value.families.length > 0 && value.families.length <= 2 &&
    new Set(value.families).size === value.families.length && value.families.every(family => [4, 6].includes(family));
  if (!fromTarget && value.type === "rudp_dial") return count === 5 && [4, 6].includes(value.family) && [1, 2].includes(value.dialer);
  if (value.type === (fromTarget ? "rudp_selected" : "rudp_select")) return count === 4 && [4, 6].includes(value.family);
  return value.type === (fromTarget ? "rudp_answer" : "rudp_candidates") && count === 5 && [4, 6].includes(value.family) && Array.isArray(value.candidates) &&
    value.candidates.length > 0 && value.candidates.length <= 8 && value.candidates.every(candidate =>
      candidate && Object.keys(candidate).length === 3 && typeof candidate.ip === "string" &&
      /^[0-9a-fA-F:.]{2,64}$/.test(candidate.ip) && integer(candidate.port, 65535) && candidate.port > 0 &&
      ["host", "srflx"].includes(candidate.kind));
}
function chunk(kind, id, offset, bytes) {
  const output = new Uint8Array(29 + bytes.length), view = new DataView(output.buffer);
  output.set(encoder.encode("MDP1")); output[4] = kind;
  for (let i = 0; i < 16; i++) output[5 + i] = parseInt(id.slice(i * 2, i * 2 + 2), 16);
  view.setUint32(21, Math.floor(offset / 0x100000000)); view.setUint32(25, offset >>> 0);
  output.set(bytes, 29); return output;
}
function unpack(buffer) {
  const bytes = new Uint8Array(buffer), view = new DataView(buffer);
  if (bytes.length <= 29 || bytes.length > 29 + 65536 || decoder.decode(bytes.subarray(0, 4)) !== "MDP1" ||
      ![2, 3].includes(bytes[4])) throw remoteError("remote_protocol", "Invalid remote body frame");
  const id = [...bytes.subarray(5, 21)].map(b => b.toString(16).padStart(2, "0")).join("");
  const offset = view.getUint32(21) * 0x100000000 + view.getUint32(25);
  if (!integer(offset)) throw remoteError("remote_protocol", "Invalid remote body offset");
  return { kind: bytes[4], id, offset, bytes: bytes.subarray(29) };
}

// A transport owns one authenticated controller connection. HTTP bodies are
// consumed through ReadableStream; ACK follows consumption, not WS receipt.
// Reconnect never retries a write. Only metadata is retained for receipt checks.
export function createRemoteTransport({ socket = (...args) => new WebSocket(...args),
  directSocket = null, askPassword = null, id = randomId, setTimer = setTimeout, clearTimer = clearTimeout, onState = () => {} } = {}) {
  const client = id(), requests = new Map(), waiting = [], lives = new Map(), uncertain = new Map();
  let connection = null, hello = null, sequence = 0, admitted = 0, generation = 0;
  let connectReject = null, connectTimer = 0;
  let prompting = null, grant = null, pending = null, grantTimer = 0;
  function forget() {
    clearTimer(grantTimer); grantTimer = 0; grant?.key.fill(0); grant = null;
  }
  let direct = null, directReady = false, directTimer = 0, rendezvous = null, probing = null;
  const send = (value, route = connection) => {
    if (route?.readyState !== 1) throw remoteError("remote_offline", uiText("ui.remoteTransport.targetDeviceDisconnected", {}, "目标设备连接已断开"));
    route.send(typeof value === "string" || value instanceof Uint8Array ? value : JSON.stringify(value));
  };
  function release(entry) {
    if (!requests.delete(entry.id)) return;
    const queued = waiting.indexOf(entry); if (queued >= 0) waiting.splice(queued, 1);
    clearTimer(entry.timer); entry.signal?.removeEventListener("abort", entry.abort);
    entry.upload?.fill(0); entry.upload = null; entry.queue.length = 0;
    if (entry.admitted) admitted--;
    drain();
  }
  function reject(entry, error) {
    if (!requests.has(entry.id)) return;
    entry.controller?.error(error); entry.reject(error); release(entry);
  }
  function receipt(entry) {
    return { id: entry.id, runtime_id: entry.runtime, client_id: client, sequence: entry.sequence };
  }
  function remember(entry, meta = receipt(entry)) {
    uncertain.set(entry.id, meta);
    while (uncertain.size > 64) uncertain.delete(uncertain.keys().next().value);
    return meta;
  }
  function cancel(entry) {
    if (!entry.admitted || !hello) return;
    try { send({ type: "cancel", id: entry.id }, entry.socket); }
    catch (error) { routeFailure(entry.socket, error); }
  }
  function routeFailure(route, error) {
    if (route === direct && direct) loseDirect(route, error);
    else if (route === connection && connection) disconnect(error);
  }
  function currentRoute() {
    if (directReady && direct?.readyState !== 1) loseDirect(direct);
    return directReady ? direct : connection;
  }
  function disconnect(error = remoteError("remote_offline", uiText("ui.target.targetDeviceIsOfflineTheOperationWillNotRun", {}, "目标设备离线，操作不会转到本机"))) {
    if (prompting && error.code === "remote_offline") error = remoteError("remote_password_cancelled", uiText("devices.password.interrupted"));
    prompting?.abort(); prompting = null;
    pending?.grant.key.fill(0); pending = null;
    if (error.code === "remote_revoked" || error.code?.startsWith("remote_password")) forget();
    else if (grant && !grantTimer) grantTimer = setTimer(forget, 60000);
    const old = connection; connection = null; hello = null; generation++;
    const oldDirect = direct; direct = null; directReady = false; clearTimer(directTimer); oldDirect?.close();
    probing?.finish(false); probing = null;
    rendezvous?.finish(false); rendezvous = null;
    clearTimer(connectTimer); connectReject?.(error); connectReject = null;
    for (const entry of [...requests.values()]) {
      let failure = error;
      if (entry.write && entry.admitted) {
        const meta = remember(entry);
        failure = remoteError("remote_result_unconfirmed", uiText("ui.remoteTransport.remoteWriteIsUnconfirmedCheckTheTargetStateDo", {}, "远程写入的结果尚未确认，请核对目标状态，勿重复提交"), meta);
      }
      reject(entry, failure);
    }
    waiting.length = 0;
    for (const live of [...lives.values()]) live.fail(error);
    old?.close(); onState({ connected: false, error });
  }
  function pull(entry) {
    if (!entry.controller) return;
    if (entry.demand && entry.queue.length) {
      const bytes = entry.queue.shift(); entry.demand = false; entry.consumed += bytes.length;
      entry.controller.enqueue(bytes);
      try { send({ type: "download_ack", id: entry.id, offset: entry.consumed }, entry.socket); }
      catch (error) { routeFailure(entry.socket, error); return; }
    }
    if (entry.ended && !entry.queue.length) { entry.controller.close(); release(entry); }
  }
  function admit(entry) {
    if (!requests.has(entry.id)) return;
    if (entry.signal?.aborted) { entry.abort(); return; }
    if (entry.write && sequence === Number.MAX_SAFE_INTEGER) {
      reject(entry, remoteError("remote_capacity", "Remote write sequence exhausted")); return;
    }
    entry.admitted = true; entry.runtime = hello.runtime_id; admitted++;
    entry.socket = currentRoute();
    entry.sequence = entry.write ? ++sequence : 0;
    send({ type: "request", id: entry.id, runtime_id: entry.runtime, client_id: client,
      sequence: entry.sequence, method: entry.method, path: entry.path, headers: entry.headers,
      bytes: entry.upload.length, sha256: digest(entry.upload),
      ...(hello.window_max ? {window_bytes: entry.window} : {}) }, entry.socket);
  }
  function drain() {
    if (!hello || !connection) return;
    while (hello && connection && admitted < 3 && waiting.length) {
      const entry = waiting.shift();
      try { admit(entry); } catch (error) { routeFailure(entry.socket, error); }
    }
  }
  function upload(entry, offset) {
    if (!entry.upload || offset !== entry.sent) throw remoteError("remote_protocol", "Invalid upload acknowledgement");
    if (offset === entry.upload.length) { entry.upload.fill(0); entry.upload = null; return; }
    const end = Math.min(offset + hello.chunk_limit, entry.upload.length);
    send(chunk(1, entry.id, offset, entry.upload.subarray(offset, end)), entry.socket); entry.sent = end;
  }
  function receive(value, route = connection) {
    const entry = requests.get(value.id);
    if (!entry || entry.socket !== route) return; // Cancelled or another route's queued frames.
    if (value.type === "request_ready" || value.type === "upload_ack") upload(entry, value.offset);
    else if (value.type === "response") {
      if (entry.controller || !integer(value.status, 599) || value.status < 200 ||
          !Array.isArray(value.headers) || value.headers.length > 64) throw remoteError("remote_protocol", "Invalid response head");
      const headers = new Headers(value.headers), length = headers.get("Content-Length");
      if (length !== null && (!/^(0|[1-9][0-9]*)$/.test(length) || !integer(Number(length), RESPONSE_LIMIT)))
        throw remoteError("remote_protocol", "Invalid response length");
      entry.length = entry.method === "HEAD" ? 0 : length === null ? null : Number(length);
      const empty = entry.method === "HEAD" || [204, 205, 304].includes(value.status);
      if (empty) entry.length = 0;
      const body = new ReadableStream({ start(controller) { entry.controller = controller; },
        pull() { entry.demand = true; pull(entry); }, cancel() { entry.abort(); } }, { highWaterMark: 0 });
      const coding = headers.get("Content-Encoding");
      let decoded = body;
      if (!empty && coding) {
        if (coding !== "gzip" || typeof DecompressionStream !== "function")
          throw remoteError("remote_protocol", "Unsupported response compression");
        let bytes = 0;
        decoded = body.pipeThrough(new DecompressionStream("gzip")).pipeThrough(new TransformStream({
          transform(chunk, controller) {
            bytes += chunk.length;
            if (bytes > RESPONSE_LIMIT) throw remoteError("remote_protocol", "Decoded response exceeds limit");
            controller.enqueue(chunk);
          },
        }));
        headers.delete("Content-Encoding"); headers.delete("Content-Length");
      }
      entry.resolve(new Response(empty ? null : decoded, { status: value.status, headers }));
    } else if (value.type === "end") {
      if (!entry.controller || value.bytes !== entry.received || (entry.length !== null && value.bytes !== entry.length))
        throw remoteError("remote_protocol", "Incomplete remote response");
      entry.ended = true; pull(entry);
    } else if (value.type === "receipt" || value.type === "error") {
      const meta = { ...receipt(entry), ...value };
      if (entry.query) { entry.resolve(value); release(entry); }
      else {
        const unknown = entry.write && value.outcome !== "not_started";
        if (unknown) remember(entry, meta);
        reject(entry, remoteError(unknown ? "remote_result_unconfirmed" : value.code || "remote_request_failed",
          unknown ? uiText("ui.remoteTransport.remoteWriteIsUnconfirmedCheckTheResultBeforeContinuing", {}, "远程写入的结果尚未确认，请核对后再操作") : uiText("ui.remoteTransport.theTargetDeviceRejectedThisOperation", {}, "目标设备拒绝了此操作"), meta));
      }
    } else throw remoteError("remote_protocol", "Unexpected remote response");
  }
  function receiveBody(frame, route = connection) {
    if (frame.kind === 3) { const live=lives.get(frame.id); if (live?.socket===route) live.body(frame); return; }
    const entry = requests.get(frame.id); if (!entry || entry.socket !== route) return;
    if (!entry.controller || entry.ended || frame.offset !== entry.received ||
        frame.bytes.length > RESPONSE_LIMIT - entry.received ||
        entry.received + frame.bytes.length - entry.consumed > entry.window ||
        (entry.length !== null && frame.bytes.length > entry.length - entry.received))
      throw remoteError("remote_protocol", "Invalid remote response body");
    entry.received += frame.bytes.length; entry.queue.push(frame.bytes); pull(entry);
  }
  async function fetchTarget(path, options = {}) {
    const epoch = generation, runtime = hello?.runtime_id;
    if (!hello) throw remoteError("remote_offline", uiText("ui.target.targetDeviceIsOfflineTheOperationWillNotRun", {}, "目标设备离线，操作不会转到本机"));
    if (typeof path !== "string" || !path.startsWith("/api/v1/") || path.startsWith("/api/v1/connector/"))
      throw remoteError("remote_scope", "This endpoint is outside the selected target");
    const method = (options.method || "GET").toUpperCase(), write = !["GET", "HEAD"].includes(method);
    if (!["GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"].includes(method)) throw new TypeError(uiErrorText("error.detail.unsupportedRemoteMethod", {}, "Unsupported remote method"));
    if (write && hello.mode !== "control") throw remoteError("read_only", uiText("ui.remoteTransport.thisDeviceConnectionIsReadOnly", {}, "当前设备连接为只读模式"));
    if (requests.size >= 64 || sequence === Number.MAX_SAFE_INTEGER) throw remoteError("remote_capacity", "Wait for remote operations to finish");
    const headerValues = new Headers(options.headers);
    if (!write && typeof DecompressionStream === "function") headerValues.set("Accept-Encoding", "gzip");
    const headers = [...headerValues].map(pair => pair);
    if (headers.some(([name]) => !allowedHeaders.has(name))) throw new TypeError(uiErrorText("error.detail.unsupportedRemoteHeader", {}, "Unsupported remote header"));
    const body = options.body;
    let bytes;
    if (body == null) bytes = new Uint8Array();
    else if (typeof body === "string") bytes = encoder.encode(body);
    else if (body instanceof Uint8Array) bytes = body.slice();
    else if (body instanceof ArrayBuffer) bytes = new Uint8Array(body.slice(0));
    else if (body instanceof Blob && body.size <= hello.upload_limit) bytes = new Uint8Array(await body.arrayBuffer());
    else throw new TypeError(uiErrorText("error.detail.unsupportedRemoteBody", {}, "Unsupported remote body"));
    if (epoch !== generation || runtime !== hello?.runtime_id) { bytes.fill(0); throw remoteError("remote_offline", "Target connection changed"); }
    if (bytes.length > hello.upload_limit || (!write && bytes.length)) { bytes.fill(0); throw new TypeError(uiErrorText("error.detail.remoteBodyExceedsItsLimit", {}, "Remote body exceeds its limit")); }
    if (requests.size >= 64) { bytes.fill(0); throw remoteError("remote_capacity", "Wait for remote operations to finish"); }
    return new Promise((resolve, rejectPromise) => {
      const entry = { id: id(), method, path, headers, write, upload: bytes, queue: [],
        window: hello.window_max || WINDOW,
        priority: write ? 3 : path.includes("before=") ? 0 : /\/(conversation|bootstrap|project-purge-intent)(\?|$)/.test(path) ? 2 : 1,
        sent: 0, received: 0, consumed: 0, resolve, reject: rejectPromise, signal: options.signal };
      entry.abort = () => {
        if (!requests.has(entry.id)) return;
        const error = new DOMException("Target request cancelled", "AbortError");
        if (entry.write && entry.admitted) error.details = remember(entry);
        cancel(entry);
        reject(entry, error);
      };
      requests.set(entry.id, entry);
      entry.signal?.addEventListener("abort", entry.abort, { once: true });
      entry.timer = setTimer(() => {
        if (entry.write && entry.admitted) remember(entry);
        const error = remoteError(entry.write && entry.admitted ? "remote_result_unconfirmed" : "remote_timeout", "Remote request deadline exceeded", receipt(entry));
        cancel(entry); reject(entry, error);
      }, 75000);
      if (entry.signal?.aborted) entry.abort(); else {
        waiting.push(entry); waiting.sort((a,b) => b.priority - a.priority); drain();
      }
    });
  }
  function liveSocket(token) {
    const liveId = id(); let offset = 0, eventSequence = 0, event = null;
    const route = currentRoute();
    const current = { socket: route, readyState: 0, onopen: null, onmessage: null, onerror: null, onclose: null,
      send(data) {
        if (current.readyState !== 1 || typeof data !== "string" || encoder.encode(data).length > 4096)
          throw remoteError("remote_live", "Live channel is unavailable");
        try { send({ type: "live_send", id: liveId, data }, route); }
        catch (error) { routeFailure(route, error); throw error; }
      },
      close() {
        if (current.readyState >= 2) return;
        current.readyState = 3; lives.delete(liveId); event = null;
        if (hello && route?.readyState === 1) { try { send({ type: "live_close", id: liveId }, route); } catch (error) { routeFailure(route, error); } }
      },
      fail(error) { current.close(); current.onclose?.({ code: error.code === "remote_revoked" ? 1008 : 1006 }); },
      text(value) {
        if (value.type === "live_opened") { current.readyState = 1; current.onopen?.({}); }
        else if (value.type === "live_closed" || value.type === "error") current.fail(remoteError(value.code || "remote_live", uiErrorText("error.remoteLiveClosed", {}, "Live channel closed")));
        else if (value.type === "live_event") {
          if (event || value.offset !== offset || value.sequence !== eventSequence + 1 ||
              !integer(value.bytes, hello.live_limit) || !SHA.test(value.sha256)) throw remoteError("remote_protocol", uiErrorText("error.remoteEventInvalid", {}, "Invalid live event"));
          event = { ...value, data: new Uint8Array(value.bytes), received: 0, hash: createSha256() };
        } else if (value.type === "live_event_end") {
          if (!event || value.sequence !== event.sequence || value.offset !== offset ||
              event.received !== event.bytes || event.hash.hex() !== event.sha256) throw remoteError("remote_protocol", uiErrorText("error.remoteEventIncomplete", {}, "Incomplete live event"));
          const data = decoder.decode(event.data); eventSequence = event.sequence; event = null;
          current.onmessage?.({ data });
        } else throw remoteError("remote_protocol", uiErrorText("error.remoteEventUnexpected", {}, "Unexpected live event"));
      },
      body(frame) {
        if (!event || frame.offset !== offset || frame.bytes.length > event.bytes - event.received)
          throw remoteError("remote_protocol", "Invalid live event body");
        event.data.set(frame.bytes, event.received); event.hash.update(frame.bytes);
        event.received += frame.bytes.length; offset += frame.bytes.length;
        send({ type: "live_ack", id: liveId, offset }, route);
      },
    };
    if (!hello?.live || lives.size) throw remoteError("remote_live", "Live subscription is unavailable");
    lives.set(liveId, current);
    try { send({ type: "live_open", id: liveId, runtime_id: hello.runtime_id, token }, route); }
    catch (error) { lives.delete(liveId); routeFailure(route, error); throw error; }
    return current;
  }
  function loseDirect(active, error = remoteError("remote_offline", uiText("ui.remoteTransport.directConnectionInterruptedUsingServerRelay", {}, "直连中断，已使用服务器中转"))) {
    if (active !== direct) return;
    direct = null; directReady = false; clearTimer(directTimer); active.close();
    if (rendezvous?.socket === active) {
      try { send({ type: "rudp_cancel", nonce: rendezvous.nonce, runtime_id: rendezvous.runtime }, connection); } catch {}
      rendezvous.finish(false); rendezvous = null;
    }
    for (const entry of [...requests.values()]) if (entry.socket === active) {
      let failure = error;
      if (entry.write && entry.admitted) failure = remoteError("remote_result_unconfirmed",
        uiText("ui.remoteTransport.remoteWriteIsUnconfirmedCheckTheTargetStateDo", {}, "远程写入的结果尚未确认，请核对目标状态，勿重复提交"), remember(entry));
      reject(entry, failure);
    }
    for (const live of [...lives.values()]) if (live.socket === active) live.fail(error);
    if (hello) onState({ connected: true, hello, route: "relay" });
  }
  function probeDirect(offer, relay, token, kind = "lan") {
    if (relay !== connection || token !== generation || !hello) return Promise.resolve(false);
    let active, settled = false, timer = 0, resolveReady;
    const abort = new AbortController(), ready = new Promise(resolve => { resolveReady = resolve; });
    const probe = { finish(value) {
      if (settled) return;
      settled = true; clearTimer(timer); if (directTimer === timer) directTimer = 0;
      if (probing === probe) probing = null;
      if (!value) {
        abort.abort();
        if (active && active === direct) loseDirect(active); else active?.close();
      }
      resolveReady(value);
    } };
    const finish = value => probe.finish(value);
    probing = probe;
    // One budget covers local startup, WebSocket open and peer authorization.
    // A canceled factory may still resolve; its late socket is closed below.
    timer = setTimer(() => finish(false), kind === "xrudp" ? 12000 : 6000); directTimer = timer;
    try {
      Promise.resolve(directSocket(kind === "xrudp" ? { transport: "xrudp", offer } : offer, { signal: abort.signal })).then(candidate => {
        active = candidate;
        if (settled) { active?.close(); return; }
        if (relay !== connection || token !== generation || !hello || probing !== probe || !active || active.readyState >= 2) {
          finish(false); return;
        }
        direct = active; active.binaryType = "arraybuffer";
        if (kind === "xrudp") rendezvous = { socket: active, nonce: offer.nonce, runtime: offer.runtime_id, finish };
        active.onmessage = ({data}) => {
          if (active !== direct) return;
          try {
            if (data instanceof ArrayBuffer) {
              if (!directReady) throw remoteError("remote_protocol", "Body before direct authorization");
              receiveBody(unpack(data), active); return;
            }
            if (typeof data !== "string" || encoder.encode(data).length > 262123)
              throw remoteError("remote_protocol", "Invalid direct response");
            const value = JSON.parse(data);
            if (!directReady) {
              if (kind === "xrudp" && value.type === "rudp_forward") {
                const control = value.payload;
                if (Object.keys(value).length !== 2 || !rendezvousControl(control, offer.nonce, offer.runtime_id) || encoder.encode(data).length > 4096)
                  throw remoteError("remote_protocol", "Invalid rendezvous control");
                send(control, relay); return;
              }
              if (value.type !== "direct_ready" || value.version !== 1 || value.runtime_id !== hello.runtime_id ||
                  value.mode !== hello.mode || value.peer_id !== offer.peer_id || (kind === "xrudp" && value.transport !== "xrudp"))
                throw remoteError("remote_protocol", "Direct authority differs from selected target");
              directReady = true;
              finish(true); onState({ connected: true, hello, route: kind }); return;
            }
            const live = lives.get(value.id);
            if (live?.socket === active) live.text(value); else receive(value, active);
          } catch (error) { loseDirect(active, error); finish(false); }
        };
        active.onerror = () => { loseDirect(active); finish(false); };
        active.onclose = () => { loseDirect(active); finish(false); };
      }).catch(() => finish(false));
    } catch { finish(false); /* Relay stays usable during negotiation. */ }
    return ready;
  }
  async function chooseDirect(lan, rudp, relay, token, owner, peer) {
    if (typeof owner === "string" && /^[1-9][0-9]{0,19}$/.test(owner) &&
        rudp && rudp.version === 2 && rudp.peer_id === peer && rudp.runtime_id === hello?.runtime_id &&
        rudp.mode === hello?.mode && rudp.owner_id === owner && ID.test(rudp.nonce)) {
      if (await probeDirect(rudp, relay, token, "xrudp")) return;
    }
    if (lan && relay === connection && token === generation && hello && !directReady)
      await probeDirect(lan, relay, token);
  }
  return {
    fetch: fetchTarget, liveSocket,
    close() {
      if (grant && hello) {
        try { send({ type: "password_end" }); } catch { /* Local erasure is unconditional. */ }
      }
      forget(); disconnect();
    },
    state: () => hello, uncertain: () => [...uncertain.values()],
    queryReceipt(meta) {
      if (!hello || requests.has(meta.id) || !ID.test(meta.id) || !ID.test(meta.runtime_id) || meta.client_id !== client || !integer(meta.sequence) || !meta.sequence)
        return Promise.reject(remoteError("remote_receipt", "Receipt is unavailable"));
      return new Promise((resolve, rejectPromise) => {
        const entry = { ...meta, query: true, queue: [], resolve, reject: rejectPromise, socket: currentRoute() };
        requests.set(meta.id, entry); entry.timer = setTimer(() => reject(entry, remoteError("remote_timeout", "Receipt deadline exceeded")), 5000);
        try { send({ ...meta, type: "receipt" }, entry.socket); } catch (error) { routeFailure(entry.socket, error); }
      });
    },
    connect({ origin, ticket, deviceId, mode = "control", owner }) {
      if (connection) { forget(); disconnect(); }
      if (grant && grant.generation !== ticket?.controller_generation) forget();
      return new Promise((resolve, rejectPromise) => {
        connectReject = rejectPromise; let relayReady = false, relayPeer = "";
        let challenged = "", verified = false, authUntil = 0;
        try {
          const url = new URL(origin);
          if (!["http:", "https:"].includes(url.protocol) || url.username || url.password || url.pathname !== "/" || url.search || url.hash ||
              !ID.test(deviceId) || !["control", "view"].includes(mode) || ticket.path !== "/api/v1/devices/connect" ||
              ticket.protocol !== "xadmin.device-relay.v1" || !SHA.test(ticket.ticket) || ticket.payload_limit !== 262123)
            throw remoteError("remote_protocol", "Invalid device ticket");
          url.pathname = ticket.path; url.protocol = url.protocol === "https:" ? "wss:" : "ws:";
          const active = socket(url.href, [ticket.protocol, `xadmin.ticket.${ticket.ticket}`]);
          connection = active; active.binaryType = "arraybuffer";
          async function challenge(value) {
            if (!validChallenge(value, { deviceId, owner, mode, peer: relayPeer }) ||
                !globalThis.crypto?.subtle || verified || prompting || (challenged && (!pending || challenged !== value.runtime_id)))
              throw remoteError("remote_password_failed", uiText("devices.password.failed"));
            challenged = value.runtime_id;
            pending?.grant.key.fill(0); pending = null;
            clearTimer(connectTimer);
            authUntil ||= Date.now() + 175000;
            connectTimer = setTimer(() => disconnect(remoteError("remote_password_cancelled", uiText("devices.password.interrupted"))),
              Math.max(1, authUntil - Date.now()));
            if (value.error || grant?.identity !== passwordIdentity(value)) forget();
            const controller = prompting = new AbortController();
            let password = null;
            if (!grant) {
              if (!askPassword) throw remoteError("remote_password_failed", uiText("devices.password.failed"));
              onState({ connected: false, waitingForPassword: true });
              password = await askPassword(value, controller.signal);
              if (controller.signal.aborted || active !== connection) return;
              if (password == null) throw remoteError("remote_password_cancelled", uiText("devices.password.cancelled"));
            }
            const reply = await passwordProof(value, password, grant);
            if (controller.signal.aborted || active !== connection) { reply.grant.key.fill(0); return; }
            forget(); prompting = null; pending = reply;
            clearTimer(connectTimer);
            connectTimer = setTimer(() => disconnect(remoteError("remote_password_failed", uiText("devices.password.interrupted"))), 10000);
            send(reply.request, active);
          }
          connectTimer = setTimer(() => disconnect(remoteError("remote_timeout", "Target handshake deadline exceeded")), 10000);
          active.onmessage = ({ data }) => {
            if (active !== connection) return;
            try {
              if (data instanceof ArrayBuffer) { if (!hello) throw remoteError("remote_protocol", "Body before handshake"); receiveBody(unpack(data)); return; }
              if (typeof data !== "string" || encoder.encode(data).length > 262123) throw remoteError("remote_protocol", "Invalid remote message");
              const value = JSON.parse(data);
              if (!hello) {
                if (!relayReady && value.type === "ready" && value.version === 1 && value.device_id === deviceId &&
                    value.mode === mode && ID.test(value.peer_id) && value.payload_limit === 262123) { relayReady = true; relayPeer = value.peer_id; return; }
                if (relayReady && value.type === "password_required") {
                  void challenge(value).catch(error => {
                    if (active === connection) disconnect(error.code?.startsWith?.("remote_password") ? error :
                      remoteError("remote_password_failed", uiText("devices.password.failed")));
                  });
                  return;
                }
                if (challenged && !verified) {
                  if (!pending || value.type !== "password_ok" || value.signature !== pending.expected)
                    return disconnect(remoteError("remote_password_failed", uiText("devices.password.failed")));
                  grant = pending.grant; grant.generation = ticket.controller_generation; pending = null; verified = true;
                  return;
                }
                if (verified && value.runtime_id !== challenged)
                  return disconnect(remoteError("remote_password_failed", uiText("devices.password.failed")));
                if (!relayReady || value.type !== "hello" || value.version !== 1 || !ID.test(value.runtime_id) || value.mode !== mode ||
                    value.upload_limit !== 8388608 || value.chunk_limit !== WINDOW || value.window_bytes !== WINDOW ||
                    value.live !== true || value.live_limit !== 2097152 ||
                    (value.window_max !== undefined && (!integer(value.window_max,262144) ||
                      value.window_max < WINDOW || value.window_max % 16384))) throw remoteError("remote_protocol", "Invalid target handshake");
                const offer = value.direct, rudp = value.rudp; delete value.direct; delete value.rudp;
                if (!verified) forget();
                hello = Object.freeze(value); clearTimer(connectTimer); connectReject = null;
                onState({ connected: true, hello, route: "relay" }); resolve(hello);
                if ((offer || rudp) && directSocket) void chooseDirect(offer, rudp, active, generation, owner, relayPeer); return;
              }
              if (["rudp_answer", "rudp_selected", "rudp_failed"].includes(value.type)) {
                if (rendezvous && rendezvous.socket === direct && !directReady &&
                    value.nonce === rendezvous.nonce && value.runtime_id === rendezvous.runtime) {
                  if (encoder.encode(data).length <= 4096 && rendezvousControl(value, rendezvous.nonce, rendezvous.runtime, true))
                    direct.send(JSON.stringify({ type: "rudp_signal", payload: value }));
                  else loseDirect(direct, remoteError("remote_protocol", "Invalid target rendezvous control"));
                }
                return;
              }
              if (lives.has(value.id)) { const live=lives.get(value.id); if (live.socket===active) live.text(value); } else receive(value);
            } catch (error) { disconnect(remoteError("remote_protocol", error.message)); }
          };
          active.onerror = () => { if (active === connection) disconnect(); };
          active.onclose = event => { if (active === connection) disconnect(event.code === 1008 ?
            remoteError("remote_revoked", uiText("ui.remoteTransport.deviceAccessWasRevokedReturnToThisDeviceOr", {}, "设备授权已撤销，请返回本机或选择其他设备")) : undefined); };
        } catch (error) { disconnect(error); }
      });
    },
  };
}

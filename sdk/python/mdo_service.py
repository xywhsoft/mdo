"""Synchronous mdo Service v1 client. Python 3.10+, standard library only."""
from __future__ import annotations

import hashlib
import hmac
from http.client import HTTPConnection, HTTPException, HTTPSConnection
import json
import re
import ssl
import time
from urllib.parse import quote, urlencode, urlsplit


class ServiceError(Exception):
    """The original request ID and retry safety survive a transport failure."""

    def __init__(self, status, code, request_id=None, retryable=False, may_have_executed=False):
        super().__init__(f"mdo {status} {code}")
        self.status = status
        self.code = code
        self.request_id = request_id
        self.retryable = retryable
        self.may_have_executed = may_have_executed


def _id(value):
    if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{32}", value):
        raise ValueError("Invalid resource ID")
    return value


def verify_webhook(secret: str, headers, body: bytes, *, tolerance=300, now=None):
    """Verify exact bytes and freshness. Deduplicate event IDs durably in the consumer."""
    fields = {}
    for name, value in headers.items():
        name = name.lower()
        if name.startswith("mdo-"):
            if name in fields:
                raise ValueError("Repeated webhook header")
            fields[name] = value
    stamp = fields.get("mdo-timestamp", "")
    event_id = _id(fields.get("mdo-event-id"))
    signature = fields.get("mdo-signature", "")
    if not re.fullmatch("[0-9a-f]{64}", secret) or not re.fullmatch("[0-9]{1,12}", stamp):
        raise ValueError("Invalid webhook key or timestamp")
    if len(body) > 4096 or abs((time.time() if now is None else now) - int(stamp)) > tolerance:
        raise ValueError("Invalid webhook size or age")
    message = f"{stamp}.{event_id}.".encode() + body
    expected = "v1=" + hmac.new(secret.encode(), message, hashlib.sha256).hexdigest()
    if not signature.isascii() or not hmac.compare_digest(signature, expected):
        raise ValueError("Invalid webhook signature")
    event = json.loads(body)
    if event.get("type") != "run.terminal" or event.get("run_id") != event_id:
        raise ValueError("Unexpected webhook event")
    return event


class Client:
    """Use stable business IDs as idempotency keys across process and network retries."""

    def __init__(self, key, base_url="http://127.0.0.1:5391/service/v1", *,
                 timeout=40, retries=2, ca_file=None):
        url = urlsplit(base_url)
        if (not url.hostname or url.username is not None or url.password is not None or
                url.query or url.fragment or url.path.rstrip("/") != "/service/v1" or
                not (url.scheme == "https" or (url.scheme == "http" and url.hostname in ("127.0.0.1", "::1")))):
            raise ValueError("Expected an HTTPS or loopback service v1 URL")
        if not re.fullmatch(r"mdo_[0-9a-f]{32}_[0-9a-f]{64}", key):
            raise ValueError("Invalid mdo service key")
        if not 0 <= retries <= 10 or timeout <= 0:
            raise ValueError("Invalid client limits")
        self._key = key
        self._ssl = ssl.create_default_context(cafile=ca_file) if url.scheme == "https" else None
        self._host = url.hostname
        self._port = url.port
        self._timeout = timeout
        self._retries = retries

    def _request(self, path, *, query=None, key=None, body=None, mime=None, stream=False, after=None):
        headers = {"Authorization": "Bearer " + self._key}
        if body is not None:
            if not isinstance(key, str) or not re.fullmatch(r"[!-~]{1,128}", key):
                raise ValueError("Supply a stable ASCII idempotency key")
            headers.update({"Idempotency-Key": key, "Content-Type": mime or "application/json"})
            if mime is None:
                body = json.dumps(body, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()
        if query:
            path += "?" + urlencode({k:v for k,v in query.items() if v is not None}, quote_via=quote)
        if after is not None:
            headers["Last-Event-ID"] = _id(after)
        if stream:
            headers["Accept"] = "text/event-stream"
        for attempt in range(self._retries + 1):
            delay = min(8, .25 * (2 ** attempt))
            connection = (HTTPSConnection(self._host, self._port, timeout=self._timeout, context=self._ssl)
                          if self._ssl else HTTPConnection(self._host, self._port, timeout=self._timeout))
            owned = True
            try:
                connection.request("GET" if body is None else "POST", "/service/v1" + path, body, headers)
                response = connection.getresponse()
                if stream and response.status == 200 and response.getheader("Content-Type", "").startswith("text/event-stream"):
                    owned = False
                    return connection, response
                raw = response.read(8 * 1024 * 1024 + 1)
                if len(raw) > 8 * 1024 * 1024:
                    raise ServiceError(response.status, "response_too_large", may_have_executed=body is not None)
                data = json.loads(raw)
                if 200 <= response.status < 300:
                    return data
                detail = data.get("error", {})
                failure = ServiceError(response.status, detail.get("code", "request_failed"), data.get("request_id"),
                                       detail.get("retryable", False), detail.get("may_have_executed", False))
                retry = response.getheader("Retry-After", "")
                if retry.isdecimal():
                    delay = max(delay, int(retry))
            except ssl.SSLError:
                raise
            except (HTTPException, OSError, json.JSONDecodeError, UnicodeError):
                failure = ServiceError(0, "transport_error", retryable=True, may_have_executed=body is not None)
            finally:
                if owned:
                    connection.close()
            if not failure.retryable or attempt == self._retries or delay > self._timeout:
                raise failure
            time.sleep(delay)

    def identity(self):
        return self._request("/me")

    def projects(self):
        return self._request("/projects")

    def models(self):
        return self._request("/models")

    def agents(self):
        return self._request("/agents")

    def create_session(self, *, key, **params):
        return self._request("/sessions", key=key, body=params)

    def sessions(self, **query):
        return self._request("/sessions", query=query)

    def session(self, session_id):
        return self._request("/sessions/" + _id(session_id))

    def messages(self, session_id, **query):
        return self._request("/sessions/" + _id(session_id) + "/messages", query=query)

    def submit(self, text, *, key, **params):
        return self._request("/runs", key=key, body=dict(params, input=text))

    def runs(self, **query):
        return self._request("/runs", query=query)

    def run(self, run_id):
        return self._request("/runs/" + _id(run_id))

    def cancel(self, run_id, *, key):
        return self._request("/runs/" + _id(run_id) + "/cancel", key=key, body={})

    def questions(self, run_id):
        return self._request("/runs/" + _id(run_id) + "/questions")

    def answer(self, run_id, question_id, answer, *, key):
        if not re.fullmatch("[1-9][0-9]{0,15}", str(question_id)):
            raise ValueError("Invalid question ID")
        return self._request(f"/runs/{_id(run_id)}/questions/{question_id}/answer",
                             key=key, body={"answer": answer})

    def upload(self, session_id, content: bytes, mime: str, *, key):
        if mime not in ("image/png", "image/jpeg", "image/webp") or not isinstance(content, bytes) or not content:
            raise ValueError("Expected image bytes and a supported media type")
        return self._request("/attachments", query={"session_id": _id(session_id)}, key=key, body=content, mime=mime)

    def artifact(self, artifact_id, offset=0):
        return self._request("/artifacts/" + _id(artifact_id), query={"offset": offset})

    def text(self, result):
        output = result["output"]
        if not output["truncated"]:
            return output["text"]
        parts = []
        offset = 0
        while True:
            page = self.artifact(output["artifact_id"], offset)
            if page["offset"] != offset or page["bytes"] != output["bytes"]:
                raise ServiceError(0, "artifact_changed")
            parts.append(page["text"])
            offset += len(parts[-1].encode())
            if offset == page["bytes"]:
                return "".join(parts)
            if not parts[-1] or page.get("next_offset") != offset:
                raise ServiceError(0, "incomplete_artifact")

    def events(self, run_id, *, after=None):
        """Yield observed status events. Persist item['id'] before reconnecting."""
        conn, response = self._request("/runs/" + _id(run_id) + "/events", stream=True, after=after)
        try:
            while True:
                line = response.readline(8193)
                if not line:
                    raise ServiceError(0, "stream_closed", retryable=True)
                if len(line) > 8192:
                    raise ServiceError(0, "invalid_event")
                if line.startswith(b"data:"):
                    item = json.loads(line[5:])
                    if item.get("run_id") != run_id:
                        raise ServiceError(0, "invalid_event")
                    yield item
                    if item["terminal"]:
                        return
        finally:
            response.close()
            conn.close()

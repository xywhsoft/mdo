"""Exercise the standalone listener, not a second path on the UI server."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client as http_client
import json
from pathlib import Path
import socket

from service_fixture import isolated, until
from test_api_runtime import free_port
from test_service_access_runtime import ADMIN, change, provision


def http(port, key=None, path="/service/v1/me", expected=200, *, headers=None,
         method="GET", body=None, idem=None, timeout=8):
    fields = {"Authorization": "Bearer " + key} if key else {}
    if body is not None:
        fields["Content-Type"] = "application/json"
        body = json.dumps(body, ensure_ascii=False).encode()
    if idem is not None:
        fields["Idempotency-Key"] = idem
    connection = http_client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        connection.request(method, path, body=body, headers={**fields, **(headers or {})})
        response = connection.getresponse()
        data = json.loads(response.read())
        assert response.status == expected, (path, response.status, data.get("error", {}).get("code"))
        assert data["request_id"] == response.getheader("X-Request-Id")
        assert not response.getheader("X-Mdo-Write-Token")
        assert not response.getheader("Access-Control-Allow-Origin")
        return data
    finally:
        connection.close()


def closed(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=.2):
            return False
    except OSError:
        return True


def check(host):
    with isolated(host) as f:
        app, kid, key = provision(f)
        port = free_port()
        assert not f.ui("GET", ADMIN)["listening"]
        state = change(f, "configure", enabled=True, port=port)
        assert state["listening"] and state["port"] == port
        info = http(port, key)
        assert info["app_id"] == app["id"] and info["key_id"] == kid
        assert set(info["scopes"]) == set(app["scopes"])
        assert "secret" not in info and "digest" not in info
        for table, field in [('projects', 'project_id'), ('agents', 'agent_id'), ('models', 'model_id')]:
            catalog = http(port, key, '/service/v1/' + table)
            assert catalog['items'] == [{'id': app[field]}]
            http(port, key, '/service/v1/' + table + '?all=true', 422)
        http(port, expected=401)
        http(port, key[:-1] + ("f" if key[-1] != "f" else "e"), expected=401)
        http(port, key, "/service/v1/me?key=forbidden", 400)
        http(port, key, expected=403, headers={"Origin": "https://example.invalid"})
        http(port, key, expected=422, method="POST", body={})
        for path in ("/", "/api/v1/connector/service", "/api/v1/application/call",
                     "/service/v1/approvals", "/service/v1/settings"):
            http(port, key, path, 404)
        with ThreadPoolExecutor(max_workers=10) as pool:
            requests = list(pool.map(lambda _: http(port, key)["request_id"], range(50)))
        assert len(set(requests)) == len(requests)
        with socket.socket() as busy:
            busy.bind(("127.0.0.1", 0))
            busy.listen()
            other = busy.getsockname()[1]
            assert change(f, "configure", 409, enabled=True, port=other)["code"] == "listen_failed"
            assert f.ui("GET", ADMIN)["port"] == port
            http(port, key)
        change(f, "configure", enabled=True, port=other)
        until(lambda: closed(port))
        port = other
        http(port, key)
        restricted = change(f, "issue_key", app_id=app["id"], name="readonly", scopes=["read"])
        assert http(port, restricted["secret"])["scopes"] == ["read"]
        rotated = change(f, "rotate_key", key_id=kid)
        http(port, key, expected=401)
        key = rotated["secret"]
        http(port, key)
        change(f, "update_app", app_id=app["id"], enabled=False)
        http(port, key, expected=401)
        change(f, "update_app", app_id=app["id"], enabled=True)
        f.stop()
        f.start()
        assert f.ui("GET", ADMIN)["listening"]
        http(port, key)
        change(f, "revoke_key", key_id=rotated["keys"][-1]["id"])
        http(port, key, expected=401)
        with socket.create_connection(("127.0.0.1", port)) as slow:
            slow.sendall(b"GET /service/v1/me HTTP/1.1\r\n")
            assert not change(f, "configure", enabled=False, port=port)["listening"]
            until(lambda: closed(port))
        assert f.session()
        f.stop()
        f.start()
        assert not f.ui("GET", ADMIN)["enabled"] and closed(port)
        print("Dedicated loopback HTTP, 50 concurrent reads, rotation, rebinding, shutdown and restart PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

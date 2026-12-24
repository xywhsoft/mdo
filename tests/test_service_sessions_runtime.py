"""External bindings, scoped visibility and replay across process lifetime."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.parse import quote

from service_fixture import isolated, free_port, request
from test_service_listener_runtime import http
from test_service_access_runtime import change, provision

SESSIONS = '/service/v1/sessions'


def check(host):
    with isolated(host) as f:
        port = free_port()
        app, kid, a = provision(f, "First")
        _, _, b = provision(f, "Second")
        readonly = change(f, "issue_key", app_id=app["id"], name="reader", scopes=["read"])["secret"]
        change(f, "configure", enabled=True, port=port)
        doc = dict(external_id="case / 工单 #1", title="Support")
        def create(key=a, body=doc, idem="one", expected=200):
            return http(port, key, SESSIONS, expected, method="POST", body=body, idem=idem)

        create(readonly, expected=403)
        create(body={"workspace_root": "."}, expected=422)
        create(body={"project_id": "elsewhere"}, expected=404)
        first = create(expected=201)
        sid = first["session_id"]
        assert first["title"] == "Support"
        assert first["agent_id"] == "mdo.default" and first["execute"] is False
        assert set(first) == {"request_id","session_id","project_id","agent_id","execute","external_id","title","status","revision","history_revision"}
        assert create(body=dict(reversed(list(doc.items()))))["session_id"] == sid
        assert create(body={**doc, "title": "Other"}, expected=409)["error"]["code"] == "idempotency_conflict"
        with ThreadPoolExecutor(max_workers=10) as pool:
            assert set(pool.map(lambda i: create(idem="other" + str(i))["session_id"], range(24))) == {sid}
        item = SESSIONS + '/' + sid
        assert http(port, readonly, item)["title"] == "Support"
        assert http(port, a, SESSIONS + '?external_id=' + quote(doc['external_id']))['items'][0]['session_id'] == sid
        assert not http(port, b, SESSIONS)['items']
        http(port, b, item, 404)
        assert create(b, expected=201)["session_id"] != sid
        local = f.session()
        http(port, a, SESSIONS + "/" + local, 404)
        assert create(body={}, idem="two", expected=201)["session_id"] != sid
        page = http(port, a, SESSIONS + "?limit=1")
        more = http(port, a, SESSIONS + "?cursor=" + page["next_cursor"])
        assert len(more["items"]) == 1 and more["items"][0]["session_id"] == sid
        http(port, a, SESSIONS + "?limit=2&limit=1", 422)
        a = change(f,"rotate_key",key_id=kid)["secret"]
        f.stop()
        f.start()
        assert create(a)["session_id"] == sid
        path = '/api/v1/projects/default/sessions/' + sid
        _, headers, _ = request(f.port, "GET", path)
        for method, url in [('DELETE', path), ('POST', path + '/restore')]:
            result, headers, _ = request(f.port, method, url, headers={'If-Match':headers['etag']})
            assert result == 200, result
            http(port, a, item, 404)
            create(a, expected=404)
            create(a, idem="lost", expected=404)
        assert len(http(port, a, SESSIONS)["items"]) == 1
        assert not f.model.calls
        print("Independent bindings, native creation, restart replay, trash and restore PASS")


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--host', type=Path, required=True)
    check(parser.parse_args().host)

"""Local and remote turns in an external conversation have the same ceiling."""
import argparse
import json
from pathlib import Path

from service_fixture import isolated, free_port, request, until
from test_service_access_runtime import provision, change
from test_service_listener_runtime import http
from test_service_questions_runtime import AskingModel


def check(host):
    with isolated(host, handler=AskingModel) as f:
        port = free_port()
        _, _, key = provision(f)
        change(f, "configure", enabled=True, port=port)
        marker = "PRIVATE-INSTRUCTION-FOR-LOCAL-TURNS"
        settings = "/api/v1/settings/settings"
        _, headers, _ = request(f.port, "GET", "/api/v1/settings")
        status, _, _ = request(f.port, "PATCH", settings, headers={
            "Content-Type":"application/json","If-Match":headers["etag"]},
            body=json.dumps({"schema_version":1,"patch":{"agent":{"user_instructions":marker}}}).encode())
        assert status == 200, status
        session = http(port, key, "/service/v1/sessions", 201, method="POST", body={}, idem="new")["session_id"]
        for i, sid in enumerate([session, session, f.session()]):
            path = "/projects/default/sessions/" + sid
            run = f.ui("POST", path + "/runs", {"prompt": f"ask once {i}"}, 202)["id"]
            question = until(lambda: f.ui("GET", path + "/asks")["items"])[0]
            f.ui("PUT", path + "/asks/" + str(question["id"]), {"answer": "A"})
            assert f.finished(run)["state"] == "succeeded"
            for msg in f.model.calls[-2:]:
                tools = [x["function"]["name"] for x in msg.get("tools", [])]
                if sid == session:
                    assert tools == ["ask"], tools
                    assert marker not in json.dumps(msg)
                    assert str(f.home) not in str(msg["messages"])
                else:
                    assert "read" in tools and marker in json.dumps(msg)
            if not i:
                f.stop()
                f.start()
        assert len(f.model.calls) == 6
        print("Only ask on both service turns, local tools and instructions preserved PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

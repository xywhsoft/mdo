"""Optional contract gate. Only tests require openapi-spec-validator/jsonschema."""
import argparse
import importlib
import json
from pathlib import Path
import re
from urllib.parse import urlsplit

import test_service_listener_runtime as listener


def check(host):
    from openapi_spec_validator import validate
    from jsonschema import Draft202012Validator
    spec=json.loads((Path(__file__).resolve().parents[1]/"docs/service/openapi.json").read_text(encoding="utf-8"))
    validate(spec)
    operations={}
    for path, methods in spec["paths"].items():
        pattern=re.compile("/service/v1"+re.sub(r"{\w+}",r"[^/]+",path))
        for method, op in methods.items():
            operations[op["operationId"]]=(method.upper(),pattern,op)
    assert not any("connector" in path or "application/call" in path for path in spec["paths"])
    seen=set()
    schemas={}
    original=listener.http

    def verify(schema, data):
        name=schema["$ref"].split("/")[-1]
        if name not in schemas:
            schemas[name]=Draft202012Validator({**schema,"components":spec["components"]})
        schemas[name].validate(data)

    def instrument(port,key=None,path="/service/v1/me",expected=200,**kwargs):
        result=original(port,key,path,expected,**kwargs)
        if expected>=400:
            verify({"$ref":"#/components/schemas/Failure"},result)
            return result
        matches=[op for method,pattern,op in operations.values()
                 if method==kwargs.get("method","GET") and pattern.fullmatch(urlsplit(path).path)]
        assert len(matches)==1,path
        op=matches[0]
        if "requestBody" in op:
            assert kwargs.get("idem")
            verify(op["requestBody"]["content"]["application/json"]["schema"],kwargs.get("body") or {})
        verify(op["responses"][str(expected)]["content"]["application/json"]["schema"],result)
        seen.add(op["operationId"])
        return result

    listener.http=instrument
    try:
        for suite in ("listener","sessions","runs","agents","collaboration","artifacts","structured"):
            module=importlib.import_module(f"test_service_{suite}_runtime")
            module.check(host)
        events=importlib.import_module("test_service_events_runtime")
        op=operations["runEvents"][2]
        schema=op["responses"]["200"]["content"]["text/event-stream"]["x-event-data"]
        events.check(host,lambda data:verify(schema,data))
        seen.add("runEvents")
        uploads=importlib.import_module("test_service_upload_runtime")
        op=operations["upload"][2]
        schema=op["responses"]["201"]["content"]["application/json"]["schema"]
        uploads.check(host,lambda data:verify(schema,data))
        seen.add("upload")
    finally:
        listener.http=original
    assert seen==operations.keys(),operations.keys()-seen
    print("Validated live HTTP operations",len(seen))


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

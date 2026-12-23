"""Validate full output against the requested object format before previewing."""
import argparse
import json
from pathlib import Path
from test_service_artifacts_runtime import LongReply
from test_service_runs_runtime import change, free_port, isolated, provision, submit, task


def check(host):
    with isolated(host,handler=LongReply) as f:
        _,_,key=provision(f,scopes=["read","submit","files"])
        port=free_port()
        change(f,"configure",enabled=True,port=port)
        submit(port,key,"bad",dict(input="a",response_format="anything"),422)
        body=dict(input="generate",response_format="json_object",wait_ms=10000)
        obj={"greeting":"你好","items":[1,True,None],"note":"s"*18000}
        f.model.text=json.dumps(obj,ensure_ascii=False)
        done=submit(port,key,"valid",body,200)
        assert done["output"]["json"]==obj and done["output"]["truncated"]
        assert "single valid JSON object" in json.dumps(f.model.calls[-1])
        submit(port,key,"valid",dict(body,response_format="text"),409)
        for i,value in enumerate(['[1,2]','{"a":0,"a":1}','text','{"a":"'+('t'*33000)+'"}']):
            f.model.text=value
            result=submit(port,key,"invalid"+str(i),body,200)
            assert result["status"]=="failed" and result["terminal"]
            assert result["reason"]==("structured_output_too_large" if i==3 else "invalid_structured_output")
            assert result["usage"]["model_calls"]==1 and "json" not in result["output"]
            assert result["output"]["text"]==value[:16384]
        f.stop()
        f.start()
        assert task(port,key,done["run_id"])["output"]["json"]==obj
        assert len(f.model.calls)==5
        print("object format, full preview-independent validation, retained failures and restart PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

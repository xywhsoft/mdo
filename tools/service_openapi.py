"""Public allowlist only. Run with --check to verify the tracked OpenAPI."""
import argparse
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
TARGET = ROOT / "docs/service/openapi.json"
STR = {"type": "string"}
UINT = {"type": "integer", "minimum": 0}
BOOL = {"type": "boolean"}
ID = dict(STR, pattern="^[0-9a-f]{32}$")
TIME = dict(UINT, description="UTC microseconds since the Unix epoch")
SCHEMAS = {}
PATHS = {}


def ref(name):
    return {"$ref": "#/components/schemas/" + name}


def array(item):
    return {"type": "array", "items": item}


def model(name, required="", *, closed=False, **properties):
    schema = {"type":"object", "properties":properties}
    if closed:
        schema["additionalProperties"] = False
    if required:
        schema["required"] = required.split()
    SCHEMAS[name] = schema
    return ref(name)


def reply(name, required, **fields):
    return model(name,"request_id " + required,request_id=ID,**fields)


def page(name, item, **fields):
    return reply(name,"items",items=array(item),next_cursor=STR,**fields)


def media(name):
    return {"application/json":{"schema":ref(name)}}


def route(operation, path, response, scope="", *, body=None, query=None, codes=(200,), description=""):
    params = []
    for name in re.findall(r"{(\w+)}",path):
        params.append({"in":"path","name":name,"required":True,
                       "schema":dict(UINT,minimum=1) if name=="question_id" else ID})
    for name, schema in (query or {}).items():
        params.append({"in":"query","name":name,"schema":schema})
    result = {"operationId":operation,"parameters":params,"x-required-scopes":scope.split(),
              "responses":{str(c):{"description":{200:"Success",201:"Created",202:"Accepted"}[c],
                                   "content":media(response)} for c in codes}}
    if description:
        result["description"] = description
    result["responses"]["default"] = {"description":"Request failed", "content":media("Failure")}
    if body:
        params.append({"in":"header","name":"Idempotency-Key","required":True,
                       "schema":dict(STR,pattern="^[!-~]{1,128}$")})
        result["requestBody"]={"required":body!="Empty","content":media(body)}
    PATHS.setdefault(path,{})["post" if body else "get"]=result


reply("Failure","error",error=model("Problem","code message retryable may_have_executed",
      code=STR,message=STR,retryable=BOOL,may_have_executed=BOOL))
reply("Identity","app_id key_id version scopes project_id agent_id model_id max_active max_pending",
      app_id=ID,key_id=ID,version=STR,scopes=array(STR),project_id=STR,agent_id=STR,model_id=STR,
      max_active=UINT,max_pending=UINT,requests_per_minute=UINT)
page("Catalog",model("Resource","id",id=STR))
agent_id=dict(STR,minLength=1,maxLength=128,description="Authorized main Agent. Defaults to the application Agent on creation and the bound Agent on continuation.")
model("NewSession",closed=True,agent_id=agent_id,title=dict(STR,maxLength=256),project_id=STR,external_id=dict(STR,maxLength=256))
session = dict(agent_id=STR,execute=BOOL,mode=dict(STR,enum=["read","continue","control"]),session_id=ID,project_id=STR,revision=UINT,status=STR,title=STR,external_id=STR)
session_fields = "session_id project_id revision status title"
page("Sessions",model("Session",session_fields,**session))
history=dict(STR,pattern="^[a-f0-9]{64}$")
reply("SessionReply",session_fields+" history_revision",history_revision=history,active_run_id=ID,**session)
page("Messages",model("Message","message_id role source text created_at truncated",message_id=STR,
     role=dict(STR,enum=["user","assistant"]),source=dict(STR,enum=["local","assistant","application"]),
     text=STR,created_at=TIME,truncated=BOOL,run_id=ID),before=STR,after=STR,incomplete=BOOL)
model("NewRun","input",closed=True,agent_id=agent_id,session_id=ID,project_id=STR,external_id=STR,input=dict(STR,minLength=1),
      attachments=dict(array(ID),minItems=1,maxItems=4,uniqueItems=True),
      response_format=dict(STR,enum=["text","json_object"]),
      expected_revision=history,if_busy=dict(STR,enum=["queue","reject"]),wait_ms=dict(UINT,maximum=30000),client_request_id=STR)
SCHEMAS["NewRun"]["dependentRequired"]={"attachments":["session_id"],"expected_revision":["session_id"]}
SCHEMAS["NewRun"]["not"]={"required":["session_id"],"anyOf":[{"required":["project_id"]},{"required":["external_id"]}]}
run = dict(agent_id=STR,execute=BOOL,run_id=ID,session_id=ID,app_id=ID,model_id=STR,client_request_id=STR,status=STR,
           terminal=BOOL,reason=STR,created_at=TIME,ended_at=TIME,
           resumes=UINT,usage=model("Usage","input_tokens output_tokens model_calls tool_calls",input_tokens=UINT,
                       output_tokens=UINT,model_calls=UINT,tool_calls=UINT))
run_fields = "run_id session_id status terminal"
page("Runs",model("RunSummary",run_fields,**run))
reply("Run",run_fields,**run,output=model("Output","bytes text truncated",bytes=UINT,
      text=STR,truncated=BOOL,artifact_id=ID,href=STR,json={"type":"object"}))
model("Empty",closed=True)
page("Questions",model("Question","id question options created_at expires_at",
     id=UINT,question=STR,options=array(STR),created_at=TIME,expires_at=TIME))
model("Answer","answer",closed=True,answer=dict(STR,minLength=1,maxLength=1024))
reply("Answered","id answered",id=UINT,answered=BOOL)
reply("TextArtifact","artifact_id bytes text offset",artifact_id=ID,bytes=UINT,text=STR,offset=UINT,next_offset=UINT)
paging = dict(cursor=STR,limit=dict(UINT,minimum=1,maximum=50))
route("identity","/me","Identity")
for name in ("projects","agents","models"):
    route("list"+name.title(),"/"+name,"Catalog")
route("createSession","/sessions","SessionReply","submit",body="NewSession",codes=(200,201))
route("listSessions","/sessions","Sessions","read",query=dict(**paging,project_id=STR,external_id=STR))
route("getSession","/sessions/{session_id}","SessionReply","read")
route("messages","/sessions/{session_id}/messages","Messages","read",
      query=dict(cursor=STR,limit=dict(UINT,minimum=1,maximum=4)),
      description="Chronological whole turns. Pass before or after as cursor. Merge by message_id. Restart on 409.")
route("submit","/runs","Run","submit",body="NewRun",codes=(200,202),
      description="Send session_id or optional project_id and external_id. Select agent_id on creation. Agent changes require a new session. Native tools require explicit execute grants on both application and key. Reuse the key and body on network errors. "
                  "Changing only wait_ms is allowed. Waiting is best effort and requires read.")
route("listRuns","/runs","Runs","read",
      query=dict(**paging,session_id=ID,status=STR,since=TIME,before=TIME,client_request_id=STR))
reply("Image","attachment_id session_id bytes mime_type",attachment_id=ID,session_id=ID,bytes=UINT,mime_type=STR)
route("upload","/attachments","Image","files",body="Empty",codes=(200,201),
      description="Upload one image as raw bytes to the named active session, at most 8 MiB.")
upload=PATHS["/attachments"]["post"]
upload["parameters"].append({"in":"query","name":"session_id","required":True,"schema":ID})
upload["requestBody"]={"required":True,"content":{mime:{"schema":{"type":"string","format":"binary"}}
                       for mime in ("image/png","image/jpeg","image/webp")}}
route("getRun","/runs/{run_id}","Run","read")
model("StatusEvent","id run_id observed_at status terminal",closed=True,
      id=ID,run_id=ID,observed_at=TIME,status=STR,terminal=BOOL)
route("runEvents","/runs/{run_id}/events","StatusEvent","read",
      description="Observed run.status changes. Reconnect with Last-Event-ID. On 410 reload run and messages.")
events=PATHS["/runs/{run_id}/events"]["get"]
events["parameters"].append({"in":"header","name":"Last-Event-ID","schema":ID})
events["responses"]["200"]["content"]={"text/event-stream":{"schema":STR,"x-event-data":ref("StatusEvent")}}
route("cancel","/runs/{run_id}/cancel","Run","cancel",body="Empty")
route("questions","/runs/{run_id}/questions","Questions","read")
route("answer","/runs/{run_id}/questions/{question_id}/answer","Answered","answer",body="Answer",
      description="Business question only. The UTF-8 answer must fit 1024 bytes.")
route("artifact","/artifacts/{artifact_id}","TextArtifact","read files",query=dict(offset=UINT),
      description="Read UTF-8 text from zero or the last next_offset. No local path is accepted.")

SPEC={"openapi":"3.1.0","info":{"title":"mdo Service API","version":"1.0.0-preview"},
      "servers":[{"url":"http://127.0.0.1:5391/service/v1"}],
      "security":[{"serviceKey":[]}],"paths":PATHS,
      "components":{"securitySchemes":{"serviceKey":{"type":"http","scheme":"bearer"}},"schemas":SCHEMAS}}


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--check",action="store_true")
    args=parser.parse_args()
    source=json.dumps(SPEC,indent=2,ensure_ascii=False)+"\n"
    if args.check:
        if TARGET.read_text(encoding="utf-8")!=source:
            raise SystemExit("Refresh docs/service/openapi.json with tools/service_openapi.py")
    else:
        TARGET.write_text(source,encoding="utf-8",newline="\n")
    print(sum(map(len,PATHS.values())),"operations")

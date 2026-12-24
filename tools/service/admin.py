"""Manage one running mdo-server via its private IPv4 loopback UI port."""
import argparse
from http.client import HTTPConnection, HTTPException
import json
import sys

CONTROL="/api/v1/connector/service"
SCOPES=("read","submit","answer","cancel","files","execute")


def request(port, path, body=None, token=None):
    connection=HTTPConnection("127.0.0.1",port,timeout=15)
    try:
        headers={"Accept":"application/json"}
        if body is not None:
            if not token:
                raise RuntimeError("Local write token unavailable")
            headers.update({"X-Mdo-Write-Token":token,"Content-Type":"application/json"})
        connection.request("POST" if body is not None else "GET",path,
                           body=json.dumps(body).encode() if body is not None else None,headers=headers)
        response=connection.getresponse()
        data=json.loads(response.read(2*1024*1024+1))
        if response.status!=200:
            raise RuntimeError(str(response.status)+" "+data.get("error",{}).get("code","request_failed"))
        return data["data"],response.getheader("X-Mdo-Write-Token")
    finally:
        connection.close()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ui-port",type=int,default=5390,help="local mdo UI port")
    commands=parser.add_subparsers(dest="action",required=True)
    commands.add_parser("status")
    commands.add_parser("enable").add_argument("--port",type=int)
    commands.add_parser("disable")
    create=commands.add_parser("create")
    create.add_argument("name")
    create.add_argument("--model",required=True)
    create.add_argument("--project",default="default")
    create.add_argument("--agent",default="mdo.default",help="default main Agent ID")
    create.add_argument("--allow-agent",action="append",default=[],help="additional main Agent ID (repeatable)")
    create.add_argument("--scopes",choices=SCOPES,nargs="+",default=["read","submit"])
    create.add_argument("--no-git-baseline",action="store_true",help="skip session Git snapshots (without execute only)")
    for name in ("issue","rotate","revoke","pending","audit"):
        action=commands.add_parser(name)
        action.add_argument("id",help="key ID" if name in ("rotate","revoke") else "application ID")
        if name=="issue":
            action.add_argument("name")
            action.add_argument("--scopes",nargs="+",choices=SCOPES)
            action.add_argument("--expires-at",type=int,default=0)
    args=parser.parse_args()
    if args.action=="create" and args.no_git_baseline and "execute" in args.scopes:
        parser.error("--no-git-baseline requires a conversation-only application")
    port=args.ui_port
    state,token=request(port,CONTROL)
    cmd=args.action
    if cmd=="status":
        return state
    if not token:
        _,token=request(port,"/api/v1/bootstrap")
    fields={"revision":state["revision"]}
    if cmd in ("enable","disable"):
        fields.update(action="configure",enabled=cmd=="enable",port=getattr(args,"port",None) or state["port"])
    elif cmd=="create":
        fields.update(action="create_app",name=args.name,model_id=args.model,project_id=args.project,
                      agent_id=args.agent,agent_ids=[args.agent,*args.allow_agent],scopes=args.scopes)
        if args.no_git_baseline:
            fields["capture_git_baseline"]=False
    elif cmd=="issue":
        fields.update(action="issue_key",app_id=args.id,name=args.name,expires_at=args.expires_at)
        if args.scopes:
            fields["scopes"]=args.scopes
    elif cmd in ("rotate","revoke"):
        fields.update(action=cmd+"_key",key_id=args.id)
    else:
        fields.update(action=cmd,app_id=args.id)
    result,_=request(port,CONTROL,fields,token)
    if cmd in ("issue","rotate"):
        return {"key_id":result["keys"][-1]["id"],"secret":result["secret"]}
    if cmd=="create":
        return result["applications"][-1]
    return result


if __name__=="__main__":
    try:
        print(json.dumps(main(),ensure_ascii=True))
    except (OSError,HTTPException,KeyError,RuntimeError,ValueError) as e:
        sys.exit(str(e) if isinstance(e,RuntimeError) else "Local management request failed")

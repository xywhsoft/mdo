"""Per-app audit is bounded and private. Failures never turn accepted work into retries."""
import argparse
from pathlib import Path

from test_service_runs_runtime import change, finished, free_port, http, isolated, provision, submit, task


def check(host):
    with isolated(host) as f:
        port=free_port()
        app, kid, key=provision(f)
        other, _, outsider=provision(f,"other")
        view=change(f,"issue_key",app_id=app["id"],name="view",scopes=["read"])["secret"]
        change(f,"configure",enabled=True,port=port)
        def recent(**filters):
            return change(f,"audit",app_id=app["id"],**filters)
        http(port,key[:-1]+("0" if key[-1]!="0" else "1"),expected=401)
        submit(port,view,"private-id",dict(input="private-body"),403)
        run=submit(port,key,"private-id",dict(input="private-body",external_id="private-label"))["run_id"]
        assert finished(port,key,run)["status"]=="succeeded"
        task(port,outsider,run,404)
        info=recent()
        assert info["unauthorized"]==1 and not info["write_failures"], info
        assert [r["status"] for r in recent(errors_only=True)["items"]]==[403], info
        rows=recent(run_id=run)["items"]
        assert {r["action"] for r in rows} >= {"run","submit","terminal"}, rows
        assert any(r.get("usage",{}).get("tool_calls")==0 for r in rows)
        assert not change(f,"audit",app_id=other["id"],run_id=run)["items"]
        path=f.home/"service/apps"/app["id"]/"activity.ndjson"
        raw=path.read_text()
        assert kid in raw and all(x not in raw for x in (key,view,outsider,"Done.","private-"))
        f.stop()
        f.start()
        assert recent(run_id=run)["items"]==rows
        path.write_bytes(b"x"*(512*1024))
        http(port,key)
        assert len(recent()["items"])==1 and path.stat().st_size<2048
        path.unlink()
        path.mkdir()
        assert submit(port,key,"new",dict(input="hello",wait_ms=5000),200)["status"]=="succeeded"
        path.rmdir()
        assert recent()["write_failures"]>=2
        print("audit isolation, filters, restart, rotation, redaction and unavailable storage PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

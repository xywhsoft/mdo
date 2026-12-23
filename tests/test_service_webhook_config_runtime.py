"""Only local operators may configure trusted delivery destinations."""
import argparse
from pathlib import Path
from service_fixture import isolated
from test_service_access_runtime import ADMIN,change,provision


def check(host):
    with isolated(host) as f:
        app,_,_=provision(f)
        def target(url,expected=200,**extra):
            return change(f,"webhook",expected,app_id=app["id"],url=url,confirm=True,**extra)
        for url in ["http://example.com/path","http://127.0.0.1:4567/","https://127.0.0.1/",
                    "https://192.168.0.1/","https://[::1]/","https://169.254.169.254/",
                    "https://public.example/path?x=1","https://user@public.example/",
                    "https://public.example/a\r\nInvalid","https://100.64.0.1/path"]:
            target(url,422)
        target("http://127.0.0.1:80/receive",422,allow_loopback=True)
        target("https://hooks.example.org/path",422,environment=True)
        a=target("https://hooks.example.org/path")
        assert len(a["secret"])==64 and "webhook_ref" not in a["applications"][0]
        b=target("http://127.0.0.1:7654/hooks",allow_loopback=True)
        assert b["secret"]!=a["secret"]
        assert b["applications"][0]["webhook_id"]!=a["applications"][0]["webhook_id"]
        path=f.home/"service/private/access.json"
        for secret in [a["secret"],b["secret"]]:
            assert secret not in path.read_text()
        f.stop()
        f.start()
        view=f.ui("GET",ADMIN)
        assert view["applications"]==b["applications"] and "secret" not in view
        assert "webhook_url" not in target("")["applications"][0]
        print("destination validation, explicit loopback, one-time signing keys, restart and removal PASS")


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("--host",type=Path,required=True)
    check(parser.parse_args().host)

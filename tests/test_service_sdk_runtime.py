"""Inject an acknowledgement loss after a real start in the disposable site."""
import argparse
from pathlib import Path

from service_fixture import isolated, until


def instrument(f):
    source = f.base / "src/api/runs.c"
    text = source.read_text(encoding="utf-8")
    start = "    if (!MdoStartAcceptedTurn(&Turn, &Info, Failure)) return false;"
    assert text.count(start) == 1
    text = text.replace(start, start + '''
    if (!strncmp(Turn.Prompt, "lost-", 5))
        return MdoOperationFail(Failure, 503u, "run_start_uncertain", "fixture lost the reply");
''')
    # A direct start must never try the route, including after a 503. The
    # legacy custom-header path exercises the captured response separately.
    marker = "bool MdoApiRunStartRoute(MdoApiContext* Context)\n{"
    assert text.count(marker) == 1
    source.write_text(text.replace(marker, marker + '''
    if (Context->ApplicationContext && Context->ApplicationBody &&
        !strcmp(SdkField(Context->ApplicationBody, "prompt"), "lost-direct"))
        return MdoApiReplyError(Context, 500, "wrong_path", "unexpected route dispatch", NULL);
'''), encoding="utf-8")


def check(host):
    with isolated(host, prepare=instrument) as f:
        for method, text, extra in (
            ("run.start", "lost-direct", {}),
            ("product.projects.by_project.sessions.by_session.runs.post", "lost-direct", {}),
            ("run.start", "lost-captured", {"headers": {"X-Test": "probe"}}),
        ):
            session = f.session()
            params = {"path": {"project": "default", "session": session},
                      "body": {"prompt": text}, **extra}
            error = f.sdk(method, params, 503)
            assert error["code"] == "run_start_uncertain", error
            details = error["details"]
            assert details["may_have_completed"] and not details["retryable"], details
            assert details["result"]["data"]["error"]["code"] == error["code"]
            def completed():
                runs = f.ui("GET", "/runs")["items"]
                selected = [row for row in runs if row["session_id"] == session]
                return len(selected) == 1 and selected[0]["terminal"]
            until(completed)
        assert len(f.model.calls) == 3
        print("SDK alias, canonical and captured starts preserve uncertainty with no replay PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    check(parser.parse_args().host)

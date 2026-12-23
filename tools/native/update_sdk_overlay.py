"""Regenerate the reviewed SDK overlay from the existing SDK source cache."""
from __future__ import annotations
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_mdo


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("--base-repository", type=Path, default=ROOT.parent / "xserver")
    args = parser.parse_args()
    sdk = args.sdk.resolve()
    lock = json.loads((ROOT / "deps.lock").read_text(encoding="utf-8"))
    base = lock["xserver"]["commit"]
    subprocess.run(["git", "cat-file", "-e", base + "^{commit}"], cwd=args.base_repository, check=True)
    patch = ROOT / lock["sdk_overlay"]["path"]
    names = set(re.findall(r"^\+\+\+ b/(.+)$", patch.read_text(encoding="utf-8"), re.M))
    names.update("lib/xwork/" + name for name in (
        "xwork.h", "src/xwork_internal.h", "src/xwork_runtime.c",
        "src/xwork_core.c", "src/xwork_agent.c", "src/xwork_subagent.c",
        "xwork-xrt-roots.h", "src/xwork_process_output.inc.c",
        "src/xwork_process_tools.inc.c", "src/xwork_task.c",
        "src/xwork_schedule.c", "src/xwork_read.inc.c", "src/xwork_process_grep.inc.c"))
    for library in ('xllm', 'xllm-session', 'xwork'):
        names.update('lib/'+library+'/' + item.relative_to(sdk/'lib'/library).as_posix()
                     for item in build_mdo.production_files(sdk/'lib'/library))
        names.add('lib/'+library+'/UPSTREAM.txt')
    for relative, declaration in (
        ('src/script/import_xwork.inc', 'XS_XWORK_SYMBOL(xworkAgentWaitRecovery)'),
        ('src/script/import_xllm_session.inc', 'XS_XLLM_SESSION_SYMBOL(xllmCompactionNormalizeSummary)'),
    ):
        target=sdk/relative
        content=target.read_text(encoding='utf-8')
        if declaration not in content:
            target.write_text(content.rstrip()+'\n'+declaration+'\n',encoding='utf-8',newline='\n')
        names.add(relative)
    native = ROOT / 'tools/native'
    for source, target in (
        ('xs_system_proxy.h', 'src/platform/system_proxy.h'),
        ('xs_portable_system.h', 'src/platform/portable_system.h'),
        ('xs_system_proxy_jni.c', 'android/native/system_proxy_jni.c'),
        ('SystemProxy.java', 'android/src/org/xserver/android/SystemProxy.java'),
    ):
        (sdk / target).write_bytes((native / source).read_bytes())
        names.add(target)
    names.update(('src/platform/credentials.h', 'android/native/host_jni.c', 'src/script/import_xhttp_product.inc',
                  'tools/extensions.json', 'lib/xllm/src/xllm_transport.c', 'lib/xllm/src/dialect_responses.c'))
    roots = (sdk / 'lib/xwork/xwork-xrt-roots.h').read_text(encoding='utf-8')
    registry = json.loads((sdk / 'tools/extensions.json').read_text(encoding='utf-8'))['xwork']
    if ('#define XHTTP_MODULE_HTTP_CLIENT_PROXY' not in roots or
            'XHTTP_FEATURE_HTTP_CLIENT_PROXY' not in registry['feature_macro'] or
            not any(item['path'] == 'lib/xhttp/src/http/http_client_proxy.c' for item in registry['sources'])):
        raise ValueError('SDK must compile the selected HTTP proxy feature and source')
    proxy_api = (native / 'xs_system_proxy_api.h').read_text(encoding='utf-8')
    if proxy_api not in (sdk / 'src/sdk/xsbase.h').read_text(encoding='utf-8'):
        raise ValueError('SDK system proxy declarations differ from the maintained native header')
    if (native / 'xs_portable_system_api.h').read_text(encoding='utf-8') not in (sdk / 'src/sdk/xsbase.h').read_text(encoding='utf-8'):
        raise ValueError('SDK portable system declarations differ from the maintained native header')
    output = sdk / 'lib/xwork/src/xwork_process_output.inc.c'
    output.write_bytes((native / output.name).read_bytes())
    process_tools = sdk / 'lib/xwork/src/xwork_process_tools.inc.c'
    process_tools.write_bytes((native / process_tools.name).read_bytes())
    process_grep = sdk / 'lib/xwork/src/xwork_process_grep.inc.c'
    process_grep.write_bytes((native / process_grep.name).read_bytes())
    codec = sdk / 'lib/xwork/src/xwork_text.inc.h'
    codec.write_bytes((native / codec.name).read_bytes())
    names.add('lib/xwork/src/xwork_text.inc.h')
    writer = sdk / 'lib/xwork/src/xwork_text_write.inc.h'
    writer.write_bytes((native / writer.name).read_bytes())
    names.add('lib/xwork/src/xwork_text_write.inc.h')
    # Pinned XRT extlibs/xcp936 headers travel inside the SDK overlay.
    names.update(('lib/xwork/src/xcp936.h', 'lib/xwork/src/xcp936_table.h'))
    header = (sdk / 'lib/xwork/xwork.h').read_text(encoding='utf-8')
    declarations = (native / 'xwork_process_output.inc.h').read_text(encoding='utf-8')
    if declarations not in header:
        raise ValueError('SDK output declarations differ from the maintained native header')
    result = []
    for name in sorted(names):
        old = subprocess.run(["git", "show", base + ":" + name],
                             cwd=args.base_repository, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if old.returncode and b"does not exist" not in old.stderr and b"exists on disk, but not in" not in old.stderr:
            raise RuntimeError("Cannot read SDK baseline: " + name)
        before = old.stdout.decode("utf-8").replace("\r\n", "\n") if old.returncode == 0 else ""
        # Old overlay inventories may name fragments which were incorporated
        # into the canonical implementation. Represent a real removal; ignore
        # names absent from both snapshots rather than inventing dead files.
        after = (sdk / name).read_text(encoding="utf-8") if (sdk / name).is_file() else ""
        result.extend(difflib.unified_diff(before.splitlines(keepends=True), after.splitlines(keepends=True),
                      fromfile="a/" + name if old.returncode == 0 else "/dev/null", tofile="b/" + name))
    patch.write_text("".join(result), encoding="utf-8", newline="\n")
    lock["libraries"]["xwork"]["production_tree_sha256"] = build_mdo.production_tree_sha256(sdk / "lib/xwork")
    lock["libraries"]["xllm"]["production_tree_sha256"] = build_mdo.production_tree_sha256(sdk / "lib/xllm")
    lock["libraries"]["xllm-session"]["production_tree_sha256"] = build_mdo.production_tree_sha256(sdk / "lib/xllm-session")
    lock["sdk_overlay"]["sha256"] = hashlib.sha256(patch.read_bytes()).hexdigest()
    (ROOT / "deps.lock").write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")
    print("SDK overlay:", lock["sdk_overlay"]["sha256"])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

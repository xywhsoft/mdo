"""Bounded updater integration through real xs, TCC and HTTP. No load tests."""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from test_api_runtime import free_port, request, wait_ready

ROOT = Path(__file__).resolve().parents[1]
SOURCE = b"MZ" + b"old package" * 20 + b"XRTPEND\0" + bytes(24)
NEXT = b"MZ" + b"new package" * 20 + b"XRTPEND\0" + bytes(24)


class Published(BaseHTTPRequestHandler):
    package = SOURCE
    mode = "normal"
    required = None
    version_code = None
    build_id = None
    last_query = ""
    signer = None
    def log_message(self, *args): pass
    def do_GET(self):
        digest = hashlib.sha256(type(self).package).hexdigest()
        url = "/update/download/windows-x86_64/" + digest
        if self.path.startswith("/update/version?"):
            type(self).last_query = self.path
            if self.mode == "offline":
                self.send_response(503); self.send_header("Content-Length", "0"); self.end_headers(); return
            if self.mode == "missing":
                self.send_response(404); self.send_header("Content-Length", "0"); self.end_headers(); return
            metadata = dict(platform="windows-x86_64", sha256=digest,
                                   size=len(self.package), notes="Test update",
                                   url="https://invalid.example/package" if self.mode == "external" else url)
            if self.required is not None: metadata["required"] = self.required
            if self.version_code is not None: metadata["version_code"] = self.version_code
            if self.build_id is not None: metadata["build_id"] = self.build_id
            if self.signer:
                metadata["edition"] = "desktop"
                metadata["notes"] = "签名更新测试"
                if self.mode != "unsigned":
                    from prepare_release import update_signing_payload
                    metadata["signature"] = self.signer.sign(update_signing_payload(metadata)).hex()
                if self.mode == "tampered":
                    metadata["required"] = not metadata["required"]
            body = json.dumps(metadata).encode()
        elif self.path == url:
            body = bytes(len(self.package)) if self.mode == "damaged" else self.package
            if self.mode == "slow": time.sleep(2)
        else:
            self.send_error(404); return
        self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers()
        try: self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError): pass


def run(host, signed=False):
    public_define = ""
    if signed:
        sys.path.insert(0, str(ROOT / "tools"))
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        Published.signer = Ed25519PrivateKey.generate()
        public = Published.signer.public_key().public_bytes_raw().hex()
        public_define = f'#define MDO_UPDATE_PUBLIC_KEY_HEX "{public}"\n'
        Published.required = False
        Published.version_code, Published.build_id = "00000600", 70000340
    publisher = ThreadingHTTPServer(("127.0.0.1", 0), Published)
    threading.Thread(target=publisher.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory(prefix="update-runtime-", dir=ROOT / ".build") as raw:
        base = Path(raw); site = base / "site"; home = base / "mdo-home"
        shutil.copytree(ROOT / "app", site)
        (site / "fixture.exe").write_bytes(SOURCE)
        port = free_port()
        (site / "probe.c").write_text(
            public_define + '#define MDO_DISTRIBUTION_HOST \"127.0.0.1\"\n#define MDO_DISTRIBUTION_SECURE false\n#define MDO_DISTRIBUTION_PORT ' + str(publisher.server_port) + '\n'
            '#define MDO_UPDATE_ORIGIN "http://127.0.0.1:' + str(publisher.server_port) + '"\n#define MDO_VERSION_CODE 0x05000600u\n'
            '#define RequestProc ProductRequestProc\n#define ServiceInit ProductServiceInit\n#include "generated/mdo_unity.c"\n#undef ServiceInit\n#undef RequestProc\n'
            'void ServiceInit(XS_HostInfo* host) {\n ProductServiceInit(host); MdoUpdateUnit(); MdoUpdateSetEngine(host->Server->Engine);\n'
            'MdoUpdateStatus selected={0}; strcpy(selected.Edition,"lite"); strcpy(selected.Hash,"previous");\n'
            'strcpy(selected.DownloadPath,"/old-package"); strcpy(selected.LocalHash,"running");\n'
            'selected.Ready=true; selected.Available=true; selected.Bytes=100; selected.BuildId=30000001;selected.HasVersionCode=true;selected.VersionCode=0x601;\n'
            'MdoUpdateSelectEdition(&selected,"lite"); if(!selected.Ready)abort();\n'
            'MdoUpdateSelectEdition(&selected,"full");\n'
            'if(selected.Ready||selected.Available||selected.Required||selected.Bytes||selected.BuildId||selected.HasVersionCode||selected.VersionCode||\n'
            'selected.Hash[0]||selected.DownloadPath[0]||strcmp(selected.LocalHash,"running"))abort();\n'
            'MdoUpdateStatus android={0};strcpy(android.Platform,"android-arm64-v8a");android.HasVersionCode=true;android.VersionCode=0xFFFFFFFFu;android.BuildId=MdoBuildId();\n'
            'if(MdoUpdatePolicyNewer(&android))abort();android.BuildId++;if(!MdoUpdatePolicyNewer(&android))abort();\n'
            'g_MdoUpdate.Lock=xrtMutexCreate(); g_MdoUpdate.Source=xrtStrDup("' + (site / "fixture.exe").as_posix() + '");\n'
            'g_MdoUpdate.Status.Enabled=true; strcpy(g_MdoUpdate.Status.Platform,"windows-x86_64"); strcpy(g_MdoUpdate.Status.Edition,"desktop");\n'
            'MdoUpdatePolicyLoad(&g_MdoUpdate.Status);\n'
            'g_MdoUpdate.Thread=xrtThreadCreate(MdoUpdateThread,NULL,0); MdoUpdateCheck();\n}\n'
            'XS_RequestResult RequestProc(XS_HttpReq* req) {\n'
            'if(MdoApiViewEqualText(req->head->Target,"/api/v1/update?fixture=periodic")){\n'
            'xrtMutexLock(g_MdoUpdate.Lock);g_MdoUpdate.NextCheck=MdoDeadlineAfterUs(0);xrtMutexUnlock(g_MdoUpdate.Lock);}\n'
            'if (MdoApiViewEqualText(req->head->Target,"/api/v1/update?fixture=pause") ||\n'
            '    MdoApiViewEqualText(req->head->Target,"/api/v1/update?fixture=resume")) {\n'
            ' xrtMutexLock(g_MdoUpdate.Lock); g_MdoUpdate.Status.Installing=\n'
            ' MdoApiViewEqualText(req->head->Target,"/api/v1/update?fixture=pause");\n'
            ' xrtMutexUnlock(g_MdoUpdate.Lock); } return ProductRequestProc(req); }\n',
            encoding="utf-8")
        config = dict(engine=dict(workers=2), services=[dict(enabled=True, name="update-probe",
                      ip="127.0.0.1", port=port, **{"class": "http"},
                      host_default=dict(enabled=True, name="mdo", path="web", devlang="c", devfile="probe.c"))])
        path = site / "xs.json"; path.write_text(json.dumps(config))
        log_path = base / "host.log"
        with log_path.open("wb") as log:
            proc = subprocess.Popen([str(host), str(path), "--", "--home", str(home)], cwd=site,
                                    stdout=log, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW)
            def state():
                st, _, body = request(port, "GET", "/api/v1/update")
                assert st == 200, (st, body)
                return json.loads(body)["data"]
            def settled():
                for _ in range(160):
                    value = state()
                    if not value["busy"]: return value
                    time.sleep(.05)
                raise AssertionError("Updater failed to settle")
            def post(endpoint):
                st, _, body = request(port, "POST", "/api/v1/update" + endpoint, body=b"{}",
                                      headers={"Content-Type": "application/json"})
                assert st in (200,202), (st,body)
            try:
                wait_ready(port, proc)
                value = settled()
                assert value["status"] == "current" and value["local_sha256"] == hashlib.sha256(SOURCE).hexdigest(), value
                assert value["edition"] == "desktop", value
                # Installing bundled extension identities may create Home at
                # bootstrap. The updater itself must remain read-only here.
                assert not (home / "data/update").exists(), "startup update check wrote its cache"
                print("PASS matching hash; startup update check creates no cache")
                Published.package = NEXT
                local_build = json.loads((ROOT / "app/release.json").read_text())["windows_build_id"]
                if signed:
                    Published.version_code, Published.build_id = "00010001", local_build + 1
                    Published.required = True
                    post("")
                    assert settled()["blocked"]
                    cache = home / "data/update/policy.json"
                    saved = json.loads(cache.read_text(encoding="utf-8"))
                    assert len(saved["signature"]) == 128
                    for mode in ("tampered", "unsigned"):
                        Published.mode = mode
                        post("")
                        value = settled()
                        assert value["blocked"] and value["status"] == "error", (mode, value)
                        assert json.loads(cache.read_text(encoding="utf-8")) == saved
                    Published.mode = "normal"
                    post("/download")
                    assert settled()["ready"]
                    Published.mode = "offline"
                    proc.terminate()
                    proc.wait(timeout=5)
                    proc = subprocess.Popen([str(host), str(path), "--", "--home", str(home)], cwd=site,
                                            stdout=log, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW)
                    wait_ready(port, proc)
                    assert settled()["ready"] and settled()["blocked"]
                    print("PASS pinned Ed25519, tampered and unsigned rejection, verified download and cached policy")
                    publisher.shutdown()
                    publisher.server_close()
                    return
                assert "version_code=05000600" in Published.last_query, Published.last_query
                for code, build, available in (("00000601", local_build+1, True),
                        ("60.00.06.01", local_build+1, True), ("00010000", local_build+1, True),
                        ("FFFFFFFF", local_build-1, True), ("05000600", local_build, False),
                        ("00000600", local_build, False), ("00000600", local_build+1, True),
                        ("050005FF", local_build+1, False), ("60000000", local_build+1, False)):
                    Published.version_code, Published.build_id = code, build
                    post(""); value = settled()
                    assert value["available"] is available, (code, build, value)
                    assert value["local_version_code"] == "05000600"
                for invalid in ("0000060G", "000006010", "0x00000601", 60000000, "00000601\u0000", "00000601\n"):
                    Published.version_code = invalid
                    post(""); assert settled()["status"] == "error", invalid
                Published.version_code = None; Published.build_id = None
                print("PASS hex ordering, cleared prefix, 1.0 boundary, equal-version repacks and malformed metadata")
                post(""); assert settled()["status"] == "available"
                Published.mode = "external"
                post(""); assert settled()["status"] == "error"
                print("PASS different hash and external URL rejection")
                Published.mode = "normal"
                post(""); assert settled()["status"] == "available"
                Published.mode = "damaged"
                post("/download"); value = settled()
                assert not value["ready"] and not (home / "data/update/new.exe").exists(), value
                print("PASS checksum mismatch leaves running package and cache unchanged")
                Published.mode = "normal"
                post("/download"); value = settled()
                assert value["ready"] and (home / "data/update/new.exe").read_bytes() == NEXT, value
                print("PASS verified, atomically saved package")
                post("/install"); value = settled()
                assert value["status"] == "ready" and proc.poll() is None
                assert not (home / "data/update/install.go").exists()
                print("PASS remote/headless request cannot stop host without native confirmation")
                Published.package = NEXT[:2] + b"different" + NEXT[2:]
                post(""); settled()
                Published.mode = "slow"; post("/download")
                st, _, _ = request(port, "DELETE", "/api/v1/update/download")
                assert st == 200 and not settled()["busy"]
                assert request(port, "GET", "/api/v1/bootstrap")[0] == 200
                print("PASS cancellation leaves host responsive")
                Published.mode = "missing"
                post(""); assert settled()["status"] == "no-package"
                print("PASS unpublished platform has no update prompt")
                Published.mode = "normal"; Published.required = True
                Published.version_code = "00000601"; Published.build_id = local_build+1
                post(""); value = settled()
                assert value["blocked"] and value["required"] and value["available"], value
                cache = home / "data/update/policy.json"
                assert json.loads(cache.read_text())["required"] is True
                assert json.loads(cache.read_text())["version_code"] == "00000601"
                st, _, body = request(port,"POST","/api/v1/projects",body=b"{}")
                assert st == 409 and json.loads(body)["error"]["code"] == "update_required", (st, body)
                assert request(port,"GET","/api/v1/bootstrap")[0] == 200
                print("PASS mandatory policy persists and backend blocks mutations")
                for mode, required in (("external", True), ("normal", "true"), ("missing", True), ("offline", True)):
                    Published.mode = mode; Published.required = required
                    post(""); value = settled()
                    assert value["blocked"] and value["required"] and value["status"] == "error", value
                    assert json.loads(cache.read_text())["required"] is True
                print("PASS invalid metadata, 404 and offline cannot revoke mandatory policy")
                Published.mode = "damaged"; Published.required = True
                post("/download"); assert settled()["blocked"]
                Published.mode = "slow"; post("/download")
                assert request(port,"DELETE","/api/v1/update/download")[0] == 200
                assert settled()["blocked"]
                Published.mode = "normal"; post("/download")
                assert settled()["ready"]
                post("/install"); value = settled()
                assert value["blocked"] and value["ready"] and proc.poll() is None
                print("PASS failed/cancelled download and missing native confirmation retain lock")
                Published.mode = "offline"
                proc.terminate(); proc.wait(timeout=5)
                proc = subprocess.Popen([str(host), str(path), "--", "--home", str(home)], cwd=site,
                                        stdout=log, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW)
                wait_ready(port,proc)
                value = settled(); assert value["blocked"] and value["ready"], value
                print("PASS cached mandatory policy and verified package survive offline restart")
                Published.mode = "normal"; Published.required = False
                post(""); assert not settled()["blocked"]
                assert json.loads(cache.read_text())["required"] is False
                print("PASS valid policy revocation releases lock without replacing package")
                Published.package = SOURCE; Published.required = True
                post(""); value = settled()
                assert value["required"] and not value["blocked"] and not value["available"], value
                print("PASS matching running hash is exempt from mandatory lock")
                assert request(port,"GET","/api/v1/update?fixture=pause")[0] == 200
                st, _, body = request(port,"POST","/api/v1/update",body=b"{}")
                assert st == 409 and json.loads(body)["error"]["code"] == "update_installing", (st,body)
                assert request(port,"GET","/api/v1/bootstrap")[0] == 200
                assert request(port,"GET","/api/v1/update?fixture=resume")[0] == 200
                post(""); settled()
                print("PASS installation pauses mutations while reads and resume remain available")
                Published.package = NEXT; Published.required = True
                assert request(port,"GET","/api/v1/update?fixture=periodic")[0] == 200
                for _ in range(40):
                    if state()["blocked"]: break
                    time.sleep(.1)
                assert settled()["blocked"]
                print("PASS worker deadline triggers remote check without frontend polling POST")
            except BaseException:
                log.flush(); print(log_path.read_text(errors="replace")[-5000:]); raise
            finally:
                proc.terminate()
                try: proc.wait(timeout=5)
                except subprocess.TimeoutExpired: proc.kill(); proc.wait(timeout=5)
    publisher.shutdown(); publisher.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, default=ROOT / ".build/host/xs.exe")
    parser.add_argument("--signed", action="store_true")
    args = parser.parse_args()
    run(args.host.resolve(), args.signed)

"""Bounded MDO-6E Web tool probe through the real xs/TCC runtime."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import socket
import subprocess
import tempfile
import threading
from pathlib import Path


from runtime_sources import copy_app_source


ROOT = Path(__file__).resolve().parent.parent

PROBE_SOURCE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xsbase.h>

#include "src/storage/home.c"
#include "src/config/config.c"
#include "src/security/secrets.c"
#include "src/models/catalog.c"
#include "src/account/client.c"
#include "src/account/credential.c"
#include "src/account/authorization.c"
#include "src/account/session.c"
/* This transport-only probe does not fetch account metadata from a real site. */
static void ProbeSearchStatus(uint16 status) { (void)status; }
#define MdoAccountSearchStatus ProbeSearchStatus
#include "src/web/manager.c"

typedef struct Probe {
    unsigned Fetches;
    unsigned PublicOnly;
    unsigned SawSecret;
    unsigned Permissions;
    unsigned PermissionResources;
    MdoSearchProvider Direct;
    bool DirectAuthorized;
    bool DirectDestination;
} Probe;

static unsigned char *Copy(const char *text, size_t *size) {
    unsigned char *copy;
    *size = strlen(text);
    copy = (unsigned char*)xrtMalloc(*size + 1u);
    if (copy != NULL) memcpy(copy, text, *size + 1u);
    return copy;
}

static bool Fetch(void *data, const XS_FetchRequest *request,
    XS_FetchResponse *response) {
    static const char search[] =
        "{\"code\":0,\"message\":\"\",\"data\":{\"provider\":\"bocha\","
        "\"request_id\":\"0123456789abcdef0123456789abcdef\",\"count\":1,"
        "\"truncated\":false,\"results\":["
        "{\"title\":\"Result One\",\"url\":\"https://example.com/page#needle\","
        "\"snippet\":\"needle snippet\",\"site\":\"example.com\",\"published_at\":\"2026-10-04\"}]}}";
    static const char page[] =
        "<!doctype html><html><head><title>Probe &amp; Page</title>"
        "<style>hidden style</style></head><body><h1>Alpha</h1>"
        "needle <b>Omega</b> &amp; more<script>hidden script</script>"
        "<p>needle second match</p>"
        "012345678901234567890123456789012345678901234567890123456789"
        "012345678901234567890123456789012345678901234567890123456789"
        "012345678901234567890123456789012345678901234567890123456789"
        "012345678901234567890123456789012345678901234567890123456789"
        " END_OF_PAGE</body></html>";
    Probe *probe = (Probe*)data;
    size_t i;
    const char *body;
    const char *content_type;
    const char *final_url;
    char *owned_body = NULL;
    ++probe->Fetches;
    if ((request->Flags & XS_FETCH_PUBLIC_ADDRESSES_ONLY) != 0u)
        ++probe->PublicOnly;
    for (i = 0u; i < request->HeaderCount; ++i)
        if (strcmp(request->Headers[i].Name, "Authorization") == 0 &&
            strcmp(request->Headers[i].Value, "Bearer probe-secret") == 0)
            ++probe->SawSecret;
    if (probe->Direct != MDO_SEARCH_MDO) {
        static const char* const Urls[] = { NULL, "https://api.bochaai.com/v1/web-search",
            "https://open.bigmodel.cn/api/paas/v4/web_search", "https://api.z.ai/api/paas/v4/web_search",
            "https://api.deepseek.com/v1/tools/search" };
        static const char* const Replies[] = { NULL,
            "{\"code\":200,\"data\":{\"webPages\":{\"value\":[{\"name\":\"Direct result\",\"url\":\"https://example.com/\",\"snippet\":\"provider snippet\"}]}}}",
            "{\"search_result\":[{\"title\":\"Direct result\",\"link\":\"https://example.com/\",\"content\":\"provider snippet\"}]}",
            "{\"search_result\":[{\"title\":\"Direct result\",\"link\":\"https://example.com/\",\"content\":\"provider snippet\"}]}",
            "{\"results\":[{\"title\":\"Direct result\",\"url\":\"https://example.com/\",\"snippet\":\"provider snippet\"}]}" };
        bool glm = probe->Direct == MDO_SEARCH_GLM || probe->Direct == MDO_SEARCH_ZAI;
        xvalue* parameters = xrtJsonParse(xrtStrViewN(request->Body, request->BodySize));
        xstrview query, engine;
        uint64 count;
        char expected[64];
        snprintf(expected, sizeof(expected), "Bearer fixture-%s", MdoConfigSearchProviderName(probe->Direct));
        for (i = 0u; i < request->HeaderCount; ++i)
            if (!strcmp(request->Headers[i].Name, "Authorization"))
                probe->DirectAuthorized = !strcmp(request->Headers[i].Value, expected);
        bool valid = !strcmp(request->Url, Urls[probe->Direct]) && !strcmp(request->Method, "POST") &&
            !(request->Flags & XS_FETCH_FOLLOW_REDIRECTS) && !request->MaxRedirects &&
            MdoWebString(xrtValueObjectGet(parameters, xrtStrView(glm ? "search_query" : "query")), 10u, 10u, &query) &&
            xrtStrEqual(query, XRT_STR_LITERAL("alpha beta")) &&
            MdoWebUnsigned(xrtValueObjectGet(parameters, XRT_STR_LITERAL("count")), &count) && count == 2u &&
            (!glm || (MdoWebString(xrtValueObjectGet(parameters, XRT_STR_LITERAL("search_engine")), 1u, 32u, &engine) &&
                xrtStrEqual(engine, xrtStrView(probe->Direct == MDO_SEARCH_GLM ? "search_pro" : "search-prime"))));
        xrtValueRelease(parameters);
        if (!valid) return false;
        body = Replies[probe->Direct];
        content_type = "application/json";
        final_url = request->Url;
    } else if (strcmp(request->Url, "https://ai.xywhsoft.com/api/v1/search/requests") == 0) {
        xvalue *arguments = xrtJsonParse(xrtStrViewN(request->Body, request->BodySize));
        xstrview query, id;
        uint64 count;
        if (strcmp(request->Method, "POST") != 0 || request->Body == NULL ||
            !MdoWebString(xrtValueObjectGet(arguments, xrtStrView("query")), 10u, 10u, &query) ||
            memcmp(query.Data, "alpha beta", 10u) != 0 ||
            !MdoWebUnsigned(xrtValueObjectGet(arguments, xrtStrView("count")), &count) || count != 2u ||
            !MdoWebString(xrtValueObjectGet(arguments, xrtStrView("request_id")), 32u, 32u, &id) ||
            (request->Flags & XS_FETCH_FOLLOW_REDIRECTS) != 0u || request->MaxRedirects != 0u)
            printf("request_contract_failed=1\n");
        xvalue *result = xrtJsonParse(xrtStrView(search));
        MdoWebObjectString(xrtValueObjectGet(result, xrtStrView("data")), "request_id", id.Data, id.Size);
        owned_body = xrtJsonStringify(result, false, NULL);
        xrtValueRelease(result); xrtValueRelease(arguments);
        body = owned_body; content_type = "application/json";
        final_url = request->Url;
    } else if (strcmp(request->Url, "https://example.com/page") == 0) {
        body = page; content_type = "Text/HTML; charset=utf-8";
        final_url = "https://example.com/final";
    } else {
        xerror *error = xrtErrorCreate(XERR_IO, "probe.web", 1,
            "deterministic transport failure");
        if (error != NULL) xrtSetErrorTake(error);
        return false;
    }
    memset(response, 0, sizeof(*response));
    response->Size = sizeof(*response);
    response->Version = XS_FETCH_RESPONSE_VERSION;
    response->Status = 200u;
    response->FinalUrl = xrtStrDup(final_url);
    response->ContentType = xrtStrDup(content_type);
    response->Body = Copy(body, &response->BodySize);
    xrtFree(owned_body);
    response->FetchedAt = 1700000000000000LL + probe->Fetches;
    return response->FinalUrl != NULL && response->ContentType != NULL &&
        response->Body != NULL;
}

static void ResponseUnit(void *data, XS_FetchResponse *response) {
    (void)data;
    xrtFree(response->FinalUrl);
    xrtFree(response->ContentType);
    xrtFree(response->Body);
    memset(response, 0, sizeof(*response));
}

static xwork_permission_decision Permission(void *data,
    const xwork_permission_request *request) {
    Probe *probe = (Probe*)data;
    ++probe->Permissions;
    probe->PermissionResources += (unsigned)request->iResourceCount;
    for (size_t i = 0u; i < request->iResourceCount; ++i)
        if (strcmp(request->sToolName, "open") == 0 &&
            request->pResources[i].eKind == XWORK_RESOURCE_NETWORK)
            printf("open_resource=%s\n", request->pResources[i].sResource);
        else if (probe->Direct != MDO_SEARCH_MDO && !strcmp(request->sToolName, "search") &&
                request->pResources[i].eKind == XWORK_RESOURCE_NETWORK)
            probe->DirectDestination = !strcmp(request->pResources[i].sResource,
                MdoWebSearchProviderUrl(probe->Direct));
    return XWORK_PERMISSION_ALLOW;
}

static bool Execute(xwork_agent *agent, const char *name,
    const char *arguments, char **output) {
    xwork_executor executor;
    xwork_executor_ctx context;
    xwork_executor_result result;
    xllm_tool_call call;
    xwork_error error;
    bool infrastructure;
    memset(&executor, 0, sizeof(executor));
    if (!xworkExecutorBind(&executor, agent, &error)) return false;
    memset(&context, 0, sizeof(context));
    context.uRound = 1u;
    context.uDeadline = MdoDeadlineAfterUs(5000000u);
    memset(&call, 0, sizeof(call));
    call.sId = (char*)"web-probe-call";
    call.sName = (char*)name;
    call.sArgumentsJson = (char*)arguments;
    memset(&result, 0, sizeof(result));
    infrastructure = executor.pExecute != NULL &&
        executor.pExecute(executor.pUserData, &call, &context, &result);
    *output = result.sContent != NULL ? xrtStrDup(result.sContent) : NULL;
    printf("execute_%s=infra:%d success:%d text:%s\n", name,
        infrastructure ? 1 : 0, result.bSuccess ? 1 : 0,
        result.sContent != NULL ? result.sContent : "null");
    xworkExecutorUnbind(&executor);
    return infrastructure && result.bSuccess;
}

void ServiceInit(XS_HostInfo *host) {
    xwork_runtime_config runtime_config;
    xwork_runtime *runtime = NULL;
    xwork_error error;
    MdoWebTransport transport;
    MdoWebSnapshot snapshot;
    xwork_tool_catalog *catalog = NULL;
    xwork_tool_info info;
    xwork_agent_definition_config definition_config;
    xwork_agent_definition *definition = NULL;
    xllm_session_config session_config;
    xllm_session *session = NULL;
    xwork_agent_options options;
    xwork_agent *agent = NULL;
    Probe probe;
    char *search = NULL;
    char *open = NULL;
    char *find = NULL;
    char *find_after = NULL;
    char *failed = NULL;
    char *invalid = NULL;
    size_t i;
    (void)host;
    memset(&probe, 0, sizeof(probe));
    MdoWebBuffer bounded = {0};
    if (!MdoWebBufferInit(&bounded,4)) goto done;
    MdoWebBufferBytes(&bounded,"ab",2);
    MdoWebBufferSpace(&bounded);
    MdoWebBufferBytes(&bounded,"\xe5\xa4\x9a",3);
    MdoWebBufferBytes(&bounded,"z",1);
    printf("bounded_prefix=%d\n",bounded.Truncated && bounded.Size==2 && !strcmp(bounded.Data,"ab"));
    MdoWebBufferUnit(&bounded);
    if (!MdoHomeInit() || !MdoConfigInit() || !MdoAccountInit()) {
        printf("init_error=config\n"); goto done;
    }
    /* Seed only this disposable composition; production has no token bypass. */
    const char* token = getenv("MDO_TEST_SEARCH_ACCESS_TOKEN");
    if (token && strlen(token) < sizeof(g_MdoAccount.Tokens.Access) && MdoAccountTokenValid(token)) {
        xrtMutexLock(g_MdoAccount.Lock);
        strcpy(g_MdoAccount.Tokens.Access, token);
        g_MdoAccount.Tokens.Expires = MdoDeadlineAfterUs(600000000);
        g_MdoAccount.Tokens.MemberId = 1;
        xrtMutexUnlock(g_MdoAccount.Lock);
    }
    xworkRuntimeConfigInit(&runtime_config);
    runtime = xworkRuntimeCreate(&runtime_config, &error);
    memset(&transport, 0, sizeof(transport));
    transport.Size = sizeof(transport);
    transport.Version = MDO_WEB_TRANSPORT_VERSION;
    transport.Context = &probe;
    transport.Fetch = Fetch;
    transport.ResponseUnit = ResponseUnit;
    if (runtime == NULL || !MdoWebManagerInitWithTransport(runtime, &transport)) {
        printf("init_error=web\n"); goto done;
    }
    catalog = xworkRuntimeToolCatalogSnapshot(runtime);
    printf("catalog_count=%zu\n", xworkToolCatalogCount(catalog));
    for (i = 0u; i < xworkToolCatalogCount(catalog); ++i) {
        memset(&info, 0, sizeof(info));
        if (xworkToolCatalogToolAt(catalog, i, &info) &&
            (!strcmp(info.sName,"search")||!strcmp(info.sName,"open")||!strcmp(info.sName,"find")))
            printf("tool=%s effects:%llu source:%s permissions:%d\n",
                info.sName, (unsigned long long)info.uEffects, info.sSource,
                info.bDescribesPermissions ? 1 : 0);
    }
    xworkAgentDefinitionConfigInit(&definition_config);
    definition_config.sId = "web.probe.agent";
    definition_config.bRegisterBuiltinTools = false;
    definition_config.bAutoSaveSession = false;
    definition_config.bRequireVerificationAfterWrite = false;
    definition = xworkAgentDefinitionCreate(&definition_config, &error);
    xllmSessionConfigInit(&session_config);
    session = xllmSessionCreate(&session_config, NULL);
    xworkAgentOptionsInit(&options);
    options.pSession = session;
    options.sWorkspaceRoot = ".";
    options.OnPermission = Permission;
    options.pPermissionUserData = &probe;
    agent = xworkAgentCreateWithRuntime(runtime, definition, &options, &error);
    if (definition == NULL || session == NULL || agent == NULL) {
        printf("init_error=agent\n"); goto done;
    }
    if (!Execute(agent, "search", "{\"query\":\"alpha beta\",\"count\":2}",
            &search)) goto done;
    if (!Execute(agent, "open", "{\"url\":\"https://example.com/page#needle\",\"max_characters\":256}",
            &open)) goto done;
    if (!Execute(agent, "find", "{\"document_id\":\"doc-0000000000000001\",\"query\":\"needle\",\"max_results\":1,\"context_characters\":32}",
            &find)) goto done;
    (void)Execute(agent, "open", "{\"url\":\"https://example.com/fail\"}",
        &failed);
    (void)Execute(agent, "open", "{\"url\":\"http://127.0.0.1/private\"}",
        &invalid);
    printf("reload=%d\n", MdoWebManagerReload() ? 1 : 0);
    if (!Execute(agent, "find", "{\"document_id\":\"doc-0000000000000001\",\"query\":\"Omega\"}",
            &find_after)) goto done;
    memset(&snapshot, 0, sizeof(snapshot)); snapshot.Size = sizeof(snapshot);
    if (MdoWebManagerGetSnapshot(&snapshot))
        printf("snapshot=generation:%llu enabled:%d docs:%zu/%zu completed:%llu failed:%llu\n",
            (unsigned long long)snapshot.Generation,
            snapshot.Enabled ? 1 : 0, snapshot.DocumentCount,
            snapshot.MaxDocuments,
            (unsigned long long)snapshot.RequestsCompleted,
            (unsigned long long)snapshot.RequestsFailed);
    printf("probe=fetches:%u public:%u secret:%u permissions:%u resources:%u\n",
        probe.Fetches, probe.PublicOnly, probe.SawSecret,
        probe.Permissions, probe.PermissionResources);
    MdoAccountLogout();
    for (MdoSearchProvider i = MDO_SEARCH_BOCHA; i < MDO_SEARCH_PROVIDER_COUNT; ++i) {
        const char* name = MdoConfigSearchProviderName(i);
        char key[64], reference[MDO_SECRET_VAULT_REFERENCE_CAPACITY], settings[512];
        snprintf(key, sizeof(key), "fixture-%s", name);
        if (!MdoSecretStore(key, reference)) goto done;
        snprintf(settings, sizeof(settings), "{\"schema_version\":1,\"patch\":{\"web\":"
            "{\"search_provider\":\"%s\",\"search_glm_engine\":\"search_pro\",\"search_keys\":{\"%s\":\"%s\"}}}}",
            name, name, reference);
        if (!MdoConfigImport(MDO_CONFIG_SETTINGS, xrtStrView(settings)) || !MdoWebManagerReload()) goto done;
        probe.Direct = i;
        probe.DirectDestination = probe.DirectAuthorized = false;
        /* The live catalog may reload between turns; an in-flight Agent
         * keeps the catalog and credential scope it already acquired. */
        xworkAgentDestroy(agent);
        agent = xworkAgentCreateWithRuntime(runtime, definition, &options, &error);
        if (!agent || !MdoWebManagerSyncAccount()) goto done;
        char* result = NULL;
        bool success = Execute(agent, "search", "{\"query\":\"alpha beta\",\"count\":2}", &result);
        xrtFree(result);
        if (!success || !probe.DirectAuthorized || !probe.DirectDestination) goto done;
        printf("direct_%s=1\n", name);
    }
    printf("probe_done=1\n");
done:
    xrtFree(search); xrtFree(open); xrtFree(find); xrtFree(find_after);
    xrtFree(failed);
    xrtFree(invalid);
    xworkAgentDestroy(agent);
    xllmSessionDestroy(session);
    xworkAgentDefinitionRelease(definition);
    xworkToolCatalogRelease(catalog);
    MdoWebManagerUnit();
    MdoAccountUnit();
    xworkRuntimeRelease(runtime);
    MdoConfigUnit();
    MdoHomeUnit();
}

void ServiceUnit(XS_HostInfo *host) { (void)host; }
'''


def write_site(site: Path) -> None:
    (site / "web").mkdir(parents=True)
    (site / "default-home" / "config").mkdir(parents=True)
    for directory in ("storage", "config", "security", "web"):
        (site / "src" / directory).mkdir(parents=True)
    (site / "include" / "mdo").mkdir(parents=True)
    (site / "web" / "index.html").write_text("probe", encoding="utf-8")
    shutil.copy2(ROOT / "app/default-home/config/defaults.json",
                 site / "default-home/config/defaults.json")
    for relative in (
        "src/storage/home.c", "src/storage/home_fs.inc.c", "src/storage/home_purge.inc.c", "src/storage/home_restore.inc.c", "src/config/config.c", "src/security/secrets.c",
        "src/web/manager.c", "include/mdo/home.h", "include/mdo/home_purge.h", "include/mdo/home_restore.h", "include/mdo/session_file_policy.h", "include/mdo/config.h",
        "include/mdo/secrets.h", "include/mdo/web.h", "include/mdo/account.h",
        "src/account/internal.h", "src/account/client.c", "src/account/credential.c",
        "src/account/authorization.c", "src/account/session.c",
        "src/models/catalog.c",
    ):
        copy_app_source(relative, site)
    (site / "probe.c").write_text(PROBE_SOURCE, encoding="utf-8")
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
    (site / "xs.json").write_text(json.dumps({
        "services": [{
            "enabled": True,
            "class": "http",
            "name": "mdo-web-probe",
            "ip": "127.0.0.1",
            "port": port,
            "host_default": {
                "enabled": True,
                "name": "probe",
                "path": "web",
                "devlang": "c",
                "devfile": "probe.c",
            },
        }],
    }), encoding="utf-8")


def run_probe(host: Path, site: Path, home: Path, token: str | None = "probe-secret", *, wait_timeout: float = 15.0) -> str:
    environment = os.environ.copy()
    environment.pop("MDO_TEST_SEARCH_ACCESS_TOKEN", None)
    # An obsolete environment token must not bypass production login.
    environment["MDO_SEARCH_ACCESS_TOKEN"] = "legacy-bypass-token"
    if token is not None:
        environment["MDO_TEST_SEARCH_ACCESS_TOKEN"] = token
    command = [str(host), "xs.json", "--", "--home", str(home)]
    creationflags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    process = subprocess.Popen(
        command, cwd=site, env=environment,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace",
        creationflags=creationflags,
    )
    lines: list[str] = []
    done = threading.Event()
    assert process.stdout is not None

    def read_output() -> None:
        assert process.stdout is not None
        for line in process.stdout:
            lines.append(line)
            if "probe_done=1" in line:
                done.set()

    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    done.wait(timeout=wait_timeout)
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3.0)
    reader.join(timeout=3.0)
    return "".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    default_host = ROOT / ".build" / "host" / ("xs.exe" if os.name == "nt" else "xs")
    parser.add_argument("--host", type=Path, default=default_host)
    args = parser.parse_args()
    host = args.host.resolve()
    if not host.is_file():
        print(f"missing xs host: {host}")
        return 2
    (ROOT / ".build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="web-runtime-", dir=ROOT / ".build") as raw:
        base = Path(raw)
        site = base / "site"
        write_site(site)
        output = run_probe(host, site, base / "state")
        assert "init_error=" not in output, output
        assert "catalog_count=3" in output, output
        assert "tool=search effects:57 source:mdo.web permissions:1" in output, output
        assert "tool=open effects:9 source:mdo.web permissions:1" in output, output
        assert "tool=find effects:1 source:mdo.web permissions:0" in output, output
        assert '"type":"web_search_results"' in output, output
        assert '"title":"Result One"' in output and "Rejected" not in output, output
        assert '"url":"https://example.com/page#needle"' in output, output
        assert "open_resource=https://example.com/page\n" in output, output
        assert "open_resource=https://example.com/page#" not in output, output
        result_files = list(site.rglob("*.md"))
        assert "bounded_prefix=1" in output, output
        assert any("END_OF_PAGE" in file.read_text(encoding="utf-8") and
                   "Content:" in file.read_text(encoding="utf-8") for file in result_files), output
        assert any("Published: 2026-10-04" in file.read_text(encoding="utf-8")
                   for file in result_files), output
        assert "request_contract_failed" not in output, output
        assert '"document_id":"doc-0000000000000001"' in output, output
        assert '"title":"Probe & Page"' in output, output
        assert "hidden script" not in output and "hidden style" not in output, output
        assert '"type":"web_find_results"' in output, output
        assert '"matches":[{"offset":' in output, output
        assert '"preview_omitted":true' in output and '"result_path":' in output, output
        assert '"read_more":"Use read(' in output, output
        assert any("## Match 2 at offset" in file.read_text(encoding="utf-8") and
                   "second match" in file.read_text(encoding="utf-8")
                   for file in result_files), output
        assert "execute_open=infra:1 success:0" in output, output
        assert "The connection or remote server is still unavailable" in output, output
        assert "reload=1" in output, output
        assert "snapshot=generation:2 enabled:1 docs:1/16 completed:2 failed:1" in output, output
        assert "probe=fetches:6 public:5 secret:1 permissions:5 resources:5" in output, output
        for provider in ("bocha", "glm", "zai", "deepseek"):
            assert f"direct_{provider}=1" in output, output
        assert sum("provider snippet" in file.read_text(encoding="utf-8")
                   for file in result_files) == 4, output
        assert "Bearer fixture-" not in output, output
        assert "probe_done=1" in output, output
    print("PASS bounded Web search/open/find runtime")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

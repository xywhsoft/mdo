# MCP runtime configuration format

MCP extensions are ordinary directory ZIPs. The public recipe and bundled files
live in `mdo-home/mcp/<directory-id>/`; `extension.json` selects `mcp.json` in
`mdo.mcp-template.v1` format. This document describes the rendered internal
runtime config, not a second installation or publication format. See
[MCP service recipes](mcp-service-templates.md).

Trusted, enabled recipes derive one stable default connection. User overrides,
project scope and credential references live separately in
`mdo-home/data/mcp/connections/<connection-id>.json` and never enter the ZIP.
Existing private connections suppress automatic creation, including disabled
connections. Changing an approved directory never falls back to an unapproved
program or silently selects an advanced grant.

Directory discovery, read-only listing and preview do not start a process or make a network request.
After a successful catalogue publication, a host worker connects enabled,
approved services and discovers their tools. Missing inputs and authorization
are actionable states rather than installation failures.

## Schema version 1

```json
{
  "schema_version": 1,
  "id": "example",
  "name": "Example tools",
  "description": "Tools provided by the Example MCP server.",
  "enabled": false,
  "transport": {
    "type": "stdio",
    "program": "example-mcp",
    "arguments": ["--stdio"],
    "working_directory": null,
    "inherit_environment": true,
    "environment": [
      {"name": "EXAMPLE_TOKEN", "secret_ref": "env:EXAMPLE_TOKEN"}
    ]
  },
  "protocol_version": "auto",
  "startup_timeout_ms": 10000,
  "request_timeout_ms": 30000,
  "limits": {"message_bytes": 4194304, "tools": 256},
  "tools": {"allow": [], "deny": []},
  "security": {
    "default_effects": ["external-service"],
    "permission_profile": "balanced",
    "trust_read_only_annotations": false
  },
  "auto_reconnect": true
}
```

Unknown keys, duplicate filter entries, embedded NUL bytes, invalid UTF-8, unsafe
sizes, and unknown protocol revisions are
rejected. `allow` is evaluated before `deny`; an empty `allow` list permits all
remote names that are not denied. Effects are selected from `read`,
`workspace-write`, `process`, `network`, `external-service`, `secrets`,
`schedule`, and `agent-delegation`.

The private connection editor renders the selected recipe variant with device
values and credential references. Default variants use a platform-specific
`default: true` marker, or the first matching unmarked declaration. A variant
marked `default: false` requires an explicit advanced choice. The public recipe
is never copied into private connection JSON.

Schema v1 supports `stdio`, `streamable-http`, `sse` and `lan-http`.
A `streamable-http` connection is never silently treated as stdio,
and stdio is never treated as HTTP. The HTTP shape is
`{"type":"streamable-http","endpoint":"https://...","headers":[{"name":"Authorization","secret_ref":"env:API_TOKEN"}]}`.
Use HTTPS or an HTTP loopback endpoint. Classic `sse` reads the message
endpoint from the event stream and restricts it to the original origin.
The opt-in `lan-http` transport accepts only literal private IPv4 addresses
with no query, configured HTTP headers or OAuth. The endpoint is a private
input. Only enable this on a trusted network as the traffic is unencrypted.
Header names use the HTTP token grammar, are unique
without regard to ASCII case, and header values are secret references only;
transport-owned headers (`Host`, framing headers, `Accept`, `Content-Type`, and
the `Mcp-*` namespace) are rejected. Header values containing control bytes are
rejected after secret resolution. xwork synchronously deep-copies accepted
headers, then MDO clears the resolved values from its candidate catalog.

`working_directory` is either null, an absolute platform path, or a portable
`mdo-home:<relative-path>` reference. Relative components use `/`, remain below
the selected root, and contain no empty, `.` or `..` segment.

Environment entries contain a name and exactly one of `secret_ref` or
`remove:true`. Private credential references use the supported `env:`, `file:`
and device `vault:` resolvers. Public recipes only declare `input:<id>` references;
they cannot contain device credential references or secret defaults.
The manager resolves them only for runtime registration, never returns their
values through catalog or status APIs, and never writes resolved values back to
the configuration. Missing or unavailable secrets produce a diagnostic and do
not start the server.

## Project scope

Connections have an optional private `project_id`. Global connections are
available in allowed projects, while project-specific connections match only
that workspace. Roles can further restrict the MCP selection; subagent
selections and live tool authorization retain their scope checks.

An explicit dependency binding wins. Otherwise a matching project connection
wins over the global default, followed by the unique eligible connection.
Ambiguous accounts require an explicit choice. A disabled private connection
never gets replaced with a fresh automatic connection.

## Runtime behavior

Catalogue publication is atomic and does not wait for network initialization.
A single cancellable host worker initializes enabled services and caches tool
discovery. Transient IO, timeout and HTTP 408/429/5xx failures receive at most
five attempts within a shared deadline of at most 60 seconds. It does not
replay tool calls. Missing inputs and OAuth stop at a user-action state; the
worker never opens a login browser. Completing OAuth schedules discovery again.

HTTP headers are resolved only for runtime requests and are absent from public
catalogue/status data. The manager never returns their resolved
values through catalog or status APIs. Ordinary chat does not require optional
MCP services to be ready. The next send or new delegation in an existing chat
uses the current catalogue without a new chat or application restart.

Agent prompts initially receive the compact `tools`, `load` and `fetch`
discovery/read tools. A selected remote tool publishes its schema in the next
Agent catalogue generation. See [automatic activation](mcp-automatic-activation.md).

Reload builds a complete candidate first. Runtime registration and the public
catalog change as one transaction; failure preserves the previous generation
and publishes diagnostics. Disconnect keeps the definition registered and
enabled while closing its current transport. Disable also closes the transport.
Schema generation, expiry, negotiated protocol, connection state, discovered
tool count, and request count are live status rather than immutable catalog
metadata.

The parser accepts at most 128 server files. Each document is at most 256 KiB;
arguments, environment entries, HTTP headers, allow entries, and deny entries
are each limited to 256. General strings are at most 4096 bytes and descriptions
are single-line text of at most 2048 bytes. A server can advertise at most 4096
tools. Messages are limited to 16 MiB. Startup and call timeouts range from
100 ms to 300000 ms and 600000 ms respectively. Diagnostics are bounded to 256
entries. Quick setup defaults to 1024 tools, 16 MiB, 60 s startup and 120 s
per call. Existing templates retain their own limits. A template supports
292 inputs including up to 256 arguments and 32 headers or environment pairs.
The configured tool cap applies after filtering. Additional pages are skipped
when the cap is reached. The UI reports when a catalog reaches the cap.

`MdoMcpManagerInit` and `MdoMcpManagerUnit` run in the serialized process
lifecycle. Reload and operational calls may run concurrently after init.
Catalog and diagnostic snapshots are immutable, reference counted, and remain
valid until released even when a reload publishes a later generation.

## Negotiation and recovery

New connections default to `auto`. The client probes `server/discover` for
`2026-07-28` and uses `initialize` when an older peer rejects discovery.
Supported initialization revisions are `2025-11-25`, `2025-06-18`,
`2025-03-26` and `2024-11-05`. The server selects the supported revision.
The advanced connection form accepts an explicit revision. Quick JSON imports
accept either `protocolVersion` or `protocol_version`. When both appear they
must agree. Legacy SSE accepts `auto` or `2024-11-05`.
Explicit versions select the corresponding codec. An explicit codec does not
silently downgrade to another codec on authentication failure. The modern
codec takes cache metadata from the server. The actual transport and negotiated
revision appear in connection status. Reconnection reuses the last successful
negotiation for that client and refreshes its tools.

For a new automatic stdio connection the initial discovery probe gets an eighth
of the configured startup timeout, with a three-second minimum bounded by
the startup timeout itself. With the default 60 s startup timeout this gives a
cold process 7.5 s. A previously negotiated modern connection uses its full
startup timeout. An explicit modern revision also uses the full startup timeout.

In automatic mode a stdio server that ignores discovery can start once more
with `initialize`. The first probe waits up to three seconds within the startup
budget. The reader accepts a leading UTF-8 BOM and up to eight startup lines
or 4096 bytes of simple banners. Send application logs to stderr.
When automatic reconnect is enabled, a lost session or broken pipe during
read-only discovery permits one immediate reconnect within the deadline.
An ambiguous tool execution is never retried by this recovery path.

An invalid tool does not invalidate siblings. The model sees normalized
object schemas. HTTP parameter routing and required-name checks retain
the original schema. The server remains responsible for full JSON Schema
validation. A structured-only reply is accepted. Inline text is clipped at
a UTF-8 boundary after 128 KiB. Raw result persistence remains subject to
the existing artifact policy.

## Local compatibility checks

Use the xs host built with the MCP overlay pinned in `deps.lock`.
Run the tests sequentially from the project root. The default matrix uses
loopback peers for all five revisions, stdio startup cases, large catalogs,
a lost HTTP session and classic SSE routing. The optional SDK run starts
three local FastMCP servers. Pass a trusted Python package directory
containing `mcp` and its dependencies. The harness does not install packages.

```powershell
python tests/test_mcp_compat_runtime.py --host $hostPath
python tests/test_mcp_compat_runtime.py --host $hostPath --python-sdk $sdkDir
python tests/test_mcp_quick_runtime.py --host $hostPath --browser $chromePath
python tests/test_mcp_reliability_runtime.py --host $hostPath
python tests/test_mcp_oauth_runtime.py --host $hostPath
python tests/test_mcp_runtime.py --host $hostPath
python tests/test_mcp_contract.py
node --test tests/test_mcp*.mjs tests/test_frontend_i18n.mjs
```

Maintain the MCP implementation in XRT under extlibs/xwork. Commit and sync
the XRT revision into XS, then run `python tools/native/refresh_agent_sdk.py`
and rebuild the native hosts. See the [SDK update procedure](../tools/dependencies/README.md).

## Browser authorization

Streamable HTTP servers can set `oauth: true` or an object with `enabled`,
`client_id`, `client_metadata_url`, `client_secret_ref`, `scope`,
`resource_metadata_url`, `authorization_server`, `redirect_uri`, and `auth_method`.
Only `none`, `client_secret_basic`, and `client_secret_post` are supported.
A static Authorization header cannot be combined with OAuth. Stdio credentials
continue to use environment references.

Settings > MCP > Authorize discovers protected-resource/authorization metadata,
requires S256 PKCE, and prepares an explicit browser action on the owning device.
Pre-registered clients and metadata URLs are supported, with dynamic registration
as fallback. Default callbacks use the current loopback app port; a configured
redirect URI must have been registered with the provider. Android uses its local
server callback. Pending PKCE material survives restart for ten minutes.

OAuth requires the host's native credential protection. The pinned Windows and
Android hosts provide it; the current Linux hosts do not. On unsupported hosts,
status reports `available: false` and `state: unsupported`, and starting login
returns `credential_protection_unavailable` before discovery or token exchange.
The UI disables login and browser actions. No plaintext fallback is used.

Credentials/tokens are sealed by the native platform credential service under
`data/mcp/oauth`; they never enter configuration exports, browser storage, or
status responses. A missing token expiry remains unknown. Refresh preserves an
omitted refresh token and retains saved credentials on transient errors. An
authenticated HTTP 401 permits one refresh/retry; transport errors never replay a
tool request. Forget removes local credentials first, disconnects the MCP session,
and attempts advertised provider revocation in the background. Revocation failure
does not restore local credentials.

Reference: https://modelcontextprotocol.io/specification/2025-11-25/basic/authorization

## Resources and prompts

`mcp_read` exposes only resources/list, resources/templates/list, resources/read,
prompts/list, prompts/get and completion/complete. It inherits the Agent's MCP
scope and external-service permission. Lists return nextCursor without automatically
walking unbounded pages. Server capabilities are checked before dispatch.

Settings > MCP > Resources, prompts and diagnostics opens the user-driven browser.
Templates display the URI template and accept a concrete URI. Prompt fields accept
string arguments. `/mcp server prompt {"argument":"value"}` expands a prompt into
the composer for review; a matching project definition shadows the personal server.
The full result is bounded, asynchronous, cancellable and kept in recent operation
memory. Binary blocks are not automatically fetched by URI. Agent tool results
persist full typed JSON through the normal artifact store when enabled, forward
one supported image to the model, and exclude binary data from text previews.

## Client requests and progress

The 2025-11-25 client advertises roots and form elicitation. Both stdio and
Streamable HTTP dispatch ping, roots/list and elicitation/create while an outgoing
request is active. HTTP SSE bytes are consumed on the ordinary request thread;
network callbacks only copy bounded chunks. A server request may reuse the
numeric ID of the outgoing client request without being mistaken for its result.

Roots contain only the active operation's project directory. With no associated
Agent context (for example Settings connection tests), the list is empty. Roots
are advisory context, not a filesystem permission grant. Form requests use the
current conversation's ask entry: users explicitly answer a JSON object or
decline/cancel. Primitive types, required keys, enum and numeric/string bounds
are checked; unsupported input or no active user-question tool produces cancel.
URL elicitation, sampling and task execution are not advertised or executed.
Unknown client methods receive -32601 without failing the original call.

Legacy requests include an operation-local progress token. Only matching,
nondecreasing, finite progress is accepted; stale tokens are ignored. The
cold diagnostics endpoint can read progress even while the server is busy.
Resource-browser reads display it while waiting. Request bytes, SSE frames,
client requests, waiters and deadlines remain bounded. HTTP cancellation/timeout
closes the active call; a completed write is never replayed as a network retry.

## Directory programs and writable data

Directory MCP programs use `data/mcp/runtime/<connection-id>` as their default
working directory (including `working_directory: "."`). Read distributed assets
relative to `MDO_EXTENSION_ROOT`, and write connection state relative to
`MDO_EXTENSION_DATA`. An explicit directory such as `{$path}` can still be used
when a program requires it; the program must then keep generated files out of
its published directory.

The host supplies and reserves `MDO_EXTENSION_ROOT`, `MDO_EXTENSION_ID`,
`MDO_EXTENSION_DIGEST`, `MDO_EXTENSION_DATA`, `PYTHONPYCACHEPREFIX`,
`XDG_CACHE_HOME`, `XDG_DATA_HOME`, `TMPDIR`, `TMP` and `TEMP`. Python caches are
scoped to the approved directory digest, outside the distributed files. The
entire published directory remains subject to integrity/approval checks; cache
files are not simply exempted from verification. Preview does not create a
runtime directory or start a program. Private connection data remains local and
is not included in ZIP exports or removed with the published extension files.
## Model capability discovery

Enabled, in-scope MCP services are described in the Agent's dynamic
`mcp.instructions` context source. It includes connection/discovery state,
the exact server ID, compact service metadata and at most 4 KiB of cached
server instructions per service. Summaries are bounded; `tools({})` remains
the complete discovery entry point. No credential values are included.

This source is enabled by default when the role has the MCP discovery tool
and refreshes on model requests. Configurable/C Agents can override or disable
it through the existing context-source API, including
`"context": {"mcp.instructions": false}`. Recovered legacy conversations keep
their pinned base context and receive a replaceable live capability block;
restarting does not append repeated copies or rewrite user/assistant history.

At an idle main-Agent boundary, the host can warm up tool schemas referenced
as backtick identifiers in cached server instructions. This is generic to MCP,
with no Computer Use executable/name special case. Automatic warmup has four
MCP tool slots and a 24 KiB schema/description budget; existing explicit loads
are retained and count toward the automatic budget. Unavailable or oversized
entry points remain available through ordinary `tools` and `load` calls.
Warmup never executes a remote tool, opens an authorization flow, grants
permissions or bypasses role, project, directory approval or server allow/deny
rules. Ordinary tool approval still applies to every actual invocation.

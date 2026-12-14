import assert from "node:assert/strict";
import test from "node:test";
import { mcpConnectionDraft as draft, parseMcpConnectionImport as parse } from "../app/web/js/features/settings/mcp-quick-config.js";
import { parseMcpEnv, splitMcpCommand } from "../app/web/js/features/settings/mcp-import.js";

test("single command preserves literal paths and empty arguments", () => {
  const [entry] = parse('"C:\\Node Path\\node.exe" "D:\\server app\\index.js" --flag ""');
  assert.deepEqual(entry.source, {command:"C:\\Node Path\\node.exe",args:["D:\\server app\\index.js","--flag",""]});
  assert.equal(draft("",entry.source,"local").values["argument-3"], "");
  for (const cmd of ["npx foo && echo", "uvx a\npwd", "bad 'quote", "node $(echo)"]) assert.throws(() => splitMcpCommand(cmd));
});

test("JSONC inputs and selected env file are explicit and kept private", () => {
  const [entry] = parse('// comment\n{"inputs":[],"servers":{"foo":{"command":"node","cwd":"$'+'{workspaceFolder}","envFile":"a.env","env":{"A":"$'+'{input:val}"},},},}');
  assert.throws(() => draft("foo",entry.source,"local"));
  const d = draft("foo",entry.source,"local",{workspaceFolder:"D:\\Foo",val:"test-value"},parseMcpEnv("A=old\nexport B='a b'\n"));
  assert.deepEqual(d.secrets,{"env-1":"test-value","env-2":"a b"});
  assert.equal(d.values["working-directory"],"D:\\Foo");
  assert(!JSON.stringify(d.template).includes("test-value"));
});

test("Codex TOML handles named tables, arrays, time units and header bindings", () => {
  const entries = parse('[mcp_servers."one.dev"]\nurl="https://local.invalid/mcp#bad"\n[mcp_servers.two]\nurl = "https://mcp.invalid/mcp"\nbearer_token_env_var="KEY"\ntool_timeout_sec = 120\nstartup_timeout_sec=1.5\nenabled_tools=["a",\n"b",]\ndisabled_tools=["z"]\n[mcp_servers.two.http_headers]\n"X-Group" = "demo"');
  assert.equal(entries.length,2);
  assert.throws(() => draft("",entries[0].source,"local"));
  assert.throws(() => draft("",entries[1].source,"local"));
  const d = draft("",entries[1].source,"local",{KEY:"local-test"});
  const c = d.template.variants[0].config;
  assert.equal(c.startup_timeout_ms,1500);
  assert.equal(c.request_timeout_ms,120000);
  assert.equal(d.secrets["header-2"], "Bearer local-test");
  assert.deepEqual(c.tools,{allow:["a","b"],deny:["z"]});
});

test("rejects ambiguous fields, duplicate headers and oversized imports", () => {
  for (const source of [{command:"foo",args:Array(257).fill("")},{url:"https://local.invalid",headers:{Foo:"a",foo:"b"}},{command:"foo",enabled_tools:[]},{command:"foo",unknown:true}])
    assert.throws(() => draft("",source,"test"));
  for (const text of ['{"bad":}',"[mcp_servers.a]\nurl=1\nurl=2","[mcp_servers.__proto__]\ncommand='a'","x".repeat(131073)]) assert.throws(() => parse(text));
  assert.equal(draft("", {command:"foo",args:Array(256).fill("arg")}, "local").template.inputs.length,257);
});

test("private IPv4 requires UI opt-in and never adds credentials", () => {
  const make = source => draft("test",source,"test",{},undefined,true);
  for (const host of ["10.0.0.1","172.16.1.2","172.31.255.1","192.168.2.1"]) {
    const url = "http://"+host+":8080/mcp";
    assert.throws(() => draft("", {url},"test"));
    const config = make({url}).template.variants[0].config;
    assert.equal(config.transport.type,"lan-http");
    assert.deepEqual(config.transport.headers,[]);
    assert.equal(config.oauth,undefined);
    assert.throws(() => make({url,headers:{Authorization:"x"}}));
    assert.throws(() => make({url,oauth:true}));
  }
  for (const host of ["10.0.1","010.0.0.1","172.32.0.1","169.254.1.1","localhost","external.invalid","10.1.2.3/?secret=1"])
    assert.throws(() => make({url:"http://"+host}));
  assert.throws(() => draft("",{url:"http://10.0.0.1",allowLan:true},"test"));
});

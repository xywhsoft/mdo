import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";
import { newRole, roleAdvanced, parseRoleAdvanced, roleProgramTemplate, openRolePlan } from "../app/web/js/features/settings/agent-authoring.js";
import { editPrompt, promptFields } from "../app/web/js/features/settings/extension-formats.js";
import { TestElement, testDocument, descendants } from "./helpers/extension-dom.mjs";

test("role form preserves JSON configuration and explicit empty tool selection",()=>{
  for(const kind of ["agents","subagents"]){
    const doc=promptFields(newRole(kind));assert.equal(doc.schema,"mdo.agent.v1");assert.equal(doc.tools,"inherit");
    assert.equal(doc.mode,kind === "agents"?"primary":"subagent");
  }
  const source=JSON.stringify({schema:"mdo.agent.v1",name:"A",tools:[],context:{"memory.global":false},runtime:{max_turns:9},custom_metadata:{author:"creator"},prompt:"P"});
  assert.deepEqual(roleAdvanced(source),{context:{"memory.global":false},runtime:{max_turns:9}});
  const changed=JSON.parse(editPrompt(source,{name:"B",runtime:undefined,prompt:"Other"}));
  assert.deepEqual(changed.tools,[]);assert.equal(changed.runtime,undefined);assert.deepEqual(changed.custom_metadata,{author:"creator"});
  assert.deepEqual(parseRoleAdvanced('{"skills":[],"mcp_servers":[]}'),{skills:[],mcp_servers:[]});
  assert.throws(()=>parseRoleAdvanced('{"runtim":{}}'));assert.throws(()=>parseRoleAdvanced('[]'));
  for(const kind of ["agents","subagents"]){const text=roleProgramTemplate(kind,"sample");assert(text.includes("MDO_AGENT_MODULE(Role)"));assert(text.includes(`${kind === "agents"?"agent":"subagent"}.sample`));}
});

test("role inspector displays source diagnostics in a shared window without saving or executing code",async t=>{
  const previous={document:globalThis.document,window:globalThis.window};
  globalThis.document=Object.assign(new EventTarget(),testDocument());globalThis.window=new EventTarget();
  t.after(()=>Object.assign(globalThis,previous));
  const calls=[];t.mock.method(globalThis,"fetch",async(url,options)=>{
    calls.push({url,method:options.method,body:JSON.parse(options.body)});
    return Response.json({ok:true,data:{system_prompt:"System fixture",user_context:"User fixture",sources:[{id:"system",enabled:true,role:"system",order:0,text:"System fixture",truncated:false}]}});
  });
  await openRolePlan({kind:"subagents",id:"sample",content:newRole("subagents"),owner:document.body});
  const dialog=document.body.querySelector("dialog");assert(dialog.classList.contains("mdo-layer"));
  assert(dialog.textContent.includes("System fixture"));assert(dialog.textContent.includes("不运行 C 回调"));
  assert.equal(calls[0].method,"POST");assert.equal(calls[0].url,"/api/v1/extensions/subagents/sample/plan");
  assert.equal(calls.length,1);
  descendants(dialog).find(node=>node.tagName === "BUTTON"&&node.textContent === "关闭").click();
  await openRolePlan({kind:"subagents",id:"sample",content:newRole("subagents"),owner:document.body,project:"workspace 1"});
  assert.equal(calls[1].url,"/api/v1/extensions/subagents/sample/plan?project=workspace%201");
  const scoped=document.body.querySelector("dialog");descendants(scoped).find(node=>node.tagName === "BUTTON"&&node.textContent === "关闭").click();
});

test("editing the bundled general assistant keeps its typed ID and saves the model in its directory", async t => {
  const home = new URL("../app/default-home/subagents/general/", import.meta.url);
  const manifest = JSON.parse(await readFile(new URL("extension.json", home), "utf8"));
  let text = await readFile(new URL("agent.md", home), "utf8");
  const initial = promptFields(text);
  const item = { ...manifest, manifest, directory_id: "general", source: "builtin", editable: true,
    valid: true, enabled: true, revision: "original" };
  const previous = { document: globalThis.document, window: globalThis.window };
  globalThis.document = Object.assign(new EventTarget(), testDocument());
  globalThis.window = new EventTarget();
  const root = new TestElement("div");
  document.body.append(root);
  document.querySelector = selector => selector === '[data-extension-manager="subagents"]' ? root : null;
  const base = "/api/v1/extensions/subagents";
  const writes = [];
  t.mock.method(globalThis, "fetch", async (url, options) => {
    let data = { items: [] };
    if (url.startsWith(base + "?")) data = { items: [item] };
    if (url === base + "/subagent%3Ageneral") data = item;
    if (url === base + "/subagent%3Ageneral/file?path=agent.md") data = { text };
    if (options.method === "PUT") {
      const body = JSON.parse(options.body);
      writes.push({ url, body });
      text = body.edits.find(file => file.path === manifest.entry).text;
    }
    return Response.json({ ok: true, data });
  });
  const { createExtensionPanels } = await import("../app/web/js/features/settings/extension-panels.js");
  const panel = createExtensionPanels();
  t.after(() => { panel.destroy(); Object.assign(globalThis, previous); });
  const flush = () => new Promise(resolve => setImmediate(resolve));
  const click = (parent, label) => descendants(parent).find(n => n.tagName === "BUTTON" && n.textContent === label).click();
  panel.selectSection("subagents");
  await flush();
  click(root, "编辑");
  await flush();
  const dialog = document.body.querySelector("dialog");
  const directory = dialog.querySelector('[name="extension_id"]');
  assert.equal(directory.value, item.directory_id);
  assert.equal(directory.disabled, true);
  const model = dialog.querySelector('[name="model"]');
  assert.equal(model.value, "inherit");
  model.value = "qa-editor-model";
  click(dialog, "保存");
  await flush();
  assert.equal(writes.length, 1);
  assert.equal(writes[0].url, base + "/general");
  assert.equal(writes[0].body.expected_revision, item.revision);
  assert.deepEqual(writes[0].body.manifest, manifest);
  const updated = promptFields(text);
  for (const key of ["prompt", "tools", "permission_profile", "context", "runtime"])
    assert.deepEqual(updated[key], initial[key], key);
  click(root, "编辑");
  await flush();
  assert.equal(document.body.querySelector("dialog").querySelector('[name="model"]').value, "qa-editor-model");
});

test("both role editors save explicit no-tools and expose identical C/configuration controls",async t=>{
  const previous={document:globalThis.document,window:globalThis.window};
  globalThis.document=Object.assign(new EventTarget(),testDocument());globalThis.window=new EventTarget();window.confirm=()=>true;
  const roots=new Map(["agents","subagents"].map(kind=>[kind,new TestElement("div")]));
  for(const root of roots.values())document.body.append(root);
  document.querySelector=selector=>roots.get(selector.match(/data-extension-manager="([^"]+)"/)?.[1])||null;
  const writes=[];t.mock.method(globalThis,"fetch",async(url,options)=>{
    if(options.method==="PUT")writes.push({url,body:JSON.parse(options.body)});
    return Response.json({ok:true,data:{items:url==="/api/v1/tools" ? [
      {id:"read",source:"builtin",availability:"available"},
      {id:"local.echo",source:"manual",availability:"available"},
      {id:"store.echo",source:"store",availability:"available"},
    ] : []}});
  });
  const {createExtensionPanels}=await import("../app/web/js/features/settings/extension-panels.js");
  const panel=createExtensionPanels();t.after(()=>{panel.destroy();Object.assign(globalThis,previous);});
  const flush=()=>new Promise(resolve=>setImmediate(resolve));
  const button=(root,text)=>descendants(root).find(n=>n.tagName==="BUTTON"&&n.textContent===text);
  for(const kind of ["agents","subagents"]){
    panel.selectSection(kind);await flush();button(roots.get(kind),"新建").click();await flush();
    const dialog=document.body.querySelector("dialog"),form=dialog.querySelector("form");
    dialog.querySelector("input").value=`config-${kind}`;
    for(const control of form.elements){if(control.name==="name"||control.name==="description")control.value="Role fixture";}
    assert(form.elements.find(n=>n.name==="code"));assert(form.elements.find(n=>n.name==="role_options"));
    assert.deepEqual(dialog.querySelectorAll(".agent-tool-option").map(row=>row.querySelector("input").value),
      ["read","local.echo","store.echo"],"both role pickers must include bundled, manual and store extensions");
    const inherit=dialog.querySelector("fieldset").querySelector("input");inherit.checked=false;inherit.dispatchEvent(new Event("change"));
    button(dialog,"保存").click();await flush();
    assert.equal(writes.at(-1).url,`/api/v1/extensions/${kind}/config-${kind}`);
    assert.deepEqual(promptFields(writes.at(-1).body.edits.find(file=>file.path==="agent.md").text).tools,[]);
    assert.equal(document.body.querySelector("dialog"),null);
  }
});


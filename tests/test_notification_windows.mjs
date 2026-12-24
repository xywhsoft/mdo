import assert from "node:assert/strict";
import test from "node:test";
import { readFileSync } from "node:fs";
import { TestElement, testDocument } from "./helpers/extension-dom.mjs";
import { createNoticePreferences } from "../app/web/js/features/notifications/preferences.js";

const flush = () => new Promise(resolve => setImmediate(resolve));
const runtime = "a".repeat(32), nextRuntime = "b".repeat(32);
const storage = () => { const values = new Map(); return {getItem:key=>values.get(key),setItem:(key,value)=>values.set(key,value)}; };
test("later lasts for the native run across reloads, resets on restart/revision, and is isolated by target", () => {
  const store = storage(), notice = { id:"message", revision:1 }, choices = createNoticePreferences(store);
  choices.record("local", runtime, notice, true);
  const reloaded = createNoticePreferences(store);
  reloaded.forRun("local", undefined);
  assert.equal(reloaded.forRun("local", runtime).message.hidden, 1, "Initial empty render must not discard the saved runtime");
  assert.equal(choices.forRun("remote", runtime).message, undefined);
  assert.equal(createNoticePreferences(store).forRun("local", nextRuntime).message, undefined);
  choices.record("local", runtime, {...notice,persistent:true}, true);
  assert.equal(choices.forRun("local", runtime).message.hidden, undefined);
  choices.record("local", runtime, {id:"__proto__",revision:2}, true);
  assert.equal(Object.getPrototypeOf(choices.forRun("local", runtime)), Object.prototype);
  const fallback = createNoticePreferences({getItem(){throw Error("denied");},setItem(){throw Error("denied");}});
  fallback.record("local", undefined, notice, true); assert.equal(fallback.forRun("local").message.hidden,1);
});

let serial=0;
async function fixture(t) {
  const previous = { document:globalThis.document, window:globalThis.window, sessionStorage:globalThis.sessionStorage };
  const doc=Object.assign(new EventTarget(),testDocument()),win=new EventTarget();
  Object.assign(globalThis,{document:doc,window:win,sessionStorage:storage()});win.innerWidth=1280;win.innerHeight=720;
  doc.createElementNS=(_,tag)=>new TestElement(tag);
  const host=new TestElement("div"),tools=new TestElement("div");doc.body.append(host,tools);
  doc.querySelectorAll=selector=>selector==="[data-notifications-open]"?[host]:doc.body.querySelectorAll(selector);
  doc.querySelector=selector=>selector==="[data-settings-toolpacks]"?tools:selector==="dialog[open]"?doc.body.querySelectorAll("dialog").find(d=>d.open):doc.body.querySelector(selector);
  let state={selected:null,connected:true}; const listeners=new Set(),calls=[];
  const model={distribution:{notification_session:runtime,platform:"windows-x86_64",build_id:30000142,notices:[
    {id:"admin",revision:1,title:"Admin notice",body:"<script>literal</script>\nSecond line",icon:"message",persistent:true,action:"update"},
    ...Array.from({length:4},(_,i)=>({id:`extra-${i}`,revision:1,title:`Notice ${i}`,body:`Body ${i}`}))]},
    update:{enabled:true,available:true,status:"available",sha256:"hash",notes:"Update notes"},account:{state:"signed_out"},diagnostics:{items:[]}};
  const stubs={api:{get:async path=>({data:path==="/distribution"?model.distribution:path==="/update"?model.update:path==="/account"?model.account:path==="/diagnostics"?model.diagnostics:{platform:"windows-x86_64",tasks:[]}})},
    targetState:()=>state,subscribeTarget:fn=>{listeners.add(fn);fn(state);return()=>listeners.delete(fn);},
    createExternalToolsPanel:()=>({render(){},reset(){},destroy(){}}),createToolPanel:()=>({render(){}})};
  globalThis.__noticeWindows=stubs;
  const url=new URL("../app/web/js/features/notifications/center.js",import.meta.url);
  let source=readFileSync(url,"utf8");
  for(const [line,replacement] of [
    ['import { api } from "../../api/client.js";',"const {api}=globalThis.__noticeWindows;"],
    ['import { targetState, subscribeTarget } from "../../api/target.js";',"const {targetState,subscribeTarget}=globalThis.__noticeWindows;"],
    ['import { createExternalToolsPanel } from "./external-tools.js";',"const {createExternalToolsPanel}=globalThis.__noticeWindows;"],
    ['import { createToolPanel } from "./tool-panel.js";',"const {createToolPanel}=globalThis.__noticeWindows;"]])source=source.replace(line,replacement);
  source=source.replace(/from "(\.[^"]+)"/g,(_,relative)=>`from ${JSON.stringify(new URL(relative,url).href)}`);
  const module=await import("data:text/javascript;base64,"+Buffer.from(source+`\n// ${++serial}`).toString("base64"));
  const center=module.createNotificationCenter({updatePanel:{open(){calls.push("update");}},openAccount(){calls.push("account");},navigation:{get:()=>({view:"workspace"}),subscribe:()=>()=>{},openSettings:page=>calls.push(page)}});
  t.after(()=>{center.destroy();Object.assign(globalThis,previous);delete globalThis.__noticeWindows;});await flush();
  return {doc,host,model,calls,center,stubs,switchTarget(selected){state={selected,connected:true};for(const fn of listeners)fn(state);}};
}
test("all indicators directly open their target, with no notification list or intermediate update page",async t=>{
  const env=await fixture(t),buttons=env.host.children;
  assert.equal(buttons.length,7);assert(!buttons.some(b=>b.dataset.noticeId==="all-notifications"));
  buttons.find(b=>b.dataset.noticeId==="app-update").click();assert.deepEqual(env.calls,["update"]);assert(!env.doc.body.querySelector("dialog"));
  buttons.find(b=>b.dataset.noticeId==="account-guide").click();assert.deepEqual(env.calls,["update","account"]);
  buttons.find(b=>b.dataset.noticeId==="admin").click();const dialog=env.doc.body.querySelector("dialog");
  assert.equal(dialog.id,"notice-content-dialog");assert(dialog.classList.contains("mdo-layer"));assert(dialog.textContent.includes("<script>literal</script>"));assert(!dialog.querySelector("script"));
  assert.equal(env.calls.length,2,"Server-controlled action must not redirect away from the notice content");
  assert.equal(dialog.querySelector(".mdo-layer-footer").children.length,2);
  dialog.querySelector(".mdo-layer-footer").firstChild.click();await flush();assert(!env.doc.body.querySelector("dialog"));
  await env.center.refresh();assert(!env.host.children.some(b=>b.dataset.noticeId==="admin"));
  env.model.distribution={...env.model.distribution,notification_session:nextRuntime};await env.center.refresh();
  assert(env.host.children.some(b=>b.dataset.noticeId==="admin"));assert(env.host.children.some(b=>b.dataset.noticeId==="app-update"));
});
test("closing a notice preserves its indicator; target/run changes dispose the window and invalidate old buttons",async t=>{
  const env=await fixture(t);const open=()=>env.host.children.find(b=>b.dataset.noticeId==="admin").click();
  open();env.doc.body.querySelector("dialog").querySelector(".mdo-layer-controls").lastChild.click();assert(env.host.children.some(b=>b.dataset.noticeId==="admin"));
  open();const old=env.doc.body.querySelector("dialog").querySelector(".mdo-layer-footer").firstChild;
  env.switchTarget({id:"remote",owner:"7"});await flush();assert(!env.doc.body.querySelector("dialog"));old.click();await env.center.refresh();
  assert(env.host.children.some(b=>b.dataset.noticeId==="admin"));
  open();env.model.distribution={...env.model.distribution,notification_session:nextRuntime};await env.center.refresh();assert(!env.doc.body.querySelector("dialog"));
});

test("late update policy from the previous target cannot block the new target or revive its window",async t=>{
  const env=await fixture(t),url=new URL("../app/web/js/features/update/update-panel.js",import.meta.url);
  const original=readFileSync(url,"utf8");
  let source=original.replace(/import (\{[^}]+\}) from "\.\.\/\.\.\/api\/target\.js";/, "const $1=globalThis.__noticeWindows;");
  assert.notEqual(source, original, "The update panel must use the simulated target in this test");
  source=source.replace(/from "(\.[^"]+)"/g,(_,relative)=>`from ${JSON.stringify(new URL(relative,url).href)}`);
  const module=await import("data:text/javascript;base64,"+Buffer.from(source+`\n// ${++serial}`).toString("base64"));
  const root=new TestElement("section");for(const key of ["status","notes"]){const n=new TestElement("p");n.setAttribute(`data-update-${key}`,"");root.append(n);}env.doc.body.append(root);
  let first=true,resolve;const old=new Promise(done=>{resolve=done;});
  const panel=module.createUpdatePanel({root,transport:{get:()=>first?(first=false,old):Promise.resolve({data:{enabled:true,status:"current",available:false,blocked:false}})}});
  try {
    panel.open();env.switchTarget({id:"remote",owner:"7"});assert(!env.doc.body.querySelector("dialog"));
    resolve({data:{enabled:true,status:"available",available:true,blocked:true}});await flush();await flush();
    assert(!env.doc.body.querySelector("dialog"));panel.open();const dialog=env.doc.body.querySelector("dialog");
    assert.equal(dialog.dataset.required,"false");assert(dialog.querySelector("[data-update-action=download]").hidden);
  } finally {panel.destroy();}
});

test("one warning window shows all current issues, keeps the footer fixed and clears resolved rows",async t=>{
  const env=await fixture(t);
  env.model.diagnostics.items=[{domain:"knowledge",code:"invalid_metadata",subject_id:"reference",path:"knowledge/reference/knowledge.json",message:"Bad metadata"},{domain:"mcp",stage:"parse",subject_id:"server",path:"mcp/server.json",message:"<script>literal warning</script>"}];
  env.model.distribution.notices.push({id:"online-warning",revision:1,title:"Platform warning",body:"Online body",icon:"warning"});
  await env.center.refresh();assert.equal(env.host.children.filter(b=>b.dataset.tone==="warning").length,1);
  const opener=env.host.children.find(b=>b.dataset.noticeId==="system-warnings");assert.equal(opener.getAttribute("aria-controls"),"warning-details-dialog");opener.click();
  const dialog=env.doc.body.querySelector("dialog"),body=dialog.querySelector(".mdo-layer-body"),footer=dialog.querySelector(".mdo-layer-footer");
  assert.equal(dialog.id,"warning-details-dialog");assert.equal(dialog.querySelectorAll(".warning-entry").length,3);assert.equal(footer.children.length,2);assert(!body.contains(footer));
  assert(dialog.textContent.includes("knowledge/reference/knowledge.json"));assert(dialog.textContent.includes("<script>literal warning</script>"));assert(!dialog.querySelector("script"));
  await env.center.refresh();assert.equal(body,dialog.querySelector(".mdo-layer-body"));assert.equal(dialog.querySelectorAll(".warning-entry").length,3);
  dialog.querySelector("[data-warning-action=later]").click();assert.equal(dialog.querySelectorAll(".warning-entry").length,2);
  env.model.diagnostics.items=[];await env.center.refresh();assert(!env.doc.body.querySelector("dialog"));assert(!env.host.children.some(b=>b.dataset.noticeId==="system-warnings"));
});

test("failed checks keep the previous warning; target changes reject late checks and old window actions",async t=>{
  const env=await fixture(t),issue={domain:"knowledge",code:"root_not_directory",path:"knowledge",message:"Root conflict"};
  env.model.diagnostics.items=[issue];await env.center.refresh();env.host.children.find(b=>b.dataset.noticeId==="system-warnings").click();
  const original=env.stubs.api.get;env.stubs.api.get=path=>path==="/diagnostics"?Promise.reject(Error("offline")):original(path);
  assert.equal(await env.center.refresh(),false);assert.equal(env.doc.body.querySelectorAll(".warning-entry").length,2);
  let resolve;const late=new Promise(done=>resolve=done);env.stubs.api.get=path=>path==="/diagnostics"?late:original(path);
  const oldButton=env.doc.body.querySelector("dialog").querySelector(".mdo-layer-footer").firstChild;oldButton.click();
  env.switchTarget({id:"remote",owner:"9"});env.model.diagnostics.items=[];env.stubs.api.get=original;resolve({data:{items:[issue]}});await flush();await flush();
  assert(!env.doc.body.querySelector("dialog"));assert(!env.host.children.some(b=>b.dataset.noticeId==="system-warnings"));oldButton.click();await flush();assert(!env.doc.body.querySelector("dialog"));
});

test("diagnostic warnings render and recheck without waiting for a slow update endpoint",async t=>{
  const env=await fixture(t),original=env.stubs.api.get;let release,diagnosticReads=0;
  const slow=new Promise(resolve=>{release=resolve;});
  env.model.diagnostics.items=[{domain:"storage",code:"restart_required",path:"home",message:"Restart needed",remedy:"Restart mdo"}];
  env.stubs.api.get=path=>{if(path==="/diagnostics")diagnosticReads++;return path==="/update"?slow:original(path);};
  const background=env.center.refresh();await flush();await flush();
  const warning=env.host.children.find(button=>button.dataset.noticeId==="system-warnings");assert(warning);
  warning.click();const dialog=env.doc.body.querySelector("dialog");
  assert(dialog.textContent.includes("Restart needed"));
  assert.equal(dialog.querySelectorAll("[data-warning-action=settings]").length,0);
  env.model.diagnostics.items=[];dialog.querySelector(".mdo-layer-footer").firstChild.click();
  await flush();await flush();assert.equal(diagnosticReads,2);
  assert(!env.host.children.some(button=>button.dataset.noticeId==="system-warnings"));
  release({data:env.model.update});await background;
});

test("a malformed diagnostic response preserves previous warnings and shows check failure",async t=>{
  const env=await fixture(t),original=env.stubs.api.get;
  env.model.diagnostics.items=[{domain:"sessions",path:"sessions/bad/meta.json",message:"Invalid metadata"}];
  await env.center.refresh();env.stubs.api.get=path=>path==="/diagnostics"?Promise.resolve({data:{items:{}}}):original(path);
  assert.equal(await env.center.refresh(),false);
  env.host.children.find(button=>button.dataset.noticeId==="system-warnings").click();
  assert.equal(env.doc.body.querySelectorAll(".warning-entry").length,2);
  assert(env.doc.body.querySelector("dialog").textContent.includes("Invalid metadata"));
});

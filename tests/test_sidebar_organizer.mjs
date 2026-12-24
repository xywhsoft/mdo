import assert from "node:assert/strict";
import test from "node:test";
import { readFileSync } from "node:fs";
import { TestElement, testDocument } from "./helpers/extension-dom.mjs";
import { createSidebarOrganizer } from "../app/web/js/features/sessions/sidebar-organizer.js";
import { emptySidebarLayout } from "../app/web/js/features/sessions/sidebar-layout.js";
import { loadLocale, t as text } from "../app/web/js/i18n.js";

const originalFetch=globalThis.fetch;
globalThis.fetch=async path=>Response.json(JSON.parse(readFileSync(new URL(`../app/web${path}`,import.meta.url),"utf8")));
await loadLocale("en-US");globalThis.fetch=originalFetch;
const flush=()=>new Promise(resolve=>setImmediate(resolve));
function fixture(t) {
  const previous={document:globalThis.document,window:globalThis.window};
  const doc=Object.assign(new EventTarget(),testDocument());globalThis.document=doc;globalThis.window=new EventTarget();
  const container=new TestElement("div"),opener=new TestElement("button");opener.setAttribute("data-sidebar-focus","list-options");container.append(opener);doc.body.append(container);opener.focus();
  const model={value:emptySidebarLayout(),writable:true,writes:0,failure:null,gate:null,afterSave(){}};
  const store={get:()=>model.value,writable:()=>model.writable,update:async change=>{
    model.writes++;if(model.failure)throw model.failure;const next=change(structuredClone(model.value));
    if(model.gate)await model.gate;model.value={...next,revision:model.value.revision+1};model.afterSave();return true;
  }};
  const organizer=createSidebarOrganizer({container,store,render(){}});
  t.after(()=>{organizer.destroy();Object.assign(globalThis,previous);});
  const dialog=()=>doc.body.querySelector("dialog");
  const submit=()=>dialog().querySelector("form").dispatchEvent(new Event("submit",{cancelable:true}));
  return {doc,container,opener,model,organizer,dialog,submit};
}
test("layout reset uses shared chrome and restores the replaced sidebar entry",async t=>{
  const e=fixture(t);Object.assign(e.model.value,{view:"timeline",project_sort:"recent",placements:[{key:"p:alpha",group:""}],collapsed:["project:beta"]});
  e.organizer.reset();const dialog=e.dialog(),form=dialog.querySelector("form");
  assert(dialog.classList.contains("mdo-layer"));assert(dialog.classList.contains("sidebar-organizer-dialog"));assert.equal(dialog.style.width,"28rem");
  assert.equal(document.activeElement,dialog.querySelector(".mdo-layer-footer").firstChild);
  assert.equal(dialog.querySelector(".mdo-layer-footer").lastChild.getAttribute("form"),form.id);
  assert(!form.contains(dialog.querySelector(".mdo-layer-footer")));
  let replacement;
  e.model.afterSave=()=>{e.opener.remove();replacement=new TestElement("button");replacement.setAttribute("data-sidebar-focus","list-options");e.container.append(replacement);};
  e.submit();await flush();assert.equal(e.model.writes,1);assert.deepEqual(e.model.value,{...emptySidebarLayout(),revision:1});
  assert(!e.dialog());assert.equal(document.activeElement,replacement);
});
test("cancel writes nothing and failed or stale resets preserve the form",async t=>{
  const e=fixture(t);e.organizer.reset();e.dialog().querySelector(".mdo-layer-footer").firstChild.click();await flush();assert(!e.dialog());assert.equal(e.model.writes,0);
  e.organizer.reset();e.model.failure=Error("Fixture storage failure");e.submit();await flush();
  assert.equal(e.dialog().querySelector("[role=alert]").textContent,"Fixture storage failure");
  e.model.failure=null;e.model.value.revision++;e.submit();await flush();assert.equal(e.model.writes,1);assert.equal(e.dialog().querySelector("[role=alert]").textContent,text("sidebar.changed"));
});
test("saving rejects duplicate submit and Escape; owner disposal prevents a late save from closing the next window",async t=>{
  const e=fixture(t);let release;e.model.gate=new Promise(resolve=>{release=resolve;});e.organizer.reset();const old=e.dialog();e.submit();e.submit();
  assert.equal(e.model.writes,1);assert(old.querySelector(".mdo-layer-controls").lastChild.disabled);
  old.dispatchEvent(new Event("cancel",{cancelable:true}));await flush();assert.equal(e.dialog(),old);
  e.organizer.close();e.organizer.reset();const next=e.dialog();release();await flush();assert.equal(e.dialog(),next);
  old.querySelector("form").dispatchEvent(new Event("submit",{cancelable:true}));await flush();assert.equal(e.model.writes,1);
});

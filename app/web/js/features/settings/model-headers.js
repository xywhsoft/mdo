import { element } from "../../utils/dom.js";
import { t, uiMessage } from "../../i18n.js";

const label = id => uiMessage("modelHeaders." + id);
const variables = ["app.name","app.version","app.ua","app.platform","app.arch","session.id","request.id",
  "model.id","provider.id","protocol","credential.api_key"];
const protocols = [["openai-chat-completions","Chat Completions"],["openai-responses","Responses"],["anthropic-messages","Anthropic Messages"]];
const reserved = new Set("host content-length content-type accept connection transfer-encoding keep-alive te trailer upgrade expect proxy-authorization proxy-authenticate proxy-connection accept-encoding".split(" "));
const sensitive = name => /authorization|apikey|token|secret|cookie|password/i.test(name.replace(/[-_]/g,""));
const validName = name => /^[!#$%&'*+.^_`|~0-9A-Za-z-]{1,128}$/.test(name) && !reserved.has(name.toLowerCase());
const applies = (row, scope, protocol) => (!row.protocol || row.protocol === protocol) &&
  (!row.scope || row.scope === "all" || row.scope === scope);
const token = name => "${" + name + "}";

export function headerIssue(rows, index, model=false) {
  const row = rows[index], name = row.name.toLowerCase();
  if (!validName(row.name)) return "badName";
  if (rows.slice(0,index).some(r=>r.name.toLowerCase()===name &&
    (!r.protocol || !row.protocol || row.protocol===r.protocol) &&
    (!r.scope || !row.scope || r.scope==="all" || row.scope==="all" || r.scope===row.scope))) return "duplicate";
  if (row.enabled === false && !row.value && !row.secret_ref) return "";
  if (row.secret_ref !== undefined)
    return name!=="user-agent" && /^(env:.+|file:.+|vault:[a-f0-9]{64})$/.test(row.secret_ref) ? "" : "badRef";
  const value=row.value || "";
  if (!value || /[\x00-\x1f\x7f]/.test(value) || new TextEncoder().encode(value).length>4096) return "badValue";
  if (sensitive(name) && !value.includes(token("credential.api_key"))) return "useSecret";
  for (const part of value.split("${").slice(1)) {
    const key=part.split("}")[0];
    if (!part.includes("}") || !variables.includes(key) || (name==="user-agent" && !key.startsWith("app."))) return "badVariable";
    if (key==="model.id" && !model && row.scope!=="inference") return "modelOnly";
  }
  return "";
}

export function parseHeaderPaste(text) {
  let entries;
  if (text.trim().startsWith("{")) {
    const data=JSON.parse(text);
    entries=Object.entries(data);
  } else entries=text.split(/\r?\n/).filter(line=>line.trim()).map(line=>{
    const at=line.indexOf(":");
    if (at<1) throw Error("paste");
    return [line.slice(0,at),line.slice(at+1)];
  });
  if (!entries.length || entries.length>32) throw Error("paste");
  return entries.map(([raw,val])=>{
    const name=raw.trim();
    if (typeof val!=="string") throw Error("paste");
    const value=val.trim();
    return {name,...(/^(env|file|vault):/.test(value)?{secret_ref:value}:{value}),
      ...(value.includes(token("model.id"))?{scope:"inference"}:{})};
  });
}

export function previewHeaders(provider, model, scope, protocol) {
  // No vault lookup, API key, session identifier or user data enters the preview.
  const fields=new Map();
  const set=(name,value)=>fields.set(name.toLowerCase(),[name,value]);
  const ua=token("app.ua");
  set("User-Agent",ua);
  const anthropic=protocol==="anthropic-messages";
  if (anthropic) set("anthropic-version","2023-06-01");
  const mode=provider.auth_mode || "auto";
  if (mode==="api-key" || (mode==="auto" && anthropic)) set(provider.auth_header || "x-api-key","••••");
  else if (["auto","bearer"].includes(mode)) set("Authorization","Bearer ••••");
  for (const layer of [provider,scope==="inference" && model]) for (const row of layer?.headers || []) {
    if (!row.name || !applies(row,scope,protocol)) continue;
    if (row.enabled===false) {
      fields.delete(row.name.toLowerCase());
      if (row.name.toLowerCase()==="user-agent") set("User-Agent",ua);
    } else set(row.name, row.secret_ref || sensitive(row.name) ? "••••" :
      (row.value || "").replaceAll(token("credential.api_key"),"••••"));
  }
  return [...fields.values()].map(([name,value])=>name+": "+value).join("\n");
}

function input(value, placeholder="", maxLength=4096) {
  const node=element("input",{attrs:{type:"text",placeholder,maxLength,autocomplete:"off",spellcheck:"false",dir:"ltr"}});
  node.value=value || "";
  return node;
}
function select(options, value) {
  const node=element("select");
  for (const [key,text] of options) node.append(element("option",{text,attrs:{value:key}}));
  node.value=value || "";
  return node;
}
const field=(key,node)=>element("label",{className:"model-field"},[element("span",{text:label(key)}),node]);
function button(key,action) {
  const node=element("button",{text:label(key),className:"secondary-button",attrs:{type:"button"}});
  node.onclick=action;
  return node;
}

export function createModelHeadersEditor(initial,{model=false,provider=()=>({}),defaults={},onChange=()=>{}}={}) {
  const root=element("details",{className:"model-advanced model-http-headers"});
  const body=element("div",{className:"model-advanced-body"});
  root.append(element("summary",{text:label(model?"overrides":"title")}),body);
  let value, rows, auth, authName, url, list, warning, preview, scope, protocol, editors;
  function read() {
    const result={headers:rows.length?structuredClone(rows):undefined};
    if (!model) {
      result.models_url=url.value.trim()||undefined;
      result.auth_mode=auth.value==="auto"?undefined:auth.value;
      result.auth_header=auth.value==="api-key"?(authName.value.trim()||"x-api-key"):undefined;
    }
    return result;
  }
  function refresh() {
    const current=read();
    const parent=model?provider()||{}:current;
    preview.textContent=previewHeaders(parent,model?current:null,scope.value,protocol.value);
    if (!model) {
      authName.parentElement.hidden=auth.value!=="api-key";
      authName.disabled=auth.value!=="api-key";
      const name=current.auth_header;
      authName.setCustomValidity(!name || (validName(name) && !/^(user-agent|anthropic-version)$/i.test(name))?"":t("modelHeaders.badName"));
    }
    let first="";
    editors.forEach(({name,value},i)=>{
      const issue=headerIssue(rows,i,model), reason=issue?t("modelHeaders."+issue):"";
      const badName=["badName","duplicate"].includes(issue);
      name.setCustomValidity(badName?reason:"");
      value.setCustomValidity(badName?"":reason);
      if (!first) first=reason;
    });
    warning.textContent=first;
    warning.hidden=!first;
  }
  function changed(rebuild=false) {
    if (rebuild) renderRows();
    refresh();onChange(read());
    if (rebuild) root.dispatchEvent(new Event("input",{bubbles:true}));
  }
  function renderRows() {
    editors=[];list.replaceChildren();
    for (const [i,row] of rows.entries()) {
      const box=element("div",{className:"model-header-row"});
      const enabled=element("input",{attrs:{type:"checkbox"}});enabled.checked=row.enabled!==false;
      const name=input(row.name,"X-Example",128), ref="secret_ref" in row;
      const value=input(ref?row.secret_ref:row.value,ref?"env:MY_HEADER":"");
      const source=select([["value",label("template")],["secret_ref",label("reference")]],ref?"secret_ref":"value");
      const variable=select([["",label("insert")],...variables.map(key=>[key,token(key)])],"");
      const where=select([["all",label("all")],["inference",label("inference")],["discovery",label("discovery")]],row.scope||"all");
      const api=select([["",label("any")],...protocols],row.protocol);
      const sync=()=>{
        const key=source.value;
        variable.disabled=key!=="value";
        value.placeholder=key==="value"?"":"env:MY_HEADER";
        rows[i]={name:name.value.trim(),...(enabled.checked?{}:{enabled:false}),
          ...(value.value||enabled.checked?{[key]:key==="value"?value.value:value.value.trim()}:{}),
          ...(model?{scope:"inference"}:where.value==="all"?{}:{scope:where.value}),
          ...(api.value?{protocol:api.value}:{})};
        changed();
      };
      editors.push({name,value});variable.disabled=ref;
      name.oninput=value.oninput=sync;
      enabled.onchange=where.onchange=api.onchange=source.onchange=sync;
      variable.onchange=()=>{
        if (!variable.value) return;
        if (variable.value==="model.id") where.value="inference";
        value.setRangeText(token(variable.value),value.selectionStart,value.selectionEnd,"end");
        variable.value="";value.focus();sync();
      };
      const remove=button("remove",()=>{rows.splice(i,1);changed(true);});
      box.append(element("div",{className:"model-header-tools"},[
        element("label",{},[enabled,element("span",{text:label("enabled")})]),remove]),
        field("name",name),field("source",source),field("value",value),field("variable",variable));
      if (!model) box.append(field("scope",where));
      box.append(field("protocol",api));
      list.append(box);
    }
  }
  function reset(next) {
    value=structuredClone(next);rows=value.headers||[];
    body.replaceChildren();
    if (!model) {
      url=input(value.models_url,"https://example.com/v1/models",2048);url.type="url";
      auth=select([["auto",label("auto")],["bearer","Bearer"],["api-key","API Key"],["custom",label("custom")],["none",label("none")]],value.auth_mode||"auto");
      authName=input(value.auth_header,"x-api-key",128);
      auth.onchange=authName.oninput=url.oninput=()=>changed();
      body.append(field("auth",auth),field("authName",authName),field("url",url));
    }
    list=element("div",{className:"model-header-list"});renderRows();
    warning=element("p",{className:"model-parameter-warning",attrs:{role:"alert"}});
    const paste=element("details"), area=element("textarea",{attrs:{rows:4,dir:"ltr",autocomplete:"off",spellcheck:"false",maxLength:65536,placeholder:"X-Client: mdo"}});
    const failure=element("p",{attrs:{role:"alert"}});
    paste.append(element("summary",{text:label("paste")}),field("pasteHelp",area),failure,button("import",()=>{
      try {
        const appended=parseHeaderPaste(area.value), all=[...rows,...appended];
        if (all.length>32) throw Error("limit");
        for(let i=rows.length;i<all.length;i++) {
          const error=headerIssue(all,i,model);
          if(error){failure.textContent=t("modelHeaders."+error);return;}
        }
        rows=all;area.value="";failure.textContent="";paste.open=false;changed(true);
      } catch {failure.textContent=t("modelHeaders.invalidPaste");}
    }));
    const actions=element("div",{className:"supplier-actions"},[
      button("add",()=>{
        if(rows.length>=32){warning.hidden=false;warning.textContent=t("modelHeaders.limit");return;}
        rows.push({name:"",value:"",...(model?{scope:"inference"}:{})});changed(true);editors.at(-1).name.focus();
      }),
      button("restore",()=>{reset(defaults);changed(true);}),
    ]);
    scope=select([["inference",label("inference")],...(!model?[["discovery",label("discovery")]]:[])],"inference");
    protocol=select(protocols,value.default_protocol||protocols[0][0]);
    for (const control of [scope,protocol]) {
      control.onchange=event=>{event.stopPropagation();refresh();};
      control.oninput=event=>event.stopPropagation();
    }
    preview=element("pre",{attrs:{dir:"ltr"}});
    body.append(element("p",{text:label(model?"modelHelp":"help")}),list,warning,actions,paste,
      element("details",{},[element("summary",{text:label("preview")}),field("scope",scope),field("protocol",protocol),preview]));
    refresh();
  }
  reset(initial);
  return {element:root,read,reset,refresh};
}

import { setUiText as writeUiText, setUiAttribute as writeUiAttribute, uiMessage, t as uiText } from "../../i18n.js";

import { api } from "../../api/client.js";
import { targetState, subscribeTarget } from "../../api/target.js";
import { element, errorMessage, toast } from "../../utils/dom.js";
import { openLayer } from "../../components/layers.js";
import { mcpVariantInputs } from "./mcp-template.js";
import { createMcpContext } from "./mcp-context.js";
import { createMcpAuthorization } from "./mcp-authorization.js";
import { refreshMcp, disconnectMcp, setMcpEnabled } from "../../state/resources.js";
import { mcpActivationLabel, mcpActivationAction, mcpActivationDetails } from "./mcp-activation.js";

const target=()=>targetState().selected?.id||"local";
export function createMcpConnections(onChange=()=>{}) {
  let active=null;const context=createMcpContext(),authorization=createMcpAuthorization();
  const close=(force=false)=>{if(!active)return true;if(!force&&(active.busy||active.dirty&&!confirm(uiMessage("ui.mcpDirectoryConnections.discardUnsavedConnectionSettings", {}, "放弃未保存的连接配置？"))))return false;active.view.dispose();return true;};
  const stop=subscribeTarget(()=>{if(active?.target!==target())close(true);});
  async function open({item=null,templateId="",advanced=false}={}) {
    if(!close())return;const state={target:target(),busy:false,dirty:false,approval:null};
    const view=openLayer({title:uiMessage("ui.mcpDirectoryConnections.mcpConnections", {}, "MCP 连接"),icon:"globe",width:"56rem",height:"85%",beforeClose:()=>!state.busy&&(!state.dirty||confirm(uiMessage("ui.mcpDirectoryConnections.discardUnsavedConnectionSettings", {}, "放弃未保存的连接配置？"))),onClosed(){if(active===state)active=null;}});state.view=view;active=state;
    view.element.classList.add("extension-authoring");
    const live=()=>active===state&&!view.signal.aborted&&state.target===target(),options=()=>({signal:view.signal});
    const content=element("div"),message=element("p",{attrs:{role:"status"}});view.body.append(content,message);
    const lock=()=>{if(live())view.element.querySelectorAll("input,textarea,select,button").forEach(n=>n.disabled=state.busy||n.dataset.fixed==="true");};
    async function run(fn){if(state.busy||!live())return;state.busy=true;lock();try{await fn();}catch(e){if(live()&&e.name!=="AbortError")writeUiText(message, errorMessage(e));}finally{state.busy=false;lock();}}
    const button=(name,fn,primary=false)=>{const b=element("button",{text:name,className:primary?"primary-button":"secondary-button",attrs:{type:"button"}});b.addEventListener("click",()=>void run(fn));return b;};
    const dismiss=button(uiMessage("context.close", {}, "关闭"),()=>{state.busy=false;return view.close();});let templates=[],projects=[],knownConnections=[];
    const device=targetState().selected?.name||uiMessage("devices.local",{},"本机");
    let listing=false,timer;
    view.signal.addEventListener("abort",()=>clearTimeout(timer),{once:true});
    const refreshLater=()=>{
      clearTimeout(timer);
      if(listing&&live())timer=setTimeout(()=>{
        if(listing&&live()&&!state.busy&&!content.contains(document.activeElement))void run(list);
        else if(listing&&live())refreshLater();
      },2500);
    };
    async function testConnection(connection) {
      let operation;
      const cancel=element("button",{text:uiMessage("sidebar.cancel",{},"取消"),attrs:{type:"button"},className:"secondary-button"});
      cancel.disabled=true;
      cancel.addEventListener("click",async()=>{
        if(!operation||operation.terminal||!live())return;
        cancel.disabled=true;
        try { await api.delete(`/operations/${encodeURIComponent(operation.id)}`,options()); }
        catch(error) { if(live()){writeUiText(message,errorMessage(error));cancel.disabled=false;} }
      });
      const progress=element("span",{text:uiMessage("mcpActivation.starting",{},"正在连接…")});
      message.replaceChildren(progress,cancel);
      try {
        const receipt=await refreshMcp(connection.id,{signal:view.signal,isCurrent:live,onUpdate:current=>{
          operation=current;
          cancel.disabled=current.terminal||current.acceptance_unknown===true;
        }});
        if(live())writeUiText(message,mcpActivationLabel({state:"ready",tool_count:receipt.result?.discovered_tool_count}));
      } finally {
        cancel.remove();
        if(live()){onChange();await list().catch(()=>refreshLater());}
      }
    }
    async function changeEnabled(connection, enabled) {
      await setMcpEnabled(connection.id,enabled);
      if(live()){onChange();await list();}
    }
    async function list(){
      const {data:connections}=await api.get("/mcp/connections",options());if(!live())return;
      knownConnections=connections;listing=true;
      content.replaceChildren(element("p",{className:"extension-help",text:uiMessage("mcpQuick.device",{name:device},"运行设备：{name}")}));
      view.footer.replaceChildren(button(uiMessage("ui.mcpDirectoryConnections.newConnection", {}, "新建连接"),()=>edit(null)),button(uiMessage("resource.refresh", {}, "刷新"),list),dismiss);
      for(const connection of connections){
        const status={enabled:connection.enabled,state:connection.error?"failed":"disconnected",...connection.activation};
        const action=mcpActivationAction(status);
        const scope=projects.find(project=>project.id===connection.project_id)?.name||connection.project_id||
          uiMessage("ui.mcpDirectoryConnections.allProjects",{},"所有项目");
        const row=element("article",{className:"resource-card"},[
          element("h3",{text:connection.name||connection.id}),
          element("p",{text:`${scope} · ${mcpActivationLabel(status)}`})
        ]);
        const detail=mcpActivationDetails(status)||connection.error;
        if(detail)row.append(element("p",{className:"extension-help",text:detail}));
        const canConnect=connection.enabled&&connection.extension?.enabled!==false;
        if(action==="authorize")row.append(button(uiMessage("mcpActivation.authorize",{},"登录授权"),()=>authorization.open(connection.id),true));
        row.append(button(uiMessage("ui.mcpDirectoryConnections.configuration",{},"配置"),()=>edit(connection),action==="configure"));
        if(canConnect&&action!=="authorize"&&action!=="configure")
          row.append(button(action==="retry"?uiMessage("mcpActivation.retry",{},"重新连接"):uiMessage("ecosystem.test",{},"测试连接"),()=>testConnection(connection),action==="retry"));
        if(status.state==="ready")row.append(
          button(uiMessage("ui.mcpDirectoryConnections.resourcesAndPrompts",{},"资源与提示词"),()=>context.open(connection.id)),
          button(uiMessage("resource.disconnect",{},"断开"),async()=>{await disconnectMcp(connection.id);if(live()){onChange();await list();}})
        );
        if(connection.extension?.enabled!==false&&!connection.error)
          row.append(button(uiMessage(connection.enabled?"resource.disable":"resource.enable",{},connection.enabled?"停用":"启用"),()=>changeEnabled(connection,!connection.enabled)));
        if(!connection.managed_default)row.append(button(uiMessage("ui.mcpDirectoryConnections.deleteConnection",{},"删除连接"),async()=>{
          if(!confirm(uiMessage("ui.mcpDirectoryConnections.deletePrivateConnectionValue1",{value1:connection.name||connection.id},"删除私有连接 {value1}？")))return;
          const current=(await api.get(`/mcp/connections/${encodeURIComponent(connection.id)}`,options())).data;
          await api.post("/mcp/connections",{action:"remove",id:current.id,expected_revision:current.revision},options());
          if(live()){onChange();await list();}
        }));
        content.append(row);
      }
      if(!connections.length)content.append(element("p",{text:uiMessage("ui.mcpDirectoryConnections.noConfiguredConnectionsInstallOrCreateAServiceDirectory", {}, "尚未配置连接。请先安装或创建服务目录，然后新建连接。")}));
      refreshLater();
    }
    async function edit(old,technical=advanced){
      listing=false;clearTimeout(timer);
      if(old)old=(await api.get(`/mcp/connections/${encodeURIComponent(old.id)}`,options())).data;if(!live())return;
      state.dirty=false;state.approval=null;const form=element("form",{className:"extension-form"}),fields=element("div"),preview=element("pre",{className:"store-source"});
      const simple=Boolean(old?.managed_default&&old.approval_digest&&!technical&&templates.find(t=>t.id===old.extension_id)?.state!=="needs_approval"),technicalFields=element("div");
      view.update?.({width:simple?"44rem":"56rem",height:simple?"auto":"85%"});
      const row=(label,c)=>{technicalFields.append(element("label",{className:"extension-field"},[element("span",{text:label}),c]));return c;};
      const input=(label,value="",type="text")=>{const c=element("input",{attrs:{type,maxlength:"4096",autocomplete:"off","aria-label":label}});c.value=value;return row(label,c);};
      const id=input(uiText("ui.mcpDirectoryConnections.connectionId", {}, "连接名称标识"),old?.id||""),name=input(uiText("ui.mcpDirectoryConnections.displayName", {}, "显示名称"),old?.name||uiText("ui.mcpDirectoryConnections.mcpConnections", {}, "MCP 连接"));id.dataset.fixed=String(Boolean(old));
      const select=row(uiText("ui.mcpDirectoryConnections.serviceDirectory", {}, "服务目录"),element("select",{attrs:{"aria-label":uiMessage("ui.mcpDirectoryConnections.serviceDirectory", {}, "服务目录")}}));for(const t of templates)select.append(element("option",{text:`${t.name} · ${t.id}`,attrs:{value:t.id}}));select.value=old?.extension_id||templateId||templates[0]?.id||"";
      const variant=row(uiText("ui.mcpDirectoryConnections.connectionVariant", {}, "连接方案"),element("select",{attrs:{"aria-label":uiMessage("ui.mcpDirectoryConnections.connectionVariant", {}, "连接方案")}})),project=row(uiText("ui.mcpDirectoryConnections.projectScope", {}, "所属项目"),element("select"));project.append(element("option",{text:uiMessage("ui.mcpDirectoryConnections.allProjects", {}, "所有项目"),attrs:{value:""}}));for(const p of projects)project.append(element("option",{text:p.name||p.id,attrs:{value:p.id}}));project.value=old?.project_id||"";
      const enabled=input(uiText("ui.mcpDirectoryConnections.enableAfterSaving", {}, "保存后启用"),"","checkbox");enabled.checked=old?.enabled||false;const trust=input(uiText("ui.mcpDirectoryConnections.iReviewedAndAllowThisProgramOrConnectionTarget", {}, "已审阅并允许运行此程序或连接目标"),"","checkbox");
      let values=new Map(),clears=new Set(),currentTemplate=null;
      function invalidate(){state.approval=null;trust.checked=false;writeUiText(preview, uiMessage("ui.mcpDirectoryConnections.previewAgainAfterChangesCredentialsAreHiddenFromThe", {}, "修改后请重新预览；凭据不会显示在预览中。"));}
      function renderInputs(){currentTemplate=templates.find(t=>t.id===select.value);const recipe=currentTemplate?.template,choice=recipe?.variants.find(v=>v.id===variant.value);fields.replaceChildren();values=new Map();clears=new Set();invalidate();
        const same=old?.extension_id===select.value&&old?.variant===variant.value;
        for(const d of mcpVariantInputs(recipe||{},choice)){const c=element(d.type==="boolean"||d.type==="select"?"select":"input",{attrs:{type:d.secret?"password":d.type==="number"?"number":"text",autocomplete:"off",maxlength:"4096","aria-label":d.label}});if(c.tagName==="SELECT")for(const option of d.type==="boolean"?["false","true"]:d.options||[])c.append(element("option",{text:option,attrs:{value:option}}));c.value=d.secret?"":same?old.values?.[d.id]??d.default??"":d.default??"";
          const saved=d.secret&&same&&old.secrets_set?.[d.id];if(saved)writeUiAttribute(c, "placeholder", uiMessage("ui.mcpDirectoryConnections.savedLeaveBlankToRetainReEnterAfterChanging", {}, "已保存，留空保留；服务目录变化后需重填"));
          fields.append(element("label",{className:"extension-field"},[element("span",{text:`${d.label}${d.secret?uiMessage("ui.mcpDirectoryConnections.private", {}, " · 私密"):""}${d.required?uiMessage("ui.mcpDirectoryConnections.required", {}, " · 必填"):""}`}),c,element("small",{text:d.description||""})]));values.set(d.id,{control:c,secret:d.secret});
          if(saved&&!d.required){const clear=element("input",{attrs:{type:"checkbox"}});clear.addEventListener("change",()=>clear.checked?clears.add(d.id):clears.delete(d.id));fields.append(element("label",{},[clear,element("span",{text:uiMessage("ui.mcpDirectoryConnections.clearValue1", { value1: d.label }, "清除 {value1}")})]));}
        }
      }
      function variants(){const t=templates.find(t=>t.id===select.value);variant.replaceChildren(...(t?.template.variants||[]).map(v=>element("option",{text:v.label,attrs:{value:v.id}})));variant.value=old?.extension_id===select.value?old.variant:knownConnections.find(c=>c.extension_id===select.value&&c.managed_default)?.variant||t?.template.variants[0]?.id||"";renderInputs();}
      select.addEventListener("change",variants);variant.addEventListener("change",renderInputs);variants();
      form.append(...(simple?[element("h3",{text:old.name||currentTemplate?.name||"MCP"}),element("p",{className:"extension-help",text:uiMessage("mcpActivation.privateHelp",{},"只需填写此服务需要的参数。凭据仅保存在本机，不会进入发布包。")})]:[technicalFields]),fields,...(simple?[]:[preview]));
      if(simple&&!values.size)form.append(element("p",{text:uiMessage("mcpActivation.noParameters",{},"此服务无需填写参数，启用后会自动连接。更多账号和连接方案可在高级配置中管理。")}));
      for(const event of ["input","change"])form.addEventListener(event,e=>{state.dirty=true;if(e.target!==trust)invalidate();});
      function body(){const ordinary={},secrets={};for(const [key,v]of values)if(v.secret){if(v.control.value)secrets[key]=v.control.value;}else ordinary[key]=String(v.control.value);return {id:id.value.trim(),name:name.value.trim(),extension_id:select.value,variant:variant.value,project_id:project.value,enabled:enabled.checked,values:ordinary,secrets,clear_secrets:[...clears]};}
      async function perform(action){const payload=body();if(!currentTemplate)throw Error(uiText("ui.mcpDirectoryConnections.installAnAvailableMcpServiceDirectoryFirst", {}, "请先安装可用的 MCP 服务目录"));const fingerprint=JSON.stringify(payload);if(action==="save"&&(!trust.checked||state.approval?.fingerprint!==fingerprint))throw Error(uiText("ui.mcpDirectoryConnections.previewTheCurrentSettingsAndConfirmExecutionBeforeSaving", {}, "请预览当前配置并勾选运行确认，再保存"));
        const result=(await api.post("/mcp/connections",{...payload,action,expected_revision:old?.revision||"",...(action==="save"?{approval_digest:state.approval.digest}:{})},options())).data;if(!live())return;
        if(action==="preview"){state.approval={fingerprint,digest:result.approval_digest};writeUiText(preview, JSON.stringify(result.config,null,2));writeUiText(message, result.target_changed?uiMessage("ui.mcpDirectoryConnections.theServiceDirectoryProgramOrTargetChangedOldCredentials", {}, "服务目录、程序或连接目标已改变，旧凭据不会沿用，请重新提供。"):uiMessage("ui.mcpDirectoryConnections.previewOnlyNothingWasSavedOrStartedReviewAnd", {}, "预览未保存、未启动服务；请核对后确认。"));}
        else{for(const v of values.values())if(v.secret)v.control.value="";state.dirty=false;onChange();await list();toast(uiMessage("ui.mcpDirectoryConnections.privateConnectionSaved", {}, "私有连接已保存"),"success");}return result;
      }
      content.replaceChildren(form);view.footer.replaceChildren(...(simple?[button(uiMessage("mcpActivation.advanced",{},"高级连接配置"),()=>edit(old,true)),button(uiMessage("mcpActivation.saveAndConnect",{},"保存并连接"),async()=>{enabled.checked=true;const review=await perform("preview");if(!live())return;if(review?.target_changed)throw Error(uiMessage("mcpActivation.targetChanged",{},"服务目标或权限已更改，请打开高级连接配置重新审阅；旧凭据不会自动发送。"));trust.checked=true;await perform("save");},true)]:[button(uiMessage("ui.mcpDirectoryConnections.previewConfiguration", {}, "预览配置"),()=>perform("preview")),button(uiMessage("ui.mcpDirectoryConnections.saveConnection", {}, "保存连接"),()=>perform("save"),true)]),button(uiMessage("ui.mcpDirectoryConnections.backToConnections", {}, "返回连接列表"),()=>{if(!state.dirty||confirm(uiMessage("ui.mcpDirectoryConnections.discardUnsavedConnectionSettings", {}, "放弃未保存的连接配置？"))){state.dirty=false;return list();}}),dismiss);lock();
    }
    await run(async()=>{const [catalog,p,connections]=await Promise.all([api.get("/mcp/templates",options()),api.get("/projects",options()),api.get("/mcp/connections",options())]);if(!live())return;knownConnections=connections.data;templates=catalog.data.items.filter(t=>t.template_valid);projects=(p.data.items||[]).filter(p=>p.status!=="trash");const existing=item||(!advanced&&templateId?connections.data.find(c=>c.extension_id===templateId&&c.managed_default)||connections.data.find(c=>c.extension_id===templateId):null);if(existing||templateId)await edit(existing);else await list();});
  }
  return {open,hasPendingChanges:()=>Boolean(active),destroy(){close(true);stop();context.destroy();authorization.destroy();}};
}

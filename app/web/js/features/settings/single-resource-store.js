import { t as uiErrorText, setUiText as writeUiText, uiMessage, t as uiText, subscribeLocale } from "../../i18n.js";

import { dependencyList } from "./extension-dependencies.js";
import { reviewDependencyPlan } from "./dependency-plan.js";
import { extensionTrustCheck } from "./extension-trust.js";
import { createExtensionBrowser, detailTabs, detailFacts } from "../../components/extension-browser.js";
import { api } from "../../api/client.js";
import { stageExtensionFile } from "../../api/extension-archives.js";
import { targetState, subscribeTarget } from "../../api/target.js";
import { element, errorMessage, toast } from "../../utils/dom.js";
import { customizableResource, resourceCredits, storeReadOnlyMessage } from "./resource-credits.js";
import { openLayer } from "../../components/layers.js";
import { renderSourceMarkdown } from "../../utils/source-markdown.js";
import { downloadRegistry, downloadActive } from "../../state/downloads.js";
import { extensionInstaller, extensionInstallState } from "../../state/extension-installs.js";
import { extensionPresentation } from "../../components/extension-presentation.js";
import { updateExtensions } from "./extension-updates.js";
import { extensionUpdates, isExtensionUpdate } from "../../state/extension-updates.js";

const names = { agents:"Agent", subagents:"SubAgent", get tools() { return uiMessage("ecosystem.toolTitle", {}, "Agent 工具"); }, get mcp() { return uiMessage("ui.singleResourceStore.mcpService", {}, "MCP 服务"); }, skills:"Skill", get commands() { return uiMessage("ecosystem.commands", {}, "编辑器命令"); }, get "external-tools"() { return uiMessage("settings.toolpacks", {}, "外部工具"); }, get knowledge() { return uiMessage("settings.knowledge", {}, "知识库"); }, get plugins() { return uiMessage("settings.extensions", {}, "插件"); } };
const text = (tag, value, className = "") => element(tag, { text: value, className });
const device = () => targetState().selected?.id || "local";
const button = (label, action, primary = false) => { const b=element("button", {text:label,className:primary?"primary-button":"secondary-button",attrs:{type:"button"}});b.addEventListener("click",()=>{void Promise.resolve().then(action).catch(e=>toast(errorMessage(e),"error"));});return b; };

// All types share real directory archives. No resource bodies or files are
// reconstructed from catalog JSON; text previews request one selected file.
export function createSingleResourceStore(kind, onChange, onBrowse=()=>{}, onManage=null, policy={}) {
  if (!names[kind]) throw Error(uiErrorText("error.detail.unsupportedExtensionType", {}, "Unsupported extension type"));
  const root=text("div","","single-resource-store"),statusRoot=element("p",{className:"extension-help",attrs:{role:"status"}});
  const browser=createExtensionBrowser({kind,onClose:()=>{++detailEpoch;detailAbort?.abort();}});
  let items=[],installed={},inventoryReady=false,query="",applied="",state="new",total=0,epoch=0,detailEpoch=0,controller=null,detailAbort=null,dialog=null,busy=false,saving=false,dirty=false,visible=false,disposed=false,activeTarget=device();
  const live=(n,target)=>!disposed&&n===epoch&&target===device();
  const call=async(body,signal=controller?.signal)=>(await api.post("/ecosystem",{kind,...body},{signal})).data;
  const owned=row=>Object.values(installed).find(local=>local.kind===kind&&local.directory_id===row.xid&&local.source==="store");
  const sameVersion=row=>{const local=owned(row),old=local?.installation;return Boolean(local&&(old?.version_id===row.version_id||old?.sha256===row.sha256||!isExtensionUpdate(local,row)&&extensionUpdates.find(local)?.version_id!==row.version_id));};
  const installer=policy.installer||extensionInstaller,registry=policy.registry||downloadRegistry,installControls=new Map(),completed=new Set();
  let promptController=null,promptVersion="";
  const installation=row=>registry.list(device()).find(job=>job.source==="install"&&job.versionIds?.includes(row.version_id));
  function updateInstallButtons(){for(const [control,row] of installControls){
    const job=installation(row),same=sameVersion(row),active=job&&downloadActive(job),pending=promptVersion===row.version_id;
    const phase=extensionInstallState(job,row.id),state=active||pending?"installing":same?"complete":phase==="failed"?"failed":phase==="unknown"?"unknown":phase==="complete"&&busy?"complete":"";
    control.dataset.installState=state;
    const label=state==="installing"?uiText("extensionInstall.installing", {}, "正在安装"):state==="complete"?uiText("extensionBrowser.manage", {}, "管理"):state==="failed"?uiText("extensionInstall.failed", {}, "安装失败，点击重试"):state==="unknown"?uiText("extensionInstall.uncertain", {}, "状态待确认"):same?uiText("extensionBrowser.manage", {}, "管理"):owned(row)?uiText("extensionBrowser.update", {}, "更新"):policy.installLabel?.()||uiText("extensionBrowser.install", {}, "安装");
    control.setAttribute("aria-label",label);control.setAttribute("aria-busy",String(state==="installing"));control.title=job?.error||label;
    control.replaceChildren(state==="installing"?element("span",{className:"extension-install-spinner",attrs:{"aria-hidden":"true"}}):document.createTextNode(label));
    const selected=targetState().selected;
    control.disabled=busy||!inventoryReady||active||pending||Boolean(selected&&(!targetState().connected||targetState().runtimeChanged||selected.mode==="view"));
  }}
  function installButton(row){const control=button("",()=>{
    const job=installation(row),same=sameVersion(row);
    if(job?.state==="unknown"){document.querySelector("#open-downloads")?.click();return;}
    if(same)return onManage?onManage(owned(row)):detail(row);
    return beginInstall(row);
  },true);installControls.set(control,row);updateInstallButtons();return control;}
  async function beginInstall(row){
    if(disposed||promptVersion)return;if(policy.beforeInstall&&!await policy.beforeInstall())return;
    if(owned(row))return updateExtensions([row]);
    const target=device();promptController=new AbortController();promptVersion=row.version_id;updateInstallButtons();
    try{
      const plan=await call({action:"install_plan",version_id:row.version_id},promptController.signal);
      if(disposed||device()!==target)return;
      const queued=await reviewDependencyPlan(plan,{signal:promptController.signal,queue:approved=>installer.enqueue(approved,{name:row.name,kind,versionId:row.version_id,directoryId:row.xid,resourceId:row.id})});
      if(queued&&device()===target&&!disposed)browser.closeDetail();
    }catch(error){if(!disposed&&device()===target&&error.name!=="AbortError")report(error);}
    finally{promptVersion="";promptController=null;if(!disposed)updateInstallButtons();}
  }
  function report(error){writeUiText(statusRoot, errorMessage(error));statusRoot.className="extension-error";}
  function close(force=false){if(!dialog)return true;if(!force&&(saving||dirty&&!confirm(uiMessage("ui.singleResourceStore.discardUnsubmittedInformation", {}, "放弃未提交的信息？"))))return false;dialog.dispose();dialog=null;dirty=saving=false;return true;}
  function modal(title){if(!close())return null;const view=openLayer({title,icon:kind==="skills"?"spark":"folder",width:"48rem",height:"80%",beforeClose:()=>!saving&&(!dirty||confirm(uiMessage("ui.singleResourceStore.discardUnsubmittedInformation", {}, "放弃未提交的信息？"))),onClosed(){if(dialog===view){dialog=null;dirty=saving=false;}}});dialog=view;return view;}
  async function suites(){
    const target=device(),view=modal(uiMessage("suite.title", {}, "扩展套件"));
    if(!view)return;
    const valid=()=>!disposed&&target===device()&&dialog===view;
    const info=text("p",uiMessage("suite.help", {}, "将套件解压到 mdo-home，保留 suites 目录。选择要安装的组件，预览后确认。已安装的组件不会因取消勾选而删除。"),"extension-help");
    view.body.append(info);
    try{
      const rows=await call({action:"suites"});
      if(!valid())return;
      if(!Object.keys(rows).length)view.body.append(text("p",uiMessage("suite.none", {}, "未发现扩展套件。请检查 suites/<套件 ID>/suite.json。")));
      for(const [id,row] of Object.entries(rows)){
        const card=text("section","","dependency-plan"),selected=[],installed=row.installed||[];
        card.append(text("strong",row.name||id),text("code",id));
        for(const c of row.components||[]){
          const input=element("input",{attrs:{type:"checkbox"}});
          input.checked=!c.optional||!installed.length||installed.includes(c.id);
          input.disabled=!c.optional||installed.includes(c.id);
          selected.push([input,c.id]);
          const suffix=installed.includes(c.id)?uiMessage("suite.installed", {}, " · 已安装"):c.optional?uiMessage("suite.optional", {}, " · 可选"):uiMessage("suite.required", {}, " · 必需");
          card.append(element("label",{className:"store-code-consent"},[input,text("span",c.name+suffix),text("code",c.id)]));
        }
        const status=text("p","","extension-help"),bar=text("div","","eb-toolbar");
        async function preview(uninstall){
          if(saving||!valid())return;
          saving=true;
          writeUiText(status,uiMessage("suite.preparing", {}, "正在核对组件、依赖和文件摘要…"));
          try{
            const plan=await call({action:"suite_plan",suite:id,uninstall,...(uninstall?{}:{selected:selected.filter(([box])=>box.checked).map(([,ref])=>ref)})});
            if(!valid())return;
            const result=await reviewDependencyPlan(plan);
            if(!valid())return;
            if(result){saving=false;view.close();await onChange();void load();}
            else writeUiText(status,"");
          }catch(e){if(valid())writeUiText(status,errorMessage(e));}
          finally{saving=false;}
        }
        if(row.components?.length)bar.append(button(uiMessage("suite.install", {}, "预览安装"),()=>preview(false),true));
        if(installed.length)bar.append(button(uiMessage("suite.remove", {}, "预览卸载套件"),()=>preview(true)));
        card.append(bar,status);view.body.append(card);
      }
    }catch(e){if(valid())writeUiText(info,errorMessage(e));}
  }
  async function load(append=false){
    if(busy||disposed)return;
    const n=++epoch,target=device();
    controller?.abort();controller=new AbortController();
    busy=true;inventoryReady=false;writeUiText(statusRoot,"");render();
    const inventory=api.get(`/ecosystem?kind=${encodeURIComponent(kind)}`,{signal:controller.signal}).then(local=>{
      if(!live(n,target))return;
      installed=local.data;inventoryReady=true;
      if(!busy)render();
    }).catch(e=>{if(live(n,target)&&e.name!=="AbortError")report(e);});
    try{const q=append?applied:query;const data=await call({action:"catalog",q,offset:append?items.length:0,limit:100});if(!live(n,target))return;
      items=append?[...new Map([...items,...data.items].map(row=>[row.version_id,row])).values()]:data.items;total=data.total;applied=q;
    }catch(e){if(live(n,target)&&e.name!=="AbortError")report(e);}finally{if(live(n,target)){busy=false;render();}}
    await inventory;
  }
  function render(){
    installControls.clear();
    browser.rememberFocus();const form=element("form",{className:"store-search eb-toolbar"}),input=element("input",{attrs:{type:"search",maxlength:"240",placeholder:uiMessage("ui.singleResourceStore.searchValue1AuthorsOrUses", { value1: names[kind] }, "搜索{value1}、作者或用途"),"aria-label":uiMessage("ui.singleResourceStore.searchValue1", { value1: names[kind] }, "搜索{value1}")}});input.value=query;input.addEventListener("input",()=>{query=input.value;});
    const select=element("select",{attrs:{"aria-label":uiMessage("task.meta.state", {}, "状态")}});for(const [value,label]of [["all",uiText("extensionBrowser.all", {}, "全部状态")],["installed",uiText("store.installed", {}, "已安装")],["updates",uiText("extensionBrowser.updates", {}, "可更新")],["new",uiText("extensionBrowser.notInstalled", {}, "未安装")]])select.append(element("option",{text:label,attrs:{value}}));select.value=state;select.addEventListener("change",()=>{state=select.value;render();});
    form.append(input,select,element("button",{text:uiMessage("store.searchButton", {}, "搜索"),className:"secondary-button",attrs:{type:"submit"}}),button(uiMessage("resource.refresh", {}, "刷新"),()=>load()));form.addEventListener("submit",e=>{e.preventDefault();query=input.value.trim();void load();});for(const b of form.querySelectorAll("button"))b.disabled=busy;
    if(kind==="external-tools")form.append(button(uiMessage("suite.title", {}, "扩展套件"),suites));
    const rows=items.filter(row=>{const local=owned(row),same=sameVersion(row);return !inventoryReady||state==="all"||state==="installed"&&local||state==="updates"&&local&&!same||state==="new"&&!local;}).map(row=>{
      const local=owned(row),same=sameVersion(row),credits=resourceCredits({...row,source:"store"}),primary=installButton(row);
      return {...extensionPresentation(row),key:row.version_id,kind,title:row.name,byline:credits.submitter,description:row.description,meta:credits.meta,badge:{text:same?uiText("store.installed", {}, "已安装"):local?uiText("extensionBrowser.updates", {}, "可更新"):""},primary,onSelect:()=>loadDetail(row)};
    });
    browser.setItems(rows,{sort:true,busy,pageKey:JSON.stringify([applied,state]),onNext:items.length<total?()=>load(true):null,empty:uiText("ui.singleResourceStore.noMatchingValue1", { value1: names[kind] }, "暂无匹配的{value1}。")});root.replaceChildren(form,browser.root);
  }
  function detail(row){onBrowse();if(!items.some(r=>r.version_id===row.version_id))items.unshift(row);state="all";render();browser.open(row.version_id);}
  async function filesView(row,host,signal,valid){
    let offset=0;const more=button(uiMessage("ui.singleResourceStore.moreFiles", {}, "更多文件"),()=>next()),list=text("div","");host.replaceChildren(list,more);
    async function next(){more.disabled=true;try{const page=await call({action:"files",version_id:row.version_id,offset,limit:50},signal);if(!valid())return;
      for(const f of page.items){const line=text("div","","eb-toolbar"),label=`${f.path}${f.directory?"/":""} · ${f.bytes} B`;line.append(f.directory?text("span",label):button(label,async()=>{const file=await call({action:"preview",version_id:row.version_id,path:f.path},signal);if(!valid())return;const v=modal(f.path);if(!v)return;v.body.append(file.binary?text("p",uiMessage("ui.singleResourceStore.thisFileIsBinaryOrExceedsThePreviewLimit", {}, "此文件为二进制或超过文本预览上限，请通过 ZIP 下载检查。")):text("pre",file.text,"store-source"));v.footer.append(button(uiMessage("context.close", {}, "关闭"),()=>v.close()));}));list.append(line);}
      offset+=page.items.length;more.hidden=offset>=page.total;
    }catch(e){if(valid()&&e.name!=="AbortError")host.append(text("p",errorMessage(e),"extension-error"));}finally{more.disabled=false;}}
    await next();
  }
  async function loadDetail(row){
    const n=++detailEpoch,target=device(),key=row.version_id;detailAbort?.abort();detailAbort=new AbortController();const signal=detailAbort.signal,valid=()=>!disposed&&n===detailEpoch&&target===device()&&browser.isSelected(key);
    try{const data=await call({action:"detail",version_id:key},signal);if(!valid())return;const credits=resourceCredits({...data,source:"store"}),description=text("div","");description.append(text("p",data.description||""),credits.facts(),detailFacts([[uiMessage("ui.singleResourceStore.alias", {}, "别名"),data.alias],[uiMessage("extensionBrowser.platform", {}, "支持平台"),data.platforms?.join(" / ")],[uiMessage("ui.singleResourceStore.archiveSize", {}, "归档大小"),`${data.bytes} B`],["SHA-256",data.sha256]]));
      description.append(dependencyList(data));
      if(data.manifest?.readme){const readme=await call({action:"preview",version_id:key,path:data.manifest.readme},signal);if(!valid())return;if(!readme.binary)description.append(renderSourceMarkdown(readme.text));}
      const files=text("div",""),tabs=detailTabs([{id:"description",label:uiMessage("backupImport.notice", {}, "说明"),content:description},{id:"files",label:uiMessage("ui.singleResourceStore.sourceAndFiles", {}, "源码与文件"),content:files}]);browser.showDetail(key,tabs);void filesView(data,files,signal,valid);
      const install=installButton(data);
      browser.setActions(key,install,button(uiMessage("context.close", {}, "关闭"),()=>browser.closeDetail()));
    }catch(e){if(valid()&&e.name!=="AbortError")browser.showDetail(key,text("p",errorMessage(e),"extension-error"));}
  }
  async function publish(item){
    if(busy||disposed)return;if(!customizableResource(item)){toast(storeReadOnlyMessage(item),"error");return;}
    const view=modal(uiText("ui.singleResourceStore.shareValue1Value2", { value1: names[kind], value2: item.name||item.id }, "分享{value1} · {value2}"));if(!view)return;const target=device(),form=element("form",{className:"store-publish-form"}),message=text("p",uiMessage("ui.singleResourceStore.readingAccountQuota", {}, "正在读取账号配额…"));form.id=`${view.element.id}-publish`;view.body.append(form,message);let task=null,proofTask=null;
    const add=(label,control)=>{form.append(element("label",{className:"extension-field"},[text("span",label),control]));return control;};
    const notes=add(uiMessage("ui.singleResourceStore.reviewNotesPurposeBuildAndRequiredPermissions", {}, "审核说明：用途、构建与所需权限"),element("textarea",{attrs:{maxlength:"8000"}})),source=add(uiMessage("ui.singleResourceStore.sourceUrlHttpsOptional", {}, "源码链接（HTTPS，可选）"),element("input",{attrs:{maxlength:"2000",type:"url"}})),included=add(uiMessage("ui.singleResourceStore.zipIncludesSourceOrReviewMaterials", {}, "ZIP 中包含源码或审核资料"),element("input",{attrs:{type:"checkbox"}})),proof=add(uiMessage("ui.singleResourceStore.reviewAttachmentOptional", {}, "审核附件（可选）"),element("input",{attrs:{type:"file"}})),publicly=add(uiMessage("ui.singleResourceStore.requestPublicationPublicAfterApproval", {}, "申请公布（审核通过后公开）"),element("input",{attrs:{type:"checkbox"}})),work=add(uiMessage("ui.singleResourceStore.work", {}, "作品"),element("select"));publicly.checked=true;work.append(element("option",{text:uiMessage("ui.singleResourceStore.createNewWork", {}, "创建新作品"),attrs:{value:""}}));
    const submit=element("button",{text:uiMessage("ui.singleResourceStore.submitWork", {}, "提交作品"),className:"primary-button",attrs:{type:"submit",form:form.id}});submit.disabled=true;view.footer.append(submit,button(uiMessage("sidebar.cancel", {}, "取消"),()=>view.close()));form.addEventListener("input",()=>{dirty=true;});
    try{const [profile,mine]=await Promise.all([call({action:"profile"},view.signal),call({action:"mine",kind,limit:100},view.signal)]);if(dialog!==view||device()!==target)return;
      writeUiText(message, uiMessage("ui.singleResourceStore.value1Value2WorksZipAndReviewAttachmentsAreLimited", { value1: profile.works, value2: profile.work_limit, value3: Math.floor(profile.version_bytes/1048576) }, "{value1}/{value2} 个作品；每版本 ZIP 与审核附件合计最多 {value3} MiB。发布整个扩展目录，请先在本机编辑其名称、描述、作者、许可和版本。"));
      const unique=new Map(mine.items.map(row=>[row.xid,row]));for(const row of unique.values())work.append(element("option",{text:uiMessage("ui.singleResourceStore.updateValue1Value2", { value1: row.name, value2: row.xid }, "更新 {value1} · {value2}"),attrs:{value:row.xid,"data-revision":row.work_revision}}));submit.disabled=false;
    }catch(e){if(dialog===view)writeUiText(message, errorMessage(e));}
    form.addEventListener("submit",async e=>{e.preventDefault();if(saving||dialog!==view||device()!==target)return;
      if(publicly.checked&&(!notes.value.trim()||!included.checked&&!source.value.trim()&&!proof.files[0])){writeUiText(message, uiMessage("ui.singleResourceStore.publicationRequiresReviewNotesAndSourceFilesASource", {}, "申请公布需要审核说明，以及源码、源码链接或审核附件。"));return;}
      saving=true;view.closeButton.disabled=true;for(const c of form.elements)c.disabled=true;submit.disabled=true;const current=()=>dialog===view&&!view.signal.aborted&&device()===target;
      try{writeUiText(message, uiMessage("ui.singleResourceStore.archivingAndUploadingTheEntireDirectory", {}, "正在打包完整目录并上传…"));if(!task)task=(await api.post(`/extensions/${kind}/${encodeURIComponent(item.id)}/pack`,{}, {signal:view.signal})).data;
        if(proof.files[0]&&!proofTask)proofTask=await stageExtensionFile(proof.files[0],{purpose:"review",signal:view.signal});
        const selected=work.selectedOptions[0],result=await call({action:"submit",task:task.id,...(proofTask?{proof_task:proofTask.id}:{}),publish:publicly.checked,review_notes:notes.value.trim(),source_url:source.value.trim(),source_included:included.checked,...(work.value?{work:work.value,expected_revision:Number(selected.dataset.revision)}:{})},view.signal);
        if(!current())return;dirty=false;saving=false;close(true);toast(result.state==="pending"?uiMessage("ui.singleResourceStore.workSubmittedForReview", {}, "作品已提交审核"):uiMessage("ui.singleResourceStore.privateWorkSaved", {}, "私有作品已保存"),"success");
      }catch(e){if(current())writeUiText(message, uiMessage("ui.singleResourceStore.value1TheArchiveTaskIsRetainedForRetryOr", { value1: errorMessage(e) }, "{value1}。归档任务已保留，可重试；也可在下载任务中取消。"));}finally{if(current()){saving=false;view.closeButton.disabled=false;submit.disabled=false;for(const c of form.elements)c.disabled=false;}}
    });
  }
  function localActions(){return[];}
  async function importPackage(file){
    if(policy.beforeInstall&&!await policy.beforeInstall())return;
    if(!(file instanceof Blob))throw Error(uiText("ui.singleResourceStore.selectAZipOfTheEntireExtensionDirectoryJson", {}, "请选择整个扩展目录的 ZIP 文件；JSON 包已停止支持"));const view=modal(uiText("ui.singleResourceStore.importValue1Zip", { value1: names[kind] }, "导入{value1} ZIP"));if(!view)return;const message=text("p",`${file.name||"extension.zip"} · ${file.size} B`),identity=element("input",{attrs:{maxlength:"96",placeholder:uiMessage("ui.singleResourceStore.localDirectoryName", {}, "本机目录名称")}}),trust=element("input",{attrs:{type:"checkbox"}});view.body.append(message,identity,element("label",{},[trust,text("span",uiMessage("ui.singleResourceStore.iReviewedThisZipAndTrustItsContents", {}, "我已检查此 ZIP 并信任其内容")) ]));
    const confirmTrust=extensionTrustCheck(trust,message);
    const install=button(uiMessage("ecosystem.import", {}, "导入"),async()=>{if(saving||!confirmTrust())return;if(!/^[A-Za-z0-9_-][A-Za-z0-9._-]{0,95}$/.test(identity.value.trim()))throw Error(uiText("ui.singleResourceStore.enterAValidLocalDirectoryName", {}, "请填写有效的本机目录名称"));saving=true;install.disabled=true;try{const task=await stageExtensionFile(file,{kind,signal:view.signal});await api.post(`/extension-tasks/${task.id}/install`,{id:identity.value.trim(),trust_code:true,enabled:false},{signal:view.signal});saving=false;close(true);onChange();await load();}catch(e){writeUiText(message, errorMessage(e));}finally{saving=false;install.disabled=false;}},true);view.footer.append(install,button(uiMessage("sidebar.cancel", {}, "取消"),()=>view.close()));
  }
  const unsubscribe=subscribeTarget(()=>{if(device()===activeTarget)return;activeTarget=device();++epoch;++detailEpoch;controller?.abort();detailAbort?.abort();promptController?.abort();browser.reset();close(true);items=[];installed={};total=0;busy=false;if(visible)void load();});render();
  const stopDownloads=registry.subscribe(()=>{if(disposed)return;updateInstallButtons();for(const job of registry.list(device()))if(job.source==="install"&&job.kind===kind&&["complete","failed","cancelled"].includes(job.state)&&!completed.has(job.operationId)){completed.add(job.operationId);if(visible){void onChange();void load();}}});
  const stopLocale = subscribeLocale(render);
  return {root,statusRoot,publish,localActions,importPackage,activate(value){visible=value;if(!value){promptController?.abort();browser.closeDetail(false);}else if(!busy)void load();},hasPendingChanges:()=>Boolean(dialog)||saving,destroy(){disposed=true;++epoch;controller?.abort();detailAbort?.abort();promptController?.abort();browser.destroy();unsubscribe();stopDownloads();stopLocale();close(true);}};
}

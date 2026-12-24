import { setUiText as writeUiText, setUiAttribute as writeUiAttribute, t as uiText, uiMessage } from "../../i18n.js";

import { createBrowserPopups } from "./popup-manager.js";
import { panelActivationRequested } from "./panel-activation.js";
import { createBrowserViewLifetime } from "./browser-ownership.js";
import { ensureNativeBrowser } from "./native-view.js";
import { createFrameDriver } from "./frame-driver.js";
import { createDocumentDriver } from "./document-driver.js";
import { executeBrowserAutomation } from "./automation-dispatch.js";
import { normalizeLayout, reorderPanel, safeBrowserUrl, validateImageFrame } from "./model.js";
import { createNativeBrowserBridge } from "./native-browser.js";
import { mountBrowserView } from "./browser-view.js";
import { mountFilesView } from "./files-view.js";
import { mountChangesView } from "./changes-view.js";
import { mountTerminalView } from "./terminal-view.js";
import { mountStartView } from "./start-view.js";
import { filePathKey, relocatedPath } from "./file-actions.js";
import { createFileDrafts } from "./file-drafts.js";
import { icon, iconButton, popupMenu } from "./controls.js";
import { createSurfaceInput } from "./surface-input.js";
import { renderSourceMarkdown } from "../../utils/source-markdown.js";
import { toast } from "../../utils/dom.js";
import { isRemoteTarget, targetState } from "../../api/target.js";

const make = (tag, className, text) => { const node = document.createElement(tag); if (className) node.className = className; if (text !== undefined) writeUiText(node, text); return node; };
function button(label, execute, className = "wb-button") {
  const node = make("button", className, label); node.type = "button"; writeUiAttribute(node, "title", label);
  node.onclick = () => Promise.resolve().then(execute).catch(error => toast(error.message, "error")); return node;
}
export function createPanelManager({ shell, api, layoutApi = api, navigation, clientId, addContext = () => {}, renderers = new Map() }) {
  const entries = new Map(), definitions = new Map(), discovered = new Set(), mounts = new Map(), bridge = createNativeBrowserBridge(), fileEvents = new EventTarget();
  const dock = make("aside", "workbench"), top = make("header", "wb-top"), tabs = make("div", "wb-tabs"), content = make("div", "wb-content");
  writeUiAttribute(dock, "aria-label", uiMessage("ui.panelManager.toolWorkspace", {}, "工具工作区")); tabs.setAttribute("role", "tablist");
  const resize = make("div", "wb-resize"); resize.tabIndex = 0; resize.setAttribute("role", "separator"); writeUiAttribute(resize, "aria-label", uiMessage("ui.panelManager.resizeToolWorkspace", {}, "调整工具工作区宽度")); resize.setAttribute("aria-orientation", "vertical");
  let layout = normalizeLayout(), revision = 0, stopped = false, ready = false, edited = false, saving = false, dirty = false, saveTimer = 0, dragId = "", syncTimer = 0, syncing = null;
  let profile;
  try { profile = localStorage.getItem("mdo.workbench.profile"); if (!/^wb-[a-f0-9-]{36}$/.test(profile || "")) { profile = `wb-${crypto.randomUUID()}`; localStorage.setItem("mdo.workbench.profile", profile); } }
  catch { profile = clientId; }
  if (isRemoteTarget()) profile += `.${targetState().selected.id}`;
  const displayTarget = isRemoteTarget() ? targetState().selected.id : "local";
  const bound = row => api.bind({ ...row.context, extension: row.owner });
  const title = row => row.title || definitions.get(row.type)?.title || row.type;
  const fail = (root, error, retry, closeMissing) => {
    if (closeMissing && error.status === 404 && ["resource_missing", "browser_missing"].includes(error.code)) {
      root.replaceChildren(make("h2", "", "页面已结束"),
        make("p", "wb-error", "原页面已经关闭或被移除，无法恢复。关闭此标签页后，可从“＋”打开新页面；不会自动重新打开原网页。"),
        button("关闭标签页", closeMissing));
      return;
    }
    root.replaceChildren(make("p", "wb-error", error.message || String(error)), button("重新读取", retry));
  };

  const save = async () => {
    if (!ready || saving || stopped) return;
    saving = true;
    try { while (dirty && !stopped) {
      dirty = false;
      const restore = layout.order.map(id => entries.get(id)).filter(Boolean).map(row => ({ id: row.id, owner: row.owner, context: row.context }));
      const result = await layoutApi.call("panel.layout.put", { id: profile, revision, value: { ...layout, restore } }); revision = result.revision;
    } }
    catch (error) { dirty = true; toast(uiMessage("ui.panelManager.workspaceLayoutWasNotSavedValue1", { value1: error.message }, "工作区布局未保存：{value1}"), "error"); }
    finally { saving = false; }
  };
  const remember = () => { edited = true; dirty = true; clearTimeout(saveTimer); saveTimer = setTimeout(save, 300); };
  const disposeMount = id => {
    const mount = mounts.get(id); if (!mount) return; mounts.delete(id); mount.abort.abort(); mount.observer?.disconnect(); mount.resizeObserver?.disconnect();
    try { mount.dispose?.(); } catch (error) { console.error("Panel cleanup failed", error); } mount.root.remove();
  };
  const selectRemaining = () => {
    layout.order = layout.order.filter(id => entries.has(id));
    if (!entries.has(layout.active)) layout.active = layout.order.at(-1) || "";
    if (layout.secondary === layout.active || !entries.has(layout.secondary)) layout.secondary = "";
    if (!layout.order.length) layout.open = false;
  };
  const close = async (id, current = () => true) => {
    const row = entries.get(id); if (!row || stopped || !current()) return;
    if (mounts.get(id)?.dirty?.() && !confirm(uiMessage("ui.panelManager.thisPanelHasUnsavedChangesCloseAnyway", {}, "此面板有未保存修改，仍要关闭吗？"))) return;
    if (entries.get(id) !== row || !current()) return;
    try { await bound(row).call("panel.close", { id }); } catch (error) { if (error.status !== 404) throw error; }
    if (stopped || !current() || entries.get(id) !== row) return;
    disposeMount(id); entries.delete(id); selectRemaining();
    remember(); render();
  };
  // A decision can arrive while the workbench covers the entire conversation.
  // Suspend presentation only: native resources and the saved tab layout stay.
  let decisionInspection = false;
  const decisionPending = () => Boolean(shell.querySelector(".composer-region")?.hasAttribute("data-decision-pending"));
  const workbenchCoversConversation = () => layout.maximized || innerWidth <= 1100;
  const workbenchVisible = () => !stopped && layout.open &&
    !(decisionPending() && workbenchCoversConversation() && !decisionInspection);
  const revealConversation = () => {
    decisionInspection = false;
    if (stopped || !layout.open || !decisionPending() || !workbenchCoversConversation()) return false;
    render();
    return true;
  };
  const reveal = id => { if (!entries.has(id)) return; layout.active = id; if (layout.secondary === id) layout.secondary = ""; layout.open = true; remember(); render(); };
  const update = async (id, patch, current = () => true) => {
    const row = entries.get(id); if (!row || stopped || !current()) return;
    const saved = await bound(row).call("panel.update", { id, revision: row.revision, ...patch });
    if (stopped || !current() || entries.get(id) !== row) return;
    entries.set(id, saved); remember(); render(); return saved;
  };
  const handle = id => Object.freeze({ id, reveal: () => reveal(id), close: () => close(id), update: patch => update(id, patch) });
  let fileRecordChanges = Promise.resolve();
  fileEvents.addEventListener("changed", event => {
    if (event.detail.kind !== "move") return;
    fileRecordChanges = fileRecordChanges.then(async () => {
      const change = event.detail, move = path => path ? relocatedPath(path, change.path, change.destination, change.directory) : path;
      for (const [id, row] of entries) {
        if (stopped || !["mdo.editor", "mdo.files"].includes(row.type) || row.context.project !== change.project || mounts.get(id)?.edit) continue;
        // Mounted ready views retain their buffers themselves. Hidden/unready
        // records still need their persisted path and private draft migrated.
        const files = row.view_state?.files || {}, previous = row.params?.path || files.selected, next = move(previous), root = move(files.root), parameterRoot = move(row.params?.root);
        if (next === previous && root === files.root && parameterRoot === row.params?.root) continue;
        if (mounts.has(id)) disposeMount(id);
        const drafts = createFileDrafts({ context: { ...row.context, target: displayTarget, extension: row.owner }, panel: id });
        let draftSource = files.draft_path || "", copied = false;
        if (previous && next !== previous) {
          try { drafts.write(next, drafts.own(previous, draftSource) || { cleared: true }); copied = true; }
          catch { draftSource ||= previous; }
        }
        const saved = await bound(row).call("panel.update", { id, revision: row.revision,
          ...(row.params?.path ? { title: next.split(/[\\/]/).at(-1) } : {}),
          params: { ...row.params, ...(row.params?.path ? { path: next } : {}), ...(row.params?.root ? { root: parameterRoot } : {}) },
          view_state: { ...row.view_state, files: { ...files, selected: next, root, draft_path: copied ? "" : draftSource, expanded: (files.expanded || []).map(move) } },
        });
        entries.set(id, saved);
        if (copied) try { drafts.clear(previous); if (draftSource && draftSource !== previous) drafts.clear(draftSource); } catch { /* Keep redundant working copies. */ }
      }
      remember(); render();
    }).catch(error => { if (!stopped) toast(uiMessage("ui.panelManager.fileRenamedButPanelStateWasNotSavedValue1", { value1: error.message }, "文件已改名，但面板状态未保存：{value1}"), "error"); });
  });
  const rect = node => { const r = node.getBoundingClientRect(); return { x: Math.round(r.x), y: Math.round(r.y), width: Math.round(r.width), height: Math.round(r.height), scale: window.devicePixelRatio || 1 }; };
  const browserViews = new Map();
  const popupManager = createBrowserPopups({ bridge,api,views:browserViews,clientId,
    alive:()=>!stopped&&displayTarget===(isRemoteTarget()?targetState().selected.id:"local"),
    open:(browser,sdk,reveal,current)=>open("mdo.browser",{key:browser.id,title:browser.title||"新窗口",resource:{id:browser.id},reveal},sdk,undefined,current),
    closePanels:async (browser,current)=>{for(const [id,row] of [...entries]){if(!current())return;if(row.resource?.id===browser&&entries.get(id)===row)await close(id,()=>current()&&entries.get(id)===row);}},
    onError:error=>toast(error.message,"error") });
  const nativePopup = event => { void popupManager.reconcile(event.detail?.browser); };
  window.addEventListener("mdo-browser-popup",nativePopup);
  async function browserView(root, row, signal, mount) {
    const sameTarget = () => displayTarget === (isRemoteTarget() ? targetState().selected.id : "local");
    const preferred = () => layout.active === row.id || layout.secondary === row.id && mounts.get(layout.active)?.browserId !== row.resource.id;
    const lifetime = createBrowserViewLifetime({ row, signal, mount, mounts, entries, views: browserViews, close,
      alive: () => !stopped && sameTarget(), cleanupAlive: sameTarget,
      reconcile: id => popupManager.reconcile(id) });
    if (!lifetime.current()) return;
    const view = await mountBrowserView(root, { row, sdk: bound(row), signal, mount, bridge, clientId,
      alive: lifetime.current,
      canHide: lifetime.canHide,
      onDispose: lifetime.release,
      onBind: view => (preferred() || !browserViews.has(view.id)) && lifetime.bind(view),
      onRetired: () => { if (preferred() && lifetime.canRemount()) remount(row.id); },
      shown: () => preferred() && !root.hidden && workbenchVisible() && !document.hidden && navigation.get().view !== "settings",
      updateTitle: title => update(row.id, { title }, lifetime.current), openExternal: target => layoutApi.call("system.open", { target }), addContext,
      onEnd: lifetime.end });
    // A task can publish its dispatcher while this pane awaits native startup.
    // Keep that dispatcher; restart only the preferred, still-scoped UI mount
    // so an early retirement cannot leave an empty pane without callbacks.
    if (!lifetime.register(view) && preferred() && lifetime.canRemount()) remount(row.id);
  }
  async function mount(row) {
    const root = make("section", "wb-view"); root.setAttribute("role", "tabpanel"); root.tabIndex = 0; root.hidden = !workbenchVisible() || (row.id !== layout.active && row.id !== layout.secondary); content.append(root);
    const abort = new AbortController(), value = { root, abort, revision: row.revision, resourceRevision: 0, events: new EventTarget() }; mounts.set(row.id, value);
    value.resizeObserver = new ResizeObserver(() => value.events.dispatchEvent(new CustomEvent("resize", { detail: rect(root) }))); value.resizeObserver.observe(root);
    try {
      const definition = definitions.get(row.type); if (!definition) throw new Error(uiText("ui.panelManager.panelPluginIsNotLoadedValue1", { value1: row.type }, "面板插件未加载：{value1}"));
      const sdk = bound(row), signal = abort.signal, context = Object.freeze({ ...row.context, target: displayTarget, extension: row.owner });
      if (definition.mount || definition.render) {
        const events = value.events;
        const result = await (definition.mount || definition.render)(root, { panelId: row.id, sdk, api: sdk, context, params: row.params || {}, resource: row.resource, signal, events,
          addContext, viewState: row.view_state || {}, update: patch => update(row.id, patch), setDirty: callback => { value.dirty = callback; } });
        if (typeof result === "function") value.dispose = result; else if (result) Object.assign(value, result);
        if (signal.aborted) value.dispose?.(); return;
      }
      if (definition.renderer === "custom") {
        const render = renderers.get(definition.frontend || row.type);
        if (!render) throw new Error(uiText("ui.panelManager.pluginRendererIsNotLoadedYetValue1", { value1: definition.frontend || row.type }, "插件渲染器尚未加载：{value1}"));
        const resource = row.resource?.id ? await sdk.call("resource.get", { id: row.resource.id }, { signal }) : null;
        value.resourceRevision = resource?.revision || 0;
        const dispose = await render(root, resource?.value ?? row.params ?? {}, { sdk, context, signal, events: value.events, addContext });
        if (typeof dispose === "function") value.dispose = dispose; if (signal.aborted) value.dispose?.(); return;
      }
      if (definition.renderer === "browser") { await browserView(root, row, signal, value); return; }
      if (definition.renderer === "editor") {
        const { path, space = "workspace" } = row.params || {};
        const file = await sdk.call("fs.read", { path, space, limit: 262144 }, { signal });
        if (typeof file.text !== "string" || file.bytes !== file.size) throw new Error(uiText("ui.panelManager.theEditorSupportsCompleteUtf8TextFilesUp", {}, "编辑器支持完整的 UTF-8 文本文件，大小上限 256 KiB"));
        const editor = make("textarea", "wb-document-editor"); editor.value = file.text; writeUiAttribute(editor, "aria-label", path);
        let dirty = false; value.dirty = () => dirty; editor.oninput = () => { dirty = true; };
        const saveButton = button(uiMessage("sidebar.save", {}, "保存"), async () => {
          saveButton.disabled = true;
          try { const saved = await sdk.call("fs.write", { path, space, text: editor.value, revision: file.revision }, { signal }); file.revision = saved.revision; dirty = false; writeUiText(saveButton, uiMessage("settings.saved", {}, "已保存")); }
          finally { saveButton.disabled = false; }
        });
        root.append(editor, saveButton); return;
      }
      if (definition.renderer === "web") {
        const url = safeBrowserUrl(row.params?.url || row.resource?.url);
        /* Never let preview content share the host origin or native bridge. */
        if (new URL(url).origin === location.origin) throw new Error(uiText("ui.panelManager.previewPagesNeedASeparateOriginAndCannotPoint", {}, "预览页必须使用独立源，不能指向 mdo 主界面"));
        if (bridge.available()) {
          const browser = await sdk.call("browser.create", { client: clientId, key: `preview-${row.id}`, url }, { signal });
          await browserView(root, { ...row, resource: { id: browser.id } }, signal, value); return;
        }
        const toolbar = make("div", "wb-toolbar"), frame = make("iframe", "wb-preview");
        frame.setAttribute("sandbox", "allow-scripts allow-forms"); frame.referrerPolicy = "no-referrer"; writeUiAttribute(frame, "title", title(row));
        toolbar.append(button(uiMessage("resource.refresh", {}, "刷新"), () => { frame.src = url; }), button(uiMessage("account.phone", {}, "手机"), () => { frame.style.width = "390px"; }), button(uiMessage("ui.panelManager.responsive", {}, "自适应"), () => { frame.style.width = "100%"; }), button(uiMessage("ui.panelManager.orientation", {}, "横竖屏"), () => { frame.style.width = frame.style.width === "844px" ? "390px" : "844px"; }));
        root.append(toolbar, frame); frame.src = url; value.dispose = () => { frame.src = "about:blank"; }; return;
      }
      if (definition.renderer === "surface") {
        const toolbar = make("div", "wb-toolbar"), canvas = make("canvas", "wb-surface"); canvas.width = Math.max(1,Math.min(4096,row.params?.width || 1280)); canvas.height = Math.max(1,Math.min(4096,row.params?.height || 720)); root.append(toolbar, canvas);
        const input = createSurfaceInput({ canvas, toolbar, sdk, stream: row.params?.input_stream, signal, onError: error => toast(error.message, "error") });
        value.dispose = () => input.dispose(); value.visible = visible => { if (!visible) input.stop(); };
        const stream = row.params?.stream; if (!stream) throw new Error(uiText("ui.panelManager.interactiveSurfacesRequireAStreamHandleFromThePlugin", {}, "操作画面需要插件提供 stream 句柄"));
        let frame = [], bytes = 0;
        const pump = async () => { while (!signal.aborted) {
          if (root.hidden || document.hidden) { await new Promise(resolve => setTimeout(resolve, 150)); continue; }
          let chunk;
          try { chunk = await sdk.call("stream.read", { handle: stream, limit: 16384, timeout_ms: 500 }, { signal }); }
          catch (error) { if (error.code === "sdk_stream_would_block") continue; throw error; }
          if (!chunk.base64) { if (chunk.eof) break; await new Promise(resolve => setTimeout(resolve, 25)); continue; }
          /* Image frames use uint32 little-endian length + encoded image. */
          for (const byte of Uint8Array.from(atob(chunk.base64), c => c.charCodeAt(0))) frame.push(byte);
          while (frame.length >= 4) {
            bytes = new DataView(Uint8Array.from(frame.slice(0, 4)).buffer).getUint32(0, true);
            if (!bytes || bytes > 1048576) throw new Error(uiText("ui.panelManager.invalidFrameLength", {}, "画面帧长度无效")); if (frame.length < bytes + 4) break;
            const encoded = Uint8Array.from(frame.slice(4, bytes + 4)); validateImageFrame(encoded);
            const image = await createImageBitmap(new Blob([encoded])); frame = frame.slice(bytes + 4);
            if (!signal.aborted) canvas.getContext("2d").drawImage(image, 0, 0, canvas.width, canvas.height); image.close();
          }
          if (chunk.eof) { if (frame.length) throw new Error(uiText("ui.panelManager.frameStreamInterruptedBeforeFrameCompletion", {}, "画面流在帧结束前中断")); break; }
        } };
        void pump().catch(error => { input.stop(); if (!signal.aborted) fail(root, error, () => remount(row.id)); }); return;
      }
      const resource = row.resource?.id ? await sdk.call("resource.get", { id: row.resource.id }, { signal }) : { value: row.params || {} };
      value.resourceRevision = resource.revision || 0;
      const data = resource.value;
      if (definition.renderer === "diff") {
        const files = Array.isArray(data?.files) ? data.files : [{ path: data?.path || uiText("ui.startView.changes", {}, "变更"), patch: data?.patch || String(data || "") }];
        for (const file of files.slice(0, 256)) {
          const details = make("details", "wb-diff"), summary = make("summary", "", file.path), pre = make("pre"); details.open = true;
          for (const line of String(file.patch || "").split("\n")) pre.append(make("div", line.startsWith("+") ? "wb-added" : line.startsWith("-") ? "wb-removed" : "", line));
          details.append(summary, pre); root.append(details);
        }
      } else if (definition.renderer === "plan" && Array.isArray(data?.items)) {
        for (const [index, item] of data.items.entries()) {
          const label = make("label", "wb-plan-item"), input = make("input"); input.type = "checkbox"; input.checked = Boolean(item.done); input.disabled = Boolean(row.params?.readonly || !resource.id);
          input.onchange = async () => {
            input.disabled = true;
            try {
              const items = data.items.map((entry, at) => at === index ? { ...entry, done: input.checked } : entry);
              await sdk.call("resource.put", { id: resource.id, revision: resource.revision, kind: resource.kind, title: resource.title, value: { ...data, items } }, { signal });
              remount(row.id);
            } catch (error) { input.checked = Boolean(item.done); input.disabled = false; toast(uiMessage("ui.panelManager.planWasNotSavedValue1", { value1: error.message }, "计划未保存：{value1}"), "error"); }
          };
          label.append(input, document.createTextNode(item.text || "")); root.append(label);
        }
      } else {
        const text = typeof data === "string" ? data : data?.text || JSON.stringify(data, null, 2);
        root.append(renderSourceMarkdown(text));
        if (resource.id && !row.params?.readonly) root.append(button(uiMessage("timeline.edit", {}, "编辑"), () => {
          const editor = make("textarea", "wb-document-editor"); editor.value = text; let dirty = false;
          value.dirty = () => dirty; editor.oninput = () => { dirty = true; };
          const saveButton = button(uiMessage("sidebar.save", {}, "保存"), async () => {
            saveButton.disabled = true;
            try {
              const saved = await sdk.call("resource.put", { id: resource.id, revision: resource.revision, kind: resource.kind, title: resource.title,
                value: typeof data === "string" ? editor.value : { ...data, text: editor.value } }, { signal });
              resource.revision = saved.revision; dirty = false; remount(row.id);
            } finally { saveButton.disabled = false; }
          });
          root.replaceChildren(editor, saveButton); editor.focus();
        }));
      }
      root.append(button(uiMessage("ui.panelManager.quoteInConversation", {}, "引用到对话"), () => {
        const selection = document.getSelection(), selected = selection?.toString();
        const text = selected && root.contains(selection.anchorNode) && root.contains(selection.focusNode) ? selected : typeof data === "string" ? data : JSON.stringify(data);
        addContext({ title: title(row), content: text, source: row.resource?.id || row.id, context: row.context });
      }));
    } catch (error) { value.status = { status:"error", message:String(error.message || error).slice(0,512) }; if (!abort.signal.aborted) fail(root, error, () => remount(row.id), () => close(row.id, () => !abort.signal.aborted && mounts.get(row.id) === value && entries.get(row.id) === row)); }
    finally {
      if (!abort.signal.aborted) {
        value.status ||= { status:"ready" };
        void bound(row).call("panel.report", { id:row.id, client:clientId, value:{ ...value.status, visible:!root.hidden } }).catch(() => {});
      }
    }
  }
  const remount = id => { disposeMount(id); const row = entries.get(id); if (row) { void mount(row).then(render); } };
  function render() {
    if (stopped) return;
    if (!decisionPending()) decisionInspection = false;
    const open = workbenchVisible();
    shell.dataset.workbench = open ? "open" : "closed"; shell.toggleAttribute("data-workbench-maximized", layout.maximized && open);
    const sidebar = Number.parseFloat(shell.style.getPropertyValue("--sidebar-column")) || 0;
    shell.style.setProperty("--workbench-width", `${Math.min(layout.width, Math.max(320, innerWidth - sidebar - 360))}px`); dock.hidden = !open;
    writeUiAttribute(opener, "title", open ? uiMessage("ui.panelManager.hideRightSidebar", {}, "隐藏右侧栏") : uiMessage("ui.panelManager.showRightSidebar", {}, "展开右侧栏"));
    writeUiAttribute(opener, "aria-label", opener.title); opener.setAttribute("aria-expanded", String(open));
    tabs.replaceChildren();
    for (const id of layout.order) {
      const row = entries.get(id); if (!row) continue;
      const tab = make("div", "wb-tab"), select = button(`${row.pinned ? "● " : ""}${title(row)}`, () => reveal(id), "wb-tab-select");
      tab.draggable = true; tab.dataset.panel = id; select.setAttribute("role", "tab"); select.setAttribute("aria-selected", String(id === layout.active));
      const closeTab = iconButton("close", uiMessage("ui.panelManager.closeValue1", { value1: title(row) }, "关闭{value1}"), () => close(id), error => toast(error.message, "error")); closeTab.className = "wb-tab-close";
      tab.append(select, closeTab);
      tab.ondragstart = event => { dragId = id; event.dataTransfer?.setData("text/mdo-panel", id); };
      tab.ondragover = event => { if (dragId) event.preventDefault(); };
      tab.ondrop = event => { if (!dragId) return; event.preventDefault(); layout.order = reorderPanel(layout.order, dragId, id); dragId = ""; remember(); render(); };
      select.onkeydown = event => {
        if (["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) { event.preventDefault(); const offset = event.key === "ArrowLeft" ? -1 : 1, index = layout.order.indexOf(id); reveal(event.key === "Home" ? layout.order[0] : event.key === "End" ? layout.order.at(-1) : layout.order[(index + offset + layout.order.length) % layout.order.length]); tabs.querySelector('[aria-selected="true"]')?.focus(); }
        if (event.key === "Delete") { event.preventDefault(); void close(id); }
      }; tabs.append(tab);
    }
    for (const [id, mounted] of mounts) {
      const visible = open && !document.hidden && (id === layout.active || id === layout.secondary); mounted.root.hidden = !visible;
      mounted.visible?.(visible);
      if (visible && entries.get(id)?.type === "mdo.new-tab") mounted.refresh?.();
      if (mounted.lastVisible !== visible) {
        mounted.lastVisible = visible; mounted.events?.dispatchEvent(new CustomEvent("visibility", { detail: visible }));
      }
      const row = entries.get(id), bounds = rect(mounted.root), report = { ...mounted.status, visible, width: bounds.width, height: bounds.height };
      const identity = JSON.stringify(report);
      if (row && mounted.lastReport !== identity) { mounted.lastReport = identity; void bound(row).call("panel.report", { id, client: clientId, value: report }).catch(() => { mounted.lastReport = ""; }); }
    }
    content.classList.toggle("wb-split", Boolean(layout.secondary));
    for (const id of [layout.active, layout.secondary]) if (id && entries.has(id) && !mounts.has(id)) void mount(entries.get(id)).then(render);
    /* Bound expensive hidden views while keeping their lightweight records. */
    const hidden = [...mounts].filter(([id, mounted]) => id !== layout.active && id !== layout.secondary && !mounted.dirty?.());
    for (const [id] of hidden.slice(0, Math.max(0, mounts.size - 8))) disposeMount(id);
  }
  const more = iconButton("more", uiMessage("ui.panelManager.moreWorkspaceActions", {}, "工作区更多操作"), () => {}), menu = popupMenu(more, () => [
    { label: entries.get(layout.active)?.pinned ? uiText("ui.panelManager.unpin", {}, "取消固定") : uiText("ui.panelManager.pin", {}, "固定"), icon: entries.get(layout.active)?.pinned ? "unpin" : "pin", checked: Boolean(entries.get(layout.active)?.pinned), disabled: !entries.has(layout.active), execute: () => { const row = entries.get(layout.active); return row && update(row.id, { pinned: !row.pinned }); } },
    { label: layout.secondary ? uiText("ui.panelManager.exitSideBySideView", {}, "退出并排") : uiText("ui.panelManager.sideBySideView", {}, "并排"), icon: "split", checked: Boolean(layout.secondary), disabled: layout.order.length < 2, execute: () => { layout.secondary = layout.secondary ? "" : layout.order.find(id => id !== layout.active) || ""; remember(); render(); } },
    { label: layout.maximized ? uiText("ui.panelManager.restoreWidth", {}, "恢复宽度") : uiText("ui.panelManager.expand", {}, "展开"), icon: "expand", checked: layout.maximized, execute: () => { layout.maximized = !layout.maximized; remember(); render(); } },
    { icon: "panel-right", label: uiText("dock.collapseDecision", {}, "收起"), execute: () => { layout.open = false; remember(); render(); } },
  ], { onError: error => toast(error.message, "error") });
  top.append(tabs, iconButton("plus", uiMessage("ui.panelManager.newTab", {}, "新建标签页"), () => newTab(), error => toast(error.message, "error")), more);
  dock.append(resize, top, content); shell.append(dock);
  let pointerX, startWidth;
  resize.onpointerdown = event => { pointerX = event.clientX; startWidth = layout.width; resize.setPointerCapture(event.pointerId); event.preventDefault(); };
  resize.onpointermove = event => { if (!resize.hasPointerCapture(event.pointerId)) return; layout.width = Math.max(320, Math.min(960, startWidth + pointerX - event.clientX)); render(); };
  resize.onpointerup = event => { if (resize.hasPointerCapture(event.pointerId)) { resize.releasePointerCapture(event.pointerId); remember(); } };
  resize.onkeydown = event => { if (!["ArrowLeft", "ArrowRight"].includes(event.key)) return; event.preventDefault(); layout.width = Math.max(320, Math.min(960, layout.width + (event.key === "ArrowLeft" ? 24 : -24))); remember(); render(); };
  const resizeWindow = () => render(); window.addEventListener("resize", resizeWindow);
  const sidebarResize = new ResizeObserver(resizeWindow); const sidebarNode = shell.querySelector(".sidebar"); if (sidebarNode) sidebarResize.observe(sidebarNode);
  let overlayFrame = 0;
  const overlays = new MutationObserver(records => {
    if (records.some(record => record.attributeName === "data-decision-pending")) render();
    if (!browserViews.size || overlayFrame || stopped) return;
    overlayFrame = requestAnimationFrame(() => { overlayFrame = 0; for (const mounted of mounts.values()) mounted.visible?.(workbenchVisible() && !document.hidden && !mounted.root.hidden); });
  });
  overlays.observe(document.body, { subtree:true, childList:true, attributes:true, attributeFilter:["open","hidden","aria-expanded","data-settings-open","data-decision-pending"] });
  document.addEventListener("visibilitychange", resizeWindow);
  const beforeUnload = event => { if (bridge.busy() || [...mounts.values()].some(mounted => mounted.dirty?.())) { event.preventDefault(); event.returnValue = ""; } };
  window.addEventListener("beforeunload", beforeUnload);
  async function open(type, params = {}, scopedApi = api, definition, current = () => true) {
    const check = () => { if (stopped) throw new Error(uiText("ui.panelManager.workspaceExited", {}, "工作区已退出")); if (!current()) throw new DOMException("原标签页或任务已改变", "AbortError"); };
    check();
    if (definition) definitions.set(type, definition);
    const client = scopedApi.bind({});
    if (type === "mdo.editor" && params.params?.path) {
      const scope = await client.call("sdk.context"); check();
      const same = (a, b) => (a || "") === (b || "");
      const existing = [...entries.values()].find(row => row.type === type && filePathKey(row.params?.path) === filePathKey(params.params.path) && row.owner === scope.extension && ["project", "session", "run"].every(key => same(row.context[key], scope[key])));
      if (existing) {
        reveal(existing.id);
        const mounted = mounts.get(existing.id);
        if (params.params.edit && mounted?.edit) await mounted.edit();
        if (params.params.line && mounted?.locate) await mounted.locate(params.params.line);
        if ((!mounted?.edit && params.params.edit) || (!mounted?.locate && params.params.line)) {
          await update(existing.id, { params: { ...existing.params, ...params.params } }); if (!mounts.get(existing.id)?.dirty?.()) remount(existing.id);
        }
        return handle(existing.id);
      }
    }
    if (type === "mdo.changes" && params.params?.scope === "turn") {
      const scope = await client.call("sdk.context");
      const existing = [...entries.values()].find(row => row.type === type && row.key === params.key && row.owner === scope.extension &&
        ["project", "session", "run"].every(key => (row.context[key] || "") === (scope[key] || "")));
      if (existing) {
        disposeMount(existing.id);
        await update(existing.id, { params: params.params });
        reveal(existing.id); return handle(existing.id);
      }
    }
    const row = await client.call("panel.open", { ...params, type, client: clientId });
    check();
    entries.set(row.id, row); if (!layout.order.includes(row.id)) layout.order.push(row.id);
    if (params.reveal !== "background" || !layout.active) reveal(row.id); else { remember(); render(); }
    return handle(row.id);
  }
  async function newTab() { return open("mdo.new-tab", { title: uiText("ui.startView.newTab", {}, "新标签页") }); }
  async function toggleWorkbench() {
    await ensure();
    if (layout.open && !workbenchVisible()) { decisionInspection = true; render(); return; }
    decisionInspection = false;
    if (!layout.open && !layout.order.length) return newTab();
    layout.open = !layout.open; remember(); render();
  }
  definitions.set("mdo.new-tab", { title: uiText("ui.startView.newTab", {}, "新标签页"), renderer: "custom", mount(root, { sdk, signal, panelId, context }) {
    // An explicit click owns one admission key. Retrying an uncertain open
    // finds its original resource rather than creating another browser/shell.
    const keys = new Map(), history = [];
    const key = type => { if (!keys.has(type)) keys.set(type, `start-${crypto.randomUUID()}`); return keys.get(type); };
    const launch = async type => {
      if (signal.aborted) return;
      let handle; const pinned = Boolean(entries.get(panelId)?.pinned);
      if (type === "mdo.browser") {
        const browser = await sdk.call("browser.create", { client: clientId, key: key(type) });
        handle = await open(type, { key: browser.id, title: uiText("ui.startView.browser", {}, "浏览器"), resource: { id: browser.id }, pinned }, sdk);
      } else if (type === "mdo.terminal") {
        let terminal;
        try { terminal = await sdk.call("terminal.create", { key: key(type) }); }
        catch (error) {
          if (error.code !== "terminal_limit") throw error;
          handle = await open(type, { key: "terminal-manager", title: uiText("ui.terminalView.terminal", {}, "终端"), pinned }, sdk);
          toast(uiMessage("ui.panelManager.terminalLimitReachedSelectAnExistingTerminalOrClear", {}, "终端名额已满。请选择已有终端，或在更多操作中清理失效项目的记录。"));
        }
        if (terminal) handle = await open(type, { key: terminal.id, title: uiText("ui.terminalView.terminal", {}, "终端"), params: { terminal: terminal.id }, pinned }, sdk);
      } else {
        const descriptor = definitions.get(type);
        await descriptor?.registration;
        const client = descriptor?.api?.bind(context) || sdk.bind(descriptor?.owner ? { extension: descriptor.owner } : {});
        handle = await open(type, { key: "workspace", title: descriptor?.title || type, pinned }, client);
      }
      if (!signal.aborted && handle.id !== panelId) await close(panelId);
      return handle;
    };
    const view = mountStartView(root, { signal, context, launch,
      contributions: () => [...definitions].filter(([id, definition]) => !id.startsWith("mdo.") && (definition.renderer !== "custom" || definition.mount || definition.render || renderers.has(definition.frontend || id))).map(([id, definition]) => ({ ...definition, id })),
      opened: () => [...entries.values()].filter(row => row.type !== "mdo.new-tab").map(row => ({ id: row.id, title: title(row), type: row.type })).concat(history.filter(row => ![...entries.values()].some(panel => panel.resource?.id === row.browser?.id))),
      resume: async id => { const item = history.find(row => row.id === id); if (item && !entries.has(id)) { const browser = item.browser; await open("mdo.browser", { key: browser.id, resource: { id: browser.id }, title: item.title }, api.bind({ ...browser.context, extension: browser.owner })); } else reveal(id); if (!signal.aborted) await close(panelId); },
    });
    void sdk.call("browser.list", { client: clientId }, { signal }).then(browsers => {
      if (signal.aborted) return;
      for (const browser of browsers) history.push({ id: `resume-${browser.id}`, title: browser.title || browser.url || uiText("ui.startView.browser", {}, "浏览器"), type: "mdo.browser", browser });
      view.refresh();
    }).catch(() => {});
    return view;
  } });
  for (const [id, renderer, label] of [["mdo.browser", "browser", uiText("ui.startView.browser", {}, "浏览器")], ["mdo.document", "document", uiText("ui.panelManager.document", {}, "文档")], ["mdo.plan", "plan", uiText("ui.panelManager.plan", {}, "计划")], ["mdo.diff", "diff", uiText("ui.startView.changes", {}, "变更")], ["mdo.preview", "web", uiText("ui.panelManager.webPreview", {}, "网页预览")], ["mdo.editor", "editor", uiText("ui.panelManager.fileEditor", {}, "文件编辑")]]) definitions.set(id, { title: label, renderer });
  const openFile = async (path, client, line = 1) => {
    const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(JSON.stringify(["native", path])));
    const key = [...new Uint8Array(digest)].map(value => value.toString(16).padStart(2, "0")).join("");
    const panel = await open("mdo.editor", { key, title: path.split(/[\\/]/).at(-1), params: { path, space: "native", line } }, client);
    const locating = mounts.get(panel.id)?.locate?.(line); if (locating) await locating; return panel;
  };
  for (const [id, title] of [["mdo.files", uiText("modelConfig.file", {}, "文件")], ["mdo.editor", uiText("modelConfig.file", {}, "文件")]]) definitions.set(id, { title, renderer: "custom", mount: (root, options) => mountFilesView(root, { ...options, fileEvents, openFile: path => openFile(path, options.sdk) }) });
  definitions.set("mdo.task-plan", { title: uiText("ui.panelManager.conversationPlan", {}, "会话计划"), renderer: "custom", mount(root, { sdk, context, signal }) {
    if (!context.session) { root.append(make("p", "", uiMessage("ui.panelManager.selectAConversationToViewItsTaskPlan", {}, "请先选择一个会话，查看它的任务计划。"))); return; }
    let timer, previous = "";
    const refresh = async () => {
      try {
        const plan = await sdk.call("product.projects.by_project.sessions.by_session.todo.get", { path: { project: context.project, session: context.session } }, { signal });
        const identity = JSON.stringify(plan);
        if (identity !== previous && !signal.aborted) {
          previous = identity; root.replaceChildren(make("h2", "", uiMessage("ui.panelManager.conversationPlan", {}, "会话计划")));
          if (!plan.items?.length) root.append(make("p", "", uiMessage("ui.panelManager.thisConversationHasNoTaskPlanYet", {}, "这个会话尚未生成任务计划。")));
          for (const item of plan.items || []) { const line = make("label", "wb-plan-item"), checked = make("input"); checked.type = "checkbox"; checked.checked = Boolean(item.done); checked.disabled = true; line.append(checked, document.createTextNode(item.text || "")); root.append(line); }
        }
      } catch (error) { if (!signal.aborted && !previous) fail(root, error, refresh); }
      finally { if (!signal.aborted) timer = setTimeout(refresh, 2500); }
    };
    void refresh(); return () => clearTimeout(timer);
  } });
  definitions.set("mdo.changes", { title: uiText("ui.startView.changes", {}, "变更"), renderer: "custom", mount: (root, options) => mountChangesView(root, { ...options, openFile: (path, line) => openFile(path, options.sdk, line) }) });
  definitions.set("mdo.terminal", { title: uiText("ui.terminalView.terminal", {}, "终端"), renderer: "custom", mount: mountTerminalView });
  async function synchronize() {
    if (stopped) return;
    try {
      const types = await api.call("panel.types");
      const currentTypes = new Set(types.map(type => type.id));
      for (const id of discovered) if (!currentTypes.has(id)) { discovered.delete(id); definitions.delete(id); }
      for (const type of types) if (!definitions.has(type.id) || discovered.has(type.id)) { definitions.set(type.id, type); discovered.add(type.id); }
      const rows = await api.call("panel.list", { client: clientId }); if (stopped) return;
      const live = new Set(rows.map(row => row.id));
      for (const row of rows) {
        const previous = entries.get(row.id); entries.set(row.id, row);
        if (!layout.order.includes(row.id)) layout.order.push(row.id);
        if (panelActivationRequested(row, previous)) { layout.active = row.id; layout.open = true; }
        if (previous && previous.revision !== row.revision && !mounts.get(row.id)?.dirty?.()) disposeMount(row.id);
        const mounted = mounts.get(row.id);
        if (mounted?.resourceRevision && !mounted.root.hidden && row.resource?.id) {
          const resource = await bound(row).call("resource.get", { id: row.resource.id });
          if (resource.revision !== mounted.resourceRevision && !mounted.dirty?.()) disposeMount(row.id);
        }
      }
      for (const id of entries.keys()) if (!live.has(id)) { disposeMount(id); entries.delete(id); }
      for (const [id, view] of browserViews) {
        try { await bound(view.row).call("browser.get", { id }); }
        catch (error) {
          if (error.status !== 404) continue;
          await bridge.call("close", { browser: id }).catch(() => {}); browserViews.delete(id);
          for (const [panelId, panel] of [...entries]) if (definitions.get(panel.type)?.renderer === "browser" && panel.resource?.id === id) await close(panelId);
        }
      }
      await popupManager.scan();
      selectRemaining();
      render();
    } catch { /* Existing panels remain visible during a transient disconnect. */ }
    finally { if (!stopped) syncTimer = setTimeout(sync, document.hidden ? 10000 : 2000); }
  }
  function sync() {
    if (syncing) return syncing;
    clearTimeout(syncTimer); syncing = synchronize().finally(() => { syncing = null; }); return syncing;
  }
  async function load() {
    const saved = await layoutApi.call("panel.layout.get", { id: profile }); revision = saved.revision;
    if (!edited) layout = normalizeLayout(saved.value); ready = true;
    for (const item of (Array.isArray(saved.value?.restore) ? saved.value.restore : []).slice(0, 64)) {
      try {
        const client = api.bind({ ...item.context, extension: item.owner });
        let row = await client.call("panel.get", { id: item.id });
        if (row.client !== clientId) row = await client.call("panel.attach", { id: row.id, client: clientId, revision: row.revision });
        entries.set(row.id, row);
      } catch { /* Missing plugins/resources or a live other window stay detached. */ }
    }
    for (const [id, definition] of definitions) await api.call("panel.register", { id, title: definition.title, renderer: definition.renderer });
    await sync(); if (dirty) void save();
  }
  let loading;
  const ensure = () => loading ||= load().catch(error => { loading = null; throw error; });
  const opener = button("", toggleWorkbench, "icon-button"); opener.append(icon("panel-right")); opener.id = "new-workbench-tab";
  shell.querySelector(".header-actions")?.append(opener);
  const shortcut = event => { if ((event.ctrlKey || event.metaKey) && event.shiftKey && event.code === "KeyB" && !event.isComposing && !event.repeat) { event.preventDefault(); void ensure().then(newTab).catch(error => toast(error.message, "error")); } };
  document.addEventListener("keydown", shortcut); render();
  const nativeShortcut = event => {
    if (event.detail.key === "new-tab") { void ensure().then(newTab).catch(error => toast(error.message,"error")); return; }
    for (const [id, mounted] of mounts) if (mounted.browserId === event.detail.browser) {
      if (event.detail.key === "address") { const input = mounted.root.querySelector(".wb-address"); input?.focus(); input?.select(); }
      else if (event.detail.key === "close-tab") void close(id).catch(error => toast(error.message,"error"));
    }
  };
  window.addEventListener("mdo-browser-shortcut", nativeShortcut);
  return Object.freeze({ ensure, revealConversation, open: async (...args) => { await ensure(); return open(...args); },
    openFile: async (...args) => { await ensure(); return openFile(...args); }, newTab: async () => { await ensure(); return newTab(); },
    register(id, descriptor) { discovered.delete(id); definitions.set(id, descriptor);
      // Restored rows can mount before asynchronous plugin activation. Replace
      // their temporary missing-renderer view when the real definition arrives.
      for (const [key, row] of entries) if (row.type === id) remount(key);
      return () => {
      if (definitions.get(id) !== descriptor) return; definitions.delete(id);
      for (const [key, row] of entries) if (row.type === id) {
        disposeMount(key);
        // Page shutdown detaches visual mounts, while the saved layout keeps
        // durable rows for reload. A live plugin retirement still closes them.
        if (!stopped) void bound(row).call("panel.close", { id: key }).catch(error => toast(error.message, "error"));
      }
    }; },
    rendererChanged(id) { for (const [key, row] of entries) if (row.type === id || definitions.get(row.type)?.frontend === id) remount(key); },
    canLeave: () => !bridge.busy() && ![...mounts.values()].some(mounted => mounted.dirty?.()),
    async retireOwner(client) {
      const panels = await client.call("panel.list"), browsers = await client.call("browser.list");
      for (const row of panels) if (row.client === clientId) { await client.bind(row.context).call("panel.close", { id: row.id }); disposeMount(row.id); entries.delete(row.id); }
      for (const row of browsers) if (row.client === clientId) { await client.bind(row.context).call("browser.close", { id: row.id }); await bridge.call("close", { browser: row.id }).catch(() => {}); browserViews.delete(row.id); }
      selectRemaining(); remember(); render();
    },
    async execute(action) {
      await ensure();
      if (action.action === "workbench.reveal") { await sync(); reveal(action.params.id); return { id: action.params.id }; }
      const { command, id, ...params } = action.params;
      let createdNavigationRef=null;
// Inserted into the existing workbench executor. Actions run in the visible
// native viewport, with its ordinary toolbar and user takeover affordance.
if(['observe','act','navigate_to','wait_for','dialog','chooser','capture','upload','download','save_download'].includes(command)&&!browserViews.has(id)){
  const caller=api.bind(action.context||{}),browser=await caller.call('browser.get',{id});
  if(isRemoteTarget()&&browser.url&&['localhost','127.0.0.1','[::1]'].includes(new URL(browser.url).hostname))throw new Error('目标设备的本地网址需要预览服务映射');
  try{const created=await ensureNativeBrowser({bridge,sdk:caller,browser,clientId,requireDownloads:true,requireAutomation:true,
    alive:()=>!stopped&&displayTarget===(isRemoteTarget()?targetState().selected.id:'local'),bounds:{x:0,y:0,width:1024,height:768,scale:1}});
    if(created?.created===true&&created.initial_navigation_pending===true)createdNavigationRef=created.navigation_ref;
  }
  catch(error){
    if(error.code==='unsupported_capability')return{ok:false,action:action.id,error:{code:error.code,message:error.message,capability_reason:error.capability_reason,effect_may_have_occurred:false}};
    if(error.code==='native_create_failed')return{ok:false,action:action.id,error:{code:error.code,message:error.message,creation_reason:error.creation_reason,
      native_create:error.native_create,effect_may_have_occurred:error.effect_may_have_occurred===true}};
    throw error;
  }
  browserViews.set(id,{row:browser,execute:(operation,parameters={})=>bridge.call(operation,{browser:id,...parameters})});
}
if (command === "act" || command === "navigate_to" || command === "capture" || command === "upload" && ["set","clear"].includes(params.action)) {
  const caller = api.bind(action.context || {});
  const panel = await caller.call("panel.open", { type: "mdo.browser", client: clientId,
    key: id, resource: { id }, reveal: "activate" });
  await sync(); reveal(panel.id);
  const deadline = performance.now() + Math.min(10000, params.timeout_ms || 10000);
  let ready = false, phase = "waiting_for_panel_mount";
  while (!stopped && performance.now() < deadline) {
    const current = browserViews.get(id);
    if (current?.row.id === panel.id) {
      const state = await current.execute("state");
      const mounted = mounts.get(panel.id);
      phase = `visible=${Boolean(state.visible)},document_hidden=${document.hidden},active_matches=${layout.active===panel.id},root_hidden=${mounted?.root.hidden},mount_status=${mounted?.status?.status},mount_error=${mounted?.status?.message||""},viewport=${state.controller_bounds?.width}x${state.controller_bounds?.height},renderer_failed=${Boolean(state.process_failed)}`;
      // A page-network error intentionally hides the native surface behind its
      // error card. Explicit navigation must be able to replace that page; it
      // sends no pointer input and its normal dispatcher guards still apply.
      let navigationReady = false;
      if(command==='navigate_to'&&typeof state.error==='string'&&state.error&&state.automation===true&&
         !state.process_failed&&!state.manual&&!state.creating&&!state.close_requested&&!state.closed_by_page&&!state.dialog_open&&!state.popup_open&&
         !document.hidden&&layout.open&&layout.active===panel.id&&mounted?.root.isConnected===true&&mounted.root.hidden===false&&
         mounted.status?.status==='error'&&mounted.status.message===state.error){
        const surface=mounted.root.querySelector('.wb-browser-surface')?.getBoundingClientRect(),bounds=state.controller_bounds;
        const unobstructed=![...document.querySelectorAll('dialog[open], [role=menu]:not([hidden])')].some(node=>node.getClientRects().length);
        navigationReady=unobstructed&&[surface?.width,surface?.height,bounds?.width,bounds?.height].every(number=>Number.isFinite(number)&&number>0);
      }
      if (state.visible===true||navigationReady) { ready = true; break; }
    }
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  if (!ready) throw Error(`The browser action viewport could not be shown (${phase})`);
}
      if (command === "capabilities") return bridge.available() ? bridge.call("capabilities") : { native: false, embedded: false, snapshot: false, screenshot: false, input: false };
      let view = browserViews.get(id);
      if (!view) {
        const client = api.bind(action.context || {}), browser = await client.call("browser.get", { id });
        if (isRemoteTarget() && browser.url && ["localhost","127.0.0.1","[::1]"].includes(new URL(browser.url).hostname)) throw new Error(uiText("ui.panelManager.localUrlsOnTheTargetDeviceNeedPreviewService", {}, "目标设备的本地网址需要预览服务映射"));
        await ensureNativeBrowser({bridge,sdk:client,browser,clientId,alive:()=>!stopped&&displayTarget===(isRemoteTarget()?targetState().selected.id:"local"),bounds:{x:0,y:0,width:1024,height:768,scale:1}});
        view = { row: browser, execute: (operation, parameters = {}) => bridge.call(operation, { browser:id, ...parameters }) }; browserViews.set(id, view);
      }
      const routedCommand=["observe","act","navigate_to","wait_for","capture","upload","execute_js"].includes(command);
      const frameState=routedCommand?await view.execute("state"):null;
      const executePage=(operation,parameters)=>view.execute(operation,parameters);
      const pageDriver=frameState?.frame_automation===true?createFrameDriver({execute:executePage,...(frameState.platform==="android-webview"?{nativeCapture:{navigation:frameState.navigation},nativeFileInputs:true}:{})}):frameState?.isolated_world?.adapter==="android-main-document-v1"?createDocumentDriver({execute:executePage}):null;
      const automation = await executeBrowserAutomation({ command,params,view,action,api:api.bind(action.context || {}),browser:id,pageDriver,initialNavigation:createdNavigationRef,alive:()=>!stopped&&displayTarget===(isRemoteTarget()?targetState().selected.id:"local") });
      if (automation.handled) return automation.result;
      if (command === "wait") {
        const deadline = Date.now() + Math.min(60000, Math.max(1, params.timeout_ms || 20000));
        let lastReceipt = 0;
        while (!stopped && Date.now() < deadline) {
          if (Date.now() - lastReceipt > 500) {
            const receipt = await api.call("ui.result", { id: action.id }); lastReceipt = Date.now();
            if (receipt.state === "cancelled") throw new Error(receipt.error || uiText("ui.panelManager.browserWaitCancelled", {}, "浏览器等待已取消"));
          }
          const state = await view.execute("state"); if (state.error) throw new Error(state.error);
          if (!state.loading) {
            const script = params.selector ? `Boolean(document.querySelector(${JSON.stringify(params.selector)})?.getClientRects().length)` : "document.readyState==='complete' && /^https?:$/.test(location.protocol)";
            const result = await view.execute("evaluate", { script });
            if (result.value) return { ready:true, url:state.url };
          }
          await new Promise(resolve => setTimeout(resolve,100));
        }
        throw new Error(uiText("ui.panelManager.timedOutWaitingForBrowserPageOrElement", {}, "等待浏览器页面或元素超时"));
      }
      return view.execute(command, { ...params, agent: true });
    },
    destroy() { stopped = true; popupManager.dispose(); window.removeEventListener("mdo-browser-popup",nativePopup); menu.dispose(); clearTimeout(syncTimer); clearTimeout(saveTimer); sidebarResize.disconnect(); overlays.disconnect(); cancelAnimationFrame(overlayFrame); for (const id of [...mounts.keys()]) disposeMount(id); bridge.dispose(); window.removeEventListener("mdo-browser-shortcut",nativeShortcut); window.removeEventListener("resize", resizeWindow); window.removeEventListener("beforeunload", beforeUnload); document.removeEventListener("visibilitychange", resizeWindow); document.removeEventListener("keydown", shortcut); opener.remove(); dock.remove(); },
  });
}

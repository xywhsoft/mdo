import { t, uiMessage } from "../../i18n.js";
import { createApplicationClient } from "../../api/application.js";
import { targetState } from "../../api/target.js";
import { copyText } from "../../utils/clipboard.js";
import { toast, errorMessage } from "../../utils/dom.js";
import { popupMenu } from "./controls.js";
import { createNativeBrowserBridge } from "./native-browser.js";

export function fileReference(path, sdk, signal, space = "native", deleted = false) {
  return { path, sdk, signal, space, deleted, target: targetState().selected };
}
export function sessionFiles(owner) {
  const { projectId: project, sessionId: session } = owner;
  return createApplicationClient(() => ({ project, session }));
}
export function changeReference(state, file, sdk, signal) {
  if (!file || file.directory) return null;
  const path = file.external ? file.path : `${state.repository.replace(/[\\/]$/, "")}/${file.path}`;
  return fileReference(path, sdk, signal, file.external ? "external" : "native",
    file.status?.includes("D") && !file.worktree_recreated);
}

function checkTarget(ref) {
  if (ref.signal?.aborted || ref.target !== targetState().selected) throw new DOMException("Cancelled", "AbortError");
}
async function inspect(ref, signal = ref.signal) {
  checkTarget(ref);
  if (ref.target?.mode === "view") {
    if (ref.space !== "native") throw new Error(t("fileMenu.readOnly"));
    return { path: ref.path, exists: !ref.deleted };
  }
  const info = await ref.sdk.call("files.action", { path: ref.path, space: ref.space, action: "inspect" }, { signal });
  checkTarget(ref);
  return info;
}
function failure(error) {
  if (error.name === "AbortError") return;
  const message = { file_reference_unavailable: "fileMenu.unavailable", file_action_unavailable: "fileMenu.noHandler",
    file_reference_changed: "fileMenu.changed" }[error.code];
  toast(message ? t(message) : errorMessage(error), "error");
}

export const openReference = ref => fileAction(ref).catch(failure);

export async function fileAction(ref, action = "open", info) {
  checkTarget(ref);
  info ??= await inspect(ref);
  checkTarget(ref);
  if (action === "copy") { await copyText(info.path); toast(t("markdown.copied")); return; }
  if (ref.target?.mode === "view") throw new Error(t("fileMenu.readOnly"));
  if (action !== "reveal" && (ref.deleted || !info.exists)) throw new Error(t("fileMenu.unavailable"));
  const confirm = action === "open" && info.confirm_required;
  if (confirm && !globalThis.confirm(t("fileMenu.confirm", { path: info.path, device: ref.target?.name || t("fileMenu.local") }))) return;
  checkTarget(ref);
  const parent = ref.deleted || !info.exists;
  if (info.platform === "android") {
    if (ref.target || !globalThis.XsBrowser?.request) throw new Error(t("fileMenu.foreground"));
    const bridge = createNativeBrowserBridge();
    try { await bridge.call("file_action", { action, path: info.path, parent }, { signal: ref.signal }); }
    catch (error) { if (error.name === "AbortError") throw error; throw new Error(t("fileMenu.noHandler")); }
    finally { bridge.dispose(); }
    return;
  }
  await ref.sdk.call("files.action", { path: ref.path, space: ref.space, action, parent_only: parent,
    ...(action !== "reveal" && { revision: info.revision }), ...(confirm && { confirm: true }) }, { signal: ref.signal });
}

export function fileMenuItems(ref, info) {
  const desktop = ref?.target?.mode !== "view" && !(info?.platform === "android" && ref?.target);
  const missing = ref?.deleted || (info && !info.exists);
  const item = (action, icon, label, hint, disabled) => ({ label, icon, hint, disabled, divider: action === "copy",
    execute: () => fileAction(ref, action, info) });
  return [
    item("open", "file", uiMessage("fileMenu.open"), missing ? uiMessage("fileMenu.missing") : uiMessage("fileMenu.defaultApp"), !desktop || missing),
    item("edit", "compose", uiMessage("fileMenu.edit"), uiMessage("fileMenu.defaultEditor"), !desktop || missing),
    item("reveal", "folder-open", uiMessage("fileMenu.reveal"), null, !desktop),
    item("copy", "copy", uiMessage("ui.filesView.copyPath")),
  ];
}

let dismiss;
async function showMenu(node, ref, point, extra) {
  dismiss?.();
  const lifetime = new AbortController(), { signal } = lifetime;
  let popup, observer;
  const cancel = () => {
    if (signal.aborted) return;
    lifetime.abort(); observer?.disconnect(); popup?.dispose();
    if (dismiss === cancel) dismiss = undefined;
  };
  dismiss = cancel;
  ref.signal?.addEventListener("abort", cancel, { once: true, signal });
  // An inspection over a remote connection may finish after the user has left.
  const pending = new AbortController();
  signal.addEventListener("abort", () => pending.abort(), { once: true });
  document.addEventListener("pointerdown", cancel, { capture: true, signal: pending.signal });
  document.addEventListener("keydown", cancel, { capture: true, signal: pending.signal });
  try {
    const info = await inspect(ref, pending.signal);
    if (signal.aborted || !node.isConnected) { cancel(); return; }
    popup = popupMenu(node, [...fileMenuItems(ref, info), ...extra()], {
      manual: true, point, heading: ref.target?.name, onClose: cancel, onError: failure,
    });
    popup.open();
    observer = new MutationObserver(() => { if (!node.isConnected) cancel(); });
    observer.observe(document.body, { childList: true, subtree: true });
  } catch (error) { if (!signal.aborted) failure(error); cancel(); }
  finally { pending.abort(); }
}

function selected(node) {
  const selection = document.getSelection?.();
  return selection && !selection.isCollapsed && selection.containsNode(node, true);
}
export function bindFileMenu(node, reference, extra = () => []) {
  const get = typeof reference === "function" ? reference : () => reference;
  let hold, touch, suppressUntil = 0;
  const stop = () => { clearTimeout(hold); touch = null; };
  const show = (event, keyboard = false) => {
    const fromTouch = touch || event.pointerType === "touch";
    stop();
    const ref = get();
    if (!ref || selected(node)) return;
    event.preventDefault(); event.stopPropagation();
    if (!keyboard && Date.now() < suppressUntil) return;
    if (fromTouch) suppressUntil = Date.now() + 1000;
    const { clientX: x, clientY: y } = event;
    void showMenu(node, ref, keyboard ? null : { left: x, right: x, top: y, bottom: y }, extra);
  };
  node.addEventListener("contextmenu", event => show(event));
  node.addEventListener("keydown", event => {
    if (event.key === "ContextMenu" || (event.shiftKey && event.key === "F10")) show(event, true);
  });
  node.addEventListener("pointerdown", event => {
    stop(); suppressUntil = 0;
    if (!event.isPrimary || event.pointerType !== "touch") return;
    touch = event;
    hold = setTimeout(() => {
      if (!node.isConnected || selected(node)) return;
      show(event);
    }, 500);
  });
  node.addEventListener("pointermove", event => {
    if (touch && Math.hypot(touch.clientX - event.clientX, touch.clientY - event.clientY) > 10) stop();
  });
  for (const name of ["pointerup", "pointercancel", "pointerleave"]) node.addEventListener(name, stop);
  node.addEventListener("click", event => {
    if (Date.now() < suppressUntil) { event.preventDefault(); event.stopImmediatePropagation(); }
  }, true);
}

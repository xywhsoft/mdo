import { t, uiMessage } from "../../i18n.js";
import { createApplicationClient } from "../../api/application.js";
import { targetState } from "../../api/target.js";
import { copyText } from "../../utils/clipboard.js";
import { toast, errorMessage } from "../../utils/dom.js";
import { popupMenu } from "./controls.js";
import { createNativeBrowserBridge } from "./native-browser.js";
import { replySuffix, rankReferences } from "../chat/reply-files.js";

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

function chosen(ref, path) {
  return { ...ref, space: "workspace", path, hints: undefined };
}

const resolvedPaths = new WeakMap();
// Full-access sessions report a missing path in inspect. Confined sessions
// return 404 instead. Both can use the same workspace-only fallback.
export async function resolveReference(ref, signal = ref.signal) {
  const suffix = ref.hints && ref.space === "conversation" && !ref.deleted && replySuffix(ref.path);
  let info, missing;
  try { info = await inspect(ref, signal); }
  catch (error) {
    if (!suffix || error.code !== "file_reference_unavailable") throw error;
    missing = error;
  }
  if (!suffix || info?.exists) return { ref, info };
  checkTarget(ref);
  const hints = ref.hints(suffix);
  // Only cache a single contextual match. Recheck the exact path above
  // and the inferred target below. A directory search can gain a second
  // match at any time, so never cache its uniqueness or a missing file.
  const cached = resolvedPaths.get(ref);
  if (cached && hints.paths.length === 1 && cached.hint === hints.paths[0]) {
    const target = chosen(ref, cached.path);
    try {
      const current = await inspect(target, signal);
      if (current.exists) return { ref: target, info: current };
    } catch (error) {
      if (error.code !== "file_reference_unavailable") throw error;
    }
    resolvedPaths.delete(ref);
    checkTarget(ref);
  }
  const lookup = candidates => ref.sdk.call("files.action", {
    path: suffix, space: "conversation", action: "resolve", candidates,
  }, { signal });
  let result;
  try { result = await lookup(hints.paths); }
  catch (error) {
    // Older remote hosts only support exact references.
    if (error.code !== "sdk_arguments_invalid") throw error;
    if (missing) throw missing;
    return { ref, info };
  }
  checkTarget(ref);
  let ranked = rankReferences(result, hints);
  if (ranked.choices[0]?.auxiliary && result.items.some(item => item.index != null)) {
    const scan = await lookup([]);
    checkTarget(ref);
    ranked = rankReferences({ ...scan, items: [...result.items, ...scan.items] }, hints);
  }
  if (!ranked.choices.length) {
    if (ranked.incomplete) throw new Error(t("fileMenu.searchLimited"));
    if (missing) throw missing;
    return { ref, info };
  }
  if (!ranked.automatic) return { ref, ...ranked, platform: result.platform };
  const target = chosen(ref, ranked.choices[0].path);
  const current = await inspect(target, signal);
  if (current.exists && hints.paths.length === 1 && ranked.choices[0].source !== "workspace")
    resolvedPaths.set(ref, { hint: hints.paths[0], path: target.path });
  return { ref: target, info: current };
}

export function openReplyReference(node, ref, open) {
  return showMenu(node, ref, null, () => [], { open });
}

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

export function fileMenuItems(ref, info, choices) {
  const desktop = ref?.target?.mode !== "view" && !(info?.platform === "android" && ref?.target);
  const missing = ref?.deleted || (info && !info.exists);
  const item = (action, icon, label, hint, disabled) => ({ label, icon, hint: choices ? "›" : hint,
    children: choices?.(action), disabled, divider: action === "copy",
    execute: () => fileAction(ref, action, info) });
  return [
    item("open", "file", uiMessage("fileMenu.open"), missing ? uiMessage("fileMenu.missing") : uiMessage("fileMenu.defaultApp"), !desktop || missing),
    item("edit", "compose", uiMessage("fileMenu.edit"), uiMessage("fileMenu.defaultEditor"), !desktop || missing),
    item("reveal", "folder-open", uiMessage("fileMenu.reveal"), null, !desktop),
    item("copy", "copy", uiMessage("ui.filesView.copyPath")),
  ];
}

let dismiss;
const sources = {
  reply: uiMessage("fileMenu.source.reply"), current: uiMessage("fileMenu.source.current"),
  modified: uiMessage("fileMenu.source.modified"), recent: uiMessage("fileMenu.source.recent"),
  workspace: uiMessage("fileMenu.source.workspace"),
};
async function showMenu(node, ref, point, extra, click) {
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
    const result = await resolveReference(ref, pending.signal);
    if (signal.aborted || !node.isConnected) { cancel(); return; }
    const run = async (target, action, info) => {
      checkTarget(target);
      if (click?.open) return click.open(target.path);
      return fileAction(target, action, info);
    };
    if (click && !result.choices) {
      cancel();
      return await run(result.ref, "open", result.info).catch(failure);
    }
    const choices = result.choices && (action => result.choices.map(({ path, source }) => ({
      label: path, hint: sources[source], candidate: true,
      execute: () => run(chosen(ref, path), action),
    })));
    const info = choices ? { exists: true, platform: result.platform } : result.info;
    const heading = choices && t(result.incomplete ? "fileMenu.partial" : "fileMenu.choose");
    popup = popupMenu(node, click ? choices("open") : [...fileMenuItems(result.ref, info, choices), ...extra()], {
      manual: true, point, heading: [ref.target?.name, heading].filter(Boolean).join(" · "), onClose: cancel, onError: failure,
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

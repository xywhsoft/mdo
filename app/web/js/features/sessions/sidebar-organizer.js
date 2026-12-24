import { setUiText as writeUiText, uiMessage } from "../../i18n.js";

import { element, toast, errorMessage, isImeKey } from "../../utils/dom.js";

import { currentPageWriteToken } from "../../api/client.js";
import { targetState } from "../../api/target.js";
import { moveSidebarProject, emptySidebarLayout } from "./sidebar-layout.js";
import { openLayer } from "../../components/layers.js";

const epoch = () => JSON.stringify([targetState().selected, targetState().runtimeChanged, currentPageWriteToken()]);
export function createSidebarOrganizer({ container, store, render }) {
  let drag = null, dialog = null;
  async function save(change) {
    try { return await store.update(change); }
    catch (error) { if (error?.name !== "AbortError") toast(errorMessage(error), "error"); return false; }
  }
  function close() { const previous = dialog; dialog = null; previous?.dispose(); }
  function reset() {
    const opener = document.activeElement;
    close(); if (!store.writable()) return;
    const origin = epoch(), revision = store.get().revision;
    const focusKey = opener?.dataset.sidebarFocus;
    let busy = false;
    let source;
    source = openLayer({ title: uiMessage("sidebar.reset"), icon: "folder", width: "28rem", height: "auto", owner: container, opener,
      beforeClose: () => !busy,
      onClosed({ reason }) {
        if (dialog === source) dialog = null;
        if (reason === "dispose") return;
        const target = opener?.isConnected ? opener : [...container.querySelectorAll("[data-sidebar-focus]")]
          .find(node => node.dataset.sidebarFocus === focusKey) || container.querySelector('[data-sidebar-focus="list-options"]');
        target?.focus({ preventScroll: true });
      } });
    dialog = source; source.element.classList.add("sidebar-organizer-dialog");
    const formId = `${source.element.id}-form`;
    const cancel = element("button", { className: "secondary-button", text: uiMessage("sidebar.cancel"), attrs: { type: "button" } });
    const submit = element("button", { className: "primary-button", text: uiMessage("sidebar.confirmReset"), attrs: { type: "submit", form: formId } });
    const error = element("p", { className: "dialog-error", attrs: { role: "alert" } }); error.hidden = true;
    const hint = element("p", { className: "sidebar-organizer-description", text: uiMessage("sidebar.resetHint"), attrs: { id: `${formId}-description` } });
    source.element.setAttribute("aria-describedby", hint.id);
    const card = element("form", { className: "sidebar-organizer-form", attrs: { id: formId } },
      [error]);
    source.body.append(hint, card); source.footer.append(cancel, submit);
    const options = { signal: source.signal };
    cancel.addEventListener("click", () => { void source.close("cancel"); }, options);
    card.addEventListener("submit", async event => {
      event.preventDefault(); if (busy || dialog !== source || source.signal.aborted) return;
      if (origin !== epoch() || revision !== store.get().revision || !store.writable()) { writeUiText(error, uiMessage("sidebar.changed")); error.hidden = false; return; }
      busy = true; error.hidden = true; submit.disabled = cancel.disabled = source.closeButton.disabled = true;
      try {
        const saved = await store.update(value => ({ ...emptySidebarLayout(), revision: value.revision }));
        if (dialog !== source || source.signal.aborted) return;
        busy = false;
        if (saved) await source.close("saved");
        else { writeUiText(error, uiMessage("sidebar.changed")); error.hidden = false; }
      }
      catch (failure) { if (dialog === source && !source.signal.aborted) { writeUiText(error, errorMessage(failure)); error.hidden = false; } }
      finally { busy = false; if (!source.signal.aborted) submit.disabled = cancel.disabled = source.closeButton.disabled = false; }
    }, options);
    cancel.focus({ preventScroll: true });
  }
  function clearDrop() { container.querySelectorAll(".sidebar-drop-before,.sidebar-drop-after")
    .forEach(node => node.classList.remove("sidebar-drop-before", "sidebar-drop-after")); }
  function end(commit = false) {
    if (!drag) return;
    const saved = drag; drag = null; clearDrop(); saved.row.classList.remove("sidebar-dragging");
    try { saved.handle.releasePointerCapture(saved.pointer); } catch { /* Pointer already released. */ }
    if (commit && saved.moved && saved.target && saved.origin === epoch() && saved.revision === store.get().revision) {
      void save(value => moveSidebarProject(value, saved.key, saved.target.before, saved.order));
    }
    render();
  }
  const rows = () => [...container.querySelectorAll(".session-project[data-sidebar-key]")];
  function pointerDown(event) {
    const handle = event.target.closest?.("[data-sidebar-drag]");
    if (!handle || handle.disabled || !store.writable() || event.button > 0) return;
    const row = handle.closest("[data-sidebar-key]");
    drag = { row, handle, key: row.dataset.sidebarKey, origin: epoch(), revision: store.get().revision, pointer: event.pointerId,
      start: event.clientY, moved: false, order: rows().map(node => node.dataset.sidebarKey) };
    try { handle.setPointerCapture(event.pointerId); } catch { /* Synthetic pointer. */ }
    event.preventDefault();
  }
  function pointerMove(event) {
    if (!drag || event.pointerId !== drag.pointer) return;
    if (!drag.moved && Math.abs(event.clientY - drag.start) < 6) return;
    drag.moved = true; drag.row.classList.add("sidebar-dragging"); clearDrop(); drag.target = null;
    const hit = document.elementFromPoint(event.clientX, event.clientY);
    const row = hit?.closest(".session-project[data-sidebar-key]");
    if (!row || row === drag.row || !container.contains(row)) return;
    const box = row.querySelector(".session-project-heading").getBoundingClientRect();
    const after = event.clientY > box.top + box.height / 2;
    const siblings = rows().filter(node => node !== drag.row);
    const index = siblings.indexOf(row) + (after ? 1 : 0);
    drag.target = { before: siblings[index]?.dataset.sidebarKey || "" };
    row.classList.add(after ? "sidebar-drop-after" : "sidebar-drop-before");
    const boxList = container.getBoundingClientRect();
    if (event.clientY < boxList.top + 30) container.scrollTop -= 14;
    else if (event.clientY > boxList.bottom - 30) container.scrollTop += 14;
    event.preventDefault();
  }
  function keyboard(event) {
    if (isImeKey(event) || event.ctrlKey || event.metaKey || event.altKey) return;
    if (event.key === "Escape" && drag) { event.preventDefault(); event.stopPropagation(); end(); return; }
    const handle = event.target.closest?.("[data-sidebar-drag]");
    if (!handle || handle.disabled || !["ArrowUp", "ArrowDown"].includes(event.key)) return;
    event.preventDefault(); event.stopPropagation();
    const row = handle.closest("[data-sidebar-key]"), key = row.dataset.sidebarKey;
    const peers = rows();
    const at = peers.indexOf(row), next = at + (event.key === "ArrowUp" ? -1 : 1);
    if (next < 0 || next >= peers.length) return;
    const before = event.key === "ArrowUp" ? peers[next].dataset.sidebarKey : peers[next + 1]?.dataset.sidebarKey || "";
    void save(value => moveSidebarProject(value, key, before, peers.map(item => item.dataset.sidebarKey)));
  }
  const pointerUp = event => { if (event.pointerId === drag?.pointer) end(true); };
  const cancel = () => end();
  container.addEventListener("pointerdown", pointerDown); container.addEventListener("pointermove", pointerMove);
  container.addEventListener("pointerup", pointerUp); container.addEventListener("pointercancel", cancel);
  container.addEventListener("lostpointercapture", cancel); container.addEventListener("keydown", keyboard);
  return { save, reset, close, dragging: () => Boolean(drag), cancel,
    destroy() { close(); end(); container.removeEventListener("pointerdown", pointerDown); container.removeEventListener("pointermove", pointerMove);
      container.removeEventListener("pointerup", pointerUp); container.removeEventListener("pointercancel", cancel);
      container.removeEventListener("lostpointercapture", cancel); container.removeEventListener("keydown", keyboard); } };
}

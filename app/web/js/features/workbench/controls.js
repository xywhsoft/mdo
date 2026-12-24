import { setUiText as writeUiText, setUiAttribute as writeUiAttribute, uiMessage } from "../../i18n.js";

import { mountIcons, menuIcon } from "../../components/icons.js";
import { positionAnchoredMenu } from "../../utils/anchored-menu.js";

export function element(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) writeUiText(node, text);
  return node;
}
export function icon(name) {
  const node = element("span", "wb-icon"); node.dataset.icon = name;
  const wrapper = document.createElement("span"); wrapper.append(node); mountIcons(wrapper); return node;
}
export function iconButton(name, label, execute, onError = console.error) {
  const node = element("button", "wb-icon-button"); node.type = "button";
  writeUiAttribute(node, "title", label); writeUiAttribute(node, "aria-label", label); node.append(icon(name));
  node.onclick = () => Promise.resolve().then(execute).catch(onError); return node;
}
/** One menu implementation for native-content overlays, keyboard and touch. */
export function popupMenu(trigger, items, { signal, onError = console.error, manual = false, point, heading, onClose } = {}) {
  let menu = null, opener = null, parentItem = null;
  trigger.setAttribute("aria-haspopup", "menu"); trigger.setAttribute("aria-expanded", "false");
  const close = (restore = false) => {
    if (!menu) return;
    menu.remove(); menu = null; parentItem = null; trigger.setAttribute("aria-expanded", "false");
    document.removeEventListener("pointerdown", outside, true); document.removeEventListener("keydown", keydown, true);
    window.removeEventListener("resize", reposition); window.removeEventListener("scroll", onScroll, true);
    window.visualViewport?.removeEventListener("resize", reposition); window.visualViewport?.removeEventListener("scroll", reposition);
    if (restore && opener?.isConnected) opener.focus({ preventScroll: true });
    onClose?.();
  };
  const outside = event => { if (!menu?.contains(event.target) && !trigger.contains(event.target)) close(); };
  const reposition = () => {
    if (!menu) return;
    if (point) positionAnchoredMenu(menu, { getBoundingClientRect: () => point }, { align: "start" });
    else positionAnchoredMenu(menu, trigger);
  };
  const onScroll = event => { if (!menu?.contains(event.target)) point ? close() : reposition(); };
  const keydown = event => {
    if (event.key === "ArrowLeft" && parentItem) {
      event.preventDefault(); event.stopPropagation(); paint(null, parentItem); return;
    }
    if (event.key === "ArrowRight" && menu.contains(document.activeElement) &&
        document.activeElement.hasAttribute("aria-haspopup")) {
      event.preventDefault(); document.activeElement.click(); return;
    }
    if (event.key === "Escape") { event.preventDefault(); event.stopPropagation(); close(true); return; }
    if (event.key === "Tab") { close(); return; }
    if (!["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) return;
    event.preventDefault(); const choices = [...menu.querySelectorAll("button:not(:disabled)")];
    if (!choices.length) return;
    const at = choices.indexOf(document.activeElement);
    choices[event.key === "Home" ? 0 : event.key === "End" ? choices.length - 1 : (at + (event.key === "ArrowUp" ? -1 : 1) + choices.length) % choices.length].focus();
  };
  const paint = (parent, focus) => {
    parentItem = parent;
    const rows = parent ? parent.children : typeof items === "function" ? items() : items;
    menu.replaceChildren();
    menu.classList.toggle("wb-file-candidates", Boolean(rows[0]?.candidate));
    if (heading) menu.append(element("div", "wb-menu-heading", heading));
    if (parent) {
      const back = element("button", "wb-menu-item", parent.label);
      back.type = "button"; back.setAttribute("role", "menuitem"); back.prepend(menuIcon("arrow-left"));
      back.onclick = () => paint(null, parent); menu.append(back);
    }
    let selected;
    for (const item of rows) {
      if (item.divider) menu.append(element("hr", "wb-menu-divider"));
      const node = element("button", "wb-menu-item", item.label); node.type = "button"; node.disabled = Boolean(item.disabled);
      writeUiAttribute(node, "aria-label", item.label);
      node.setAttribute("role", item.checked === undefined ? "menuitem" : "menuitemcheckbox");
      if (item.checked !== undefined) node.setAttribute("aria-checked", String(item.checked));
      node.prepend(menuIcon(item.icon || (item.candidate ? "file" : "more")));
      if (item.hint) node.append(element("span", "wb-menu-hint", item.hint));
      if (item.candidate) { node.classList.add("wb-file-candidate"); node.title = item.label; }
      if (item.children) {
        node.setAttribute("aria-haspopup", "menu");
        node.onclick = () => paint(item);
      } else node.onclick = () => { close(true); Promise.resolve().then(item.execute).catch(onError); };
      if (focus === item) selected = node;
      menu.append(node);
    }
    menu.scrollTop = 0; reposition();
    (selected || menu.querySelector(".wb-file-candidate") ||
      menu.querySelector("button:not(:disabled)"))?.focus({ preventScroll: true });
  };
  const open = () => {
    if (menu) { close(true); return; }
    if (signal?.aborted) return;
    opener = trigger; menu = element("div", "wb-menu"); menu.setAttribute("role", "menu");
    if (manual) menu.classList.add("wb-file-menu");
    writeUiAttribute(menu, "aria-label", trigger.getAttribute("aria-label") || uiMessage("extensionBrowser.more", {}, "更多操作"));
    document.body.append(menu); trigger.setAttribute("aria-expanded", "true"); paint();
    document.addEventListener("pointerdown", outside, true); document.addEventListener("keydown", keydown, true);
    window.addEventListener("resize", reposition); window.addEventListener("scroll", onScroll, true);
    window.visualViewport?.addEventListener("resize", reposition); window.visualViewport?.addEventListener("scroll", reposition);
  };
  if (!manual) trigger.addEventListener("click", open);
  const dispose = () => { close(); trigger.removeEventListener("click", open); signal?.removeEventListener("abort", dispose); };
  signal?.addEventListener("abort", dispose, { once: true }); return { open, close, dispose };
}

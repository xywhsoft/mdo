import { element, isImeKey, revealListOption } from "../../utils/dom.js";
import { trackAnchoredMenu } from "../../utils/anchored-menu.js";
import { menuIcon } from "../../components/icons.js";

export function divider() {
  return element("div", { className: "session-menu-divider", attrs: { role: "separator" } });
}

// Keep the child inside the parent for outside-click and focus handling. Fixed
// positioning lets it extend past the scrolling menu without changing its size.
const expanded = new WeakMap();

export function closeSubmenu(menu, restoreFocus = false) {
  const active = expanded.get(menu);
  if (!active) return false;
  expanded.delete(menu);
  active.stop();
  active.panel.remove();
  active.button.setAttribute("aria-expanded", "false");
  active.button.removeAttribute("aria-controls");
  if (restoreFocus) active.button.focus({ preventScroll: true });
  return true;
}

export function submenu(label, icon, children) {
  const button = element("button", { attrs: { type: "button", role: "menuitem",
    "aria-haspopup": "menu", "aria-expanded": "false" } },
    [menuIcon(icon), element("span", { text: label }), menuIcon("chevron-right")]);
  let timer;
  function cancel() { clearTimeout(timer); }
  function leave(event) {
    if (event.pointerType === "touch") return;
    const menu = button.parentElement;
    const active = expanded.get(menu);
    if (active?.button !== button) return;
    // Allow diagonal movement and the short gap between the two surfaces.
    cancel();
    timer = setTimeout(() => {
      if (expanded.get(menu) === active && !active.panel.contains(document.activeElement)) closeSubmenu(menu);
    }, 230);
  }
  function open(focus) {
    cancel();
    const menu = button.parentElement;
    if (!menu?.isConnected) return;
    const active = expanded.get(menu);
    let panel = active?.panel;
    if (active?.button !== button) {
      closeSubmenu(menu);
      panel = element("div", { className: "session-menu session-submenu",
        attrs: { id: `${menu.id}-submenu`, role: "menu", "aria-label": label } }, children());
      panel.addEventListener("pointerenter", cancel);
      panel.addEventListener("pointerleave", leave);
      menu.append(panel);
      button.setAttribute("aria-expanded", "true");
      button.setAttribute("aria-controls", panel.id);
      const stop = trackAnchoredMenu(panel, button, { side: "submenu", gap: 2 });
      const checkAnchor = () => {
        const row = button.getBoundingClientRect(), bounds = menu.getBoundingClientRect();
        if (row.bottom <= bounds.top || row.top >= bounds.bottom) closeSubmenu(menu);
      };
      menu.addEventListener("scroll", checkAnchor);
      expanded.set(menu, { button, panel, stop() {
        cancel();
        menu.removeEventListener("scroll", checkAnchor);
        stop();
      } });
    }
    if (focus) panel.querySelector("button:enabled")?.focus({ preventScroll: true });
  }
  button.addEventListener("pointerenter", event => {
    if (event.pointerType !== "touch" && !event.buttons) open(false);
  });
  button.addEventListener("pointerleave", leave);
  button.addEventListener("click", event => {
    event.stopPropagation();
    open(event.detail === 0);
  });
  return button;
}

// Handle only the nested level. The owner retains its root keyboard and focus policy.
export function handleSubmenuKey(menu, event) {
  if (isImeKey(event)) return false;
  const current = document.activeElement;
  const active = expanded.get(menu);
  if (event.key === "ArrowRight" && current?.parentElement === menu &&
      current.getAttribute("aria-haspopup") === "menu") {
    current.click();
  } else if (active && (event.key === "ArrowLeft" || event.key === "Escape")) {
    closeSubmenu(menu, true);
  } else if (active && ["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) {
    if (!active.panel.contains(current)) {
      closeSubmenu(menu);
      return false;
    }
    const items = [...active.panel.querySelectorAll("button:enabled")];
    const i = items.indexOf(current);
    const next = event.key === "Home" ? 0 : event.key === "End" ? items.length - 1 :
      (i + (event.key === "ArrowDown" ? 1 : -1) + items.length) % items.length;
    items[next]?.focus({ preventScroll: true });
    revealListOption(active.panel, items[next]);
  } else return false;
  event.preventDefault();
  event.stopImmediatePropagation();
  return true;
}

export function installSidebarGestures(container, open) {
  let longPress, swallow;
  function cancel() { clearTimeout(longPress?.timer); longPress = null; }
  function trigger(event, touch) {
    const target = event.target;
    if (!target.closest || !container.contains(target) || target.closest("input, textarea, [contenteditable=true]")) return;
    if (touch && target.closest("[data-sidebar-drag], .sidebar-rename, [aria-pressed]")) return;
    if (!open(target, event.clientX, event.clientY)) return;
    if (touch) swallow = { x: event.clientX, y: event.clientY, until: Date.now() + 750 };
    event.preventDefault(); event.stopPropagation();
  }
  function context(event) { cancel(); trigger(event, event.pointerType === "touch"); }
  function down(event) {
    cancel(); swallow = null;
    if (event.pointerType !== "touch" || event.isPrimary === false) return;
    longPress = { x: event.clientX, y: event.clientY,
      timer: setTimeout(() => { cancel(); trigger(event, true); }, 520) };
  }
  function move(event) {
    if (longPress && Math.hypot(event.clientX - longPress.x, event.clientY - longPress.y) > 9) cancel();
  }
  function click(event) {
    if (swallow && Date.now() < swallow.until && Math.hypot(event.clientX - swallow.x, event.clientY - swallow.y) < 16) {
      event.preventDefault(); event.stopImmediatePropagation();
    }
    swallow = null;
  }
  const events = { contextmenu: context, pointerdown: down, pointermove: move, pointercancel: cancel, pointerup: cancel, scroll: cancel };
  for (const [name, fn] of Object.entries(events)) container.addEventListener(name, fn);
  document.addEventListener("click", click, true);
  return () => {
    cancel();
    for (const [name, fn] of Object.entries(events)) container.removeEventListener(name, fn);
    document.removeEventListener("click", click, true);
  };
}

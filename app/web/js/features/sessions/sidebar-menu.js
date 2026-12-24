import { t } from "../../i18n.js";
import { element } from "../../utils/dom.js";
import { mountIcons } from "../../components/icons.js";

export function menuIcon(name) {
  return element("span", { className: "icon", attrs: { "data-icon": name, "aria-hidden": "true" } });
}

export function divider() {
  return element("div", { className: "session-menu-divider", attrs: { role: "separator" } });
}

// A nested page uses the same bounded menu and anchor, including on narrow screens.
export function menuPage(label, icon, children) {
  const button = element("button", { attrs: { type: "button", role: "menuitem", "aria-haspopup": "menu" } },
    [menuIcon(icon), element("span", { text: label }), menuIcon("chevron-right")]);
  button.addEventListener("click", event => {
    event.stopPropagation();
    const menu = button.closest('[role="menu"]');
    if (!menu) return;
    const previous = [...menu.children], scroll = menu.scrollTop;
    const back = element("button", { attrs: { type: "button", role: "menuitem", "data-back": "true" } },
      [menuIcon("arrow-left"), element("span", { text: t("side.back") })]);
    back.onclick = () => {
      menu.replaceChildren(...previous);
      menu.dispatchEvent(new Event("reposition"));
      menu.scrollTop = scroll;
      button.focus({ preventScroll: true });
    };
    menu.replaceChildren(back, divider(), ...children());
    mountIcons(menu);
    menu.dispatchEvent(new Event("reposition"));
    menu.scrollTop = 0;
    menu.querySelector('button:not([data-back]):enabled')?.focus({ preventScroll: true });
  });
  return button;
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

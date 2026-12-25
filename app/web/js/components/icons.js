const ICONS = Object.freeze({
  trash: '<path d="M3 6h18M9 6V3h6v3M5 6l1 15h12l1-15M10 10v7m4-7v7"/>',
  filter: '<path d="M3 5h18M6 12h12m-9 7h6"/>',
  plus: '<path d="M12 4v16M4 12h16"/>',
  "chevron-down": '<path d="m7 10 5 5 5-5"/>',
  undo: '<path d="m8 4-4 4 4 4M4 8h10a6 6 0 0 1 0 12h-4"/>',
  "chevron-right": '<path d="m9 6 6 6-6 6"/>',
  shield: '<path d="M12 3 4 6v6c0 5 8 9 8 9s8-4 8-9V6Z"/>',
  "shield-check": '<path d="M12 3 4 6v6c0 5 8 9 8 9s8-4 8-9V6Z"/><path d="m8 12 3 3 5-6"/>',
  "shield-alert": '<path d="M12 3 4 6v6c0 5 8 9 8 9s8-4 8-9V6Z"/><path d="M12 8v5m0 3h.01"/>',
  hand: '<path d="M8 12V6a2 2 0 0 1 4 0v6-8a2 2 0 0 1 4 0v8-6a2 2 0 0 1 4 0v9c0 4-2 6-6 6h-2c-2 0-3-1-4-2l-5-6a2 2 0 0 1 3-2l2 2"/>',
  menu: '<path d="M4 7h16M4 12h16M4 17h16"/>',
  close: '<path d="m6 6 12 12M18 6 6 18"/>',
  compose: '<path d="M12 20h9"/><path d="M16.5 3.5a2.1 2.1 0 0 1 3 3L8 18l-4 1 1-4Z"/>',
  copy: '<rect x="8" y="8" width="12" height="12" rx="2"/><path d="M16 8V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v8a2 2 0 0 0 2 2h2"/>',
  retry: '<path d="M4 12a8 8 0 1 0 2.343-5.657"/><path d="M6.343 3.343v3h3"/><path d="M12 7v5l3 2"/>',
  branch: '<circle cx="6" cy="5" r="2"/><circle cx="18" cy="8" r="2"/><circle cx="18" cy="19" r="2"/><path d="M6 7v9a3 3 0 0 0 3 3h7M16 8h-5a5 5 0 0 0-5 5"/>',
  search: '<circle cx="11" cy="11" r="7"/><path d="m20 20-4-4"/>',
  download: '<path d="M12 3v12m-5-5 5 5 5-5M4 17v3h16v-3"/>',
  more: '<circle cx="5" cy="12" r="1"/><circle cx="12" cy="12" r="1"/><circle cx="19" cy="12" r="1"/>',
  clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>',
  help: '<circle cx="12" cy="12" r="9"/><path d="M9.5 9a2.5 2.5 0 1 1 4.2 1.8c-1.1.8-1.7 1.3-1.7 2.7M12 17h.01"/>',
  info: '<circle cx="12" cy="12" r="9"/><path d="M12 11v6M12 7h.01"/>',
  theme: '<path d="M20.5 13A8.5 8.5 0 0 1 11 3.5 8.5 8.5 0 1 0 20.5 13Z"/>',
  sun: '<circle cx="12" cy="12" r="4"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M4.9 4.9l1.4 1.4m11.4 11.4 1.4 1.4M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4"/>',
  settings: '<path d="M10.28 5.11L10.37 2.54L13.63 2.54L13.72 5.11A7.1 7.1 0 0 1 17.11 7.07L19.38 5.85L21.01 8.69L18.82 10.04A7.1 7.1 0 0 1 18.82 13.96L21.01 15.31L19.38 18.15L17.11 16.93A7.1 7.1 0 0 1 13.72 18.89L13.63 21.46L10.37 21.46L10.28 18.89A7.1 7.1 0 0 1 6.89 16.93L4.62 18.15L2.99 15.31L5.18 13.96A7.1 7.1 0 0 1 5.18 10.04L2.99 8.69L4.62 5.85L6.89 7.07A7.1 7.1 0 0 1 10.28 5.11Z"/><circle cx="12" cy="12" r="3.5"/>',
  code: '<path d="m8 9-4 3 4 3M16 9l4 3-4 3M14 5l-4 14"/>',
  review: '<path d="M4 5h16v12H8l-4 3Z"/><path d="M8 9h8M8 13h5"/>',
  branch: '<path d="M6 7v10m0-4c0-4 12 1 12-6"/><circle cx="6" cy="5" r="2"/><circle cx="6" cy="19" r="2"/><circle cx="18" cy="5" r="2"/>',
  activity: '<path d="M3 12h4l3-7 4 14 3-7h4"/>',
  flag: '<path d="M5 21V4m0 1c5-5 9 5 14 0v9c-5 5-9-5-14 0"/>',
  spark: '<path d="m12 3 1.5 4.5L18 9l-4.5 1.5L12 15l-1.5-4.5L6 9l4.5-1.5ZM5 15l.7 2.3L8 18l-2.3.7L5 21l-.7-2.3L2 18l2.3-.7Z"/>',
  folder: '<path d="M3 6h7l2 2h9v10a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2Z"/>',
  "folder-open": '<path d="M3 10V6h7l2 2h9v3M3 10h18l-3 9H5Z"/>',
  pin: '<path d="m8 3 8 0-1 6 3 3v2H6v-2l3-3Zm4 11v7"/>',
  brain: '<path d="M9.5 4A3.5 3.5 0 0 0 6 7.5v.3A3 3 0 0 0 4.5 13 3.5 3.5 0 0 0 8 18.5c.5 1 1.4 1.5 2.5 1.5V4Zm5 0A3.5 3.5 0 0 1 18 7.5v.3a3 3 0 0 1 1.5 5.2 3.5 3.5 0 0 1-3.5 5.5c-.5 1-1.4 1.5-2.5 1.5V4Z"/><path d="M7 9h3.5M14 13h4M8 16h2.5M13.5 8H17"/>',
  "arrow-up": '<path d="m12 19V5M6 11l6-6 6 6"/>',
  play: '<path d="M7 3.5 21 12 7 20.5Z" fill="currentColor" stroke="none"/>',
  "arrow-left": '<path d="m19 12H5M11 18l-6-6 6-6"/>',
  "arrow-right": '<path d="M5 12h14M13 6l6 6-6 6"/>',
  "arrow-up-right": '<path d="M7 17 17 7M7 7h10v10"/>',
  globe: '<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c5 5 5 13 0 18-5-5-5-13 0-18Z"/>',
  refresh: '<path d="M20 7v5h-5M4 17v-5h5"/><path d="M6.1 7a7 7 0 0 1 11.7-1L20 9M4 15l2.2 3A7 7 0 0 0 18 17"/>',
  stop: '<rect x="6" y="6" width="12" height="12" rx="1"/>',
  monitor: '<rect x="3" y="4" width="18" height="13" rx="2"/><path d="M8 21h8M12 17v4"/>',
  expand: '<path d="M8 3H3v5M16 3h5v5M3 16v5h5M21 16v5h-5"/>',
  split: '<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M12 4v16"/>',
  "panel-right": '<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M15 4v16"/>',
  file: '<path d="M14 3H6v18h12V7Zm0 0v5h4"/>',
  check: '<path d="m5 13 4 4L19 7"/>',
  multi: '<rect x="7" y="3" width="14" height="14" rx="2"/><path d="m10.5 10 2.5 2.5 4.5-5M3 7v12a2 2 0 0 0 2 2h12"/>',
  unpin: '<path d="m3 3 18 18M9 4h9m-2 0v5l3 4v1M8 8v1l-3 5v1h10m-3 0v6"/>',
  rename: '<path d="M9 4h2l1 1 1-1h2M9 20h2l1-1 1 1h2M12 5v14M8 8H4a2 2 0 0 0-2 2v4a2 2 0 0 0 2 2h4m8 0h4a2 2 0 0 0 2-2v-4a2 2 0 0 0-2-2h-4"/>',
  sort: '<path d="M3 6h12M3 11h9M3 16h6m9-10v14m-4-4 4 4 4-4"/>',
  upload: '<path d="M12 15V3m-5 5 5-5 5 5M4 15v4a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-4"/>',
  "file-text": '<path d="M14 3H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V9l-6-6Zm0 0v6h6M8 13h8m-8 4h5"/>',
  erase: '<path d="m3 14 10-10a2 2 0 0 1 3 0l5 5a2 2 0 0 1 0 3l-8 8H7l-4-4a1.5 1.5 0 0 1 0-2Zm5-5 9 9m-5 2h9"/>',
  image: '<rect x="3" y="3" width="18" height="18" rx="3"/><circle cx="8.5" cy="8.5" r="1.5"/><path d="m4 18 5-5 3 3 4-5 5 5"/>',
  link: '<path d="m10 13 4-4m-6 1-3 3a4.24 4.24 0 0 0 6 6l3-3m2-2 3-3a4.24 4.24 0 0 0-6-6l-3 3"/>',
  "file-plus": '<path d="M14 3H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V9l-6-6Zm0 0v6h6M9 14h6m-3-3v6"/>',
  "folder-plus": '<path d="M3 18V6a2 2 0 0 1 2-2h5l2 3h7a2 2 0 0 1 2 2v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2Zm6-5h6m-3-3v6"/>',
  eye: '<path d="M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12Z"/><circle cx="12" cy="12" r="3"/>',
  clipboard: '<rect x="8" y="2" width="8" height="5" rx="2"/><path d="M8 5H6a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7a2 2 0 0 0-2-2h-2"/>',
  quote: '<path d="M4 6h6v7l-4 5H3l3-6H4V6Zm11 0h6v7l-4 5h-3l3-6h-2V6Z"/>',
  "font-up": '<path d="m2 19 6-15 6 15M4 14h8m3-6h7m-3.5-3.5v7"/>',
  "font-down": '<path d="m2 19 6-15 6 15M4 14h8m3-6h7"/>',
  "go-to": '<path d="M4 5h16M4 19h16M3 12h8m-4-4 4 4-4 4m8-4h5"/>',
  phone: '<rect x="6" y="2" width="12" height="20" rx="2"/><path d="M11 18h2"/>',
  share: '<circle cx="6" cy="12" r="3"/><circle cx="18" cy="5" r="3"/><circle cx="18" cy="19" r="3"/><path d="m9 10 6-4M9 14l6 4"/>',
  storage: '<ellipse cx="12" cy="5" rx="8" ry="3"/><path d="M4 5v14c0 4 16 4 16 0V5M4 12c0 4 16 4 16 0"/>',
  chip: '<rect x="5" y="5" width="14" height="14" rx="2"/><path d="M9 2v3m6-3v3m-6 14v3m6-3v3M2 9h3m-3 6h3m14-6h3m-3 6h3M9 9h6v6H9z"/>',
  terminal: '<rect x="3" y="4" width="18" height="16" rx="2"/><path d="m7 8 4 4-4 4M13 16h4"/>',
});

function renderIcon(target, name) {
  if (!Object.prototype.hasOwnProperty.call(ICONS, name)) return;
  target.innerHTML = `<svg viewBox="0 0 24 24" fill="none" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${ICONS[name]}</svg>`;
}

// Popup menus can be mounted outside the view that creates them.
export function menuIcon(name) {
  const node = document.createElement("span");
  node.className = "icon menu-icon";
  node.setAttribute("aria-hidden", "true");
  node.setAttribute("data-icon", name);
  renderIcon(node, name);
  return node;
}

export function mountIcons(root = document) {
  for (const target of root.querySelectorAll("[data-icon]")) renderIcon(target, target.dataset.icon);
}

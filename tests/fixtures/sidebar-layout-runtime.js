(() => {
  const errors = [], toasts = [];
  const originalError = console.error;
  console.error = (...args) => {
    if (args[0] === "Workspace startup failed at stage") errors.push(String(args.at(-1)?.stack || args.at(-1)));
    originalError(...args);
  };
  window.addEventListener("error", event => errors.push(event.message));
  window.addEventListener("unhandledrejection", event => errors.push(String(event.reason?.stack || event.reason)));
  const pause = ms => new Promise(resolve => setTimeout(resolve, ms));
  async function wait(test, label, timeout = 7000) {
    const end = Date.now() + timeout;
    while (Date.now() < end) { const value = await test(); if (value) return value; await pause(30); }
    throw new Error(`Timed out: ${label}; ${JSON.stringify(errors)}; ${JSON.stringify(toasts)}`);
  }
  const check = (value, label) => { if (!value) throw new Error(label); };
  void (async () => {
    await wait(() => document.body, "body"); const output = document.createElement("pre"); output.id = "result"; output.hidden = true; document.body.append(output);
    new MutationObserver(records => { for (const record of records) for (const node of record.addedNodes)
      if (node.nodeType === 1 && node.matches(".toast")) toasts.push(node.textContent); }).observe(document.body, { childList: true, subtree: true });
    const reports = {};
    try {
      await wait(() => globalThis.mdo && document.querySelector(".sidebar-drag-handle:not(:disabled)"), "ready");
      const { t } = await import("/js/i18n.js");
      const query = new URLSearchParams(location.search), one = query.get("one"), two = query.get("two"), free = query.get("free");
      const api = async path => (await (await fetch("/api/v1" + path)).json()).data;
      const layout = () => api("/sidebar-layout");
      const row = key => [...document.querySelectorAll("[data-sidebar-key]")].find(node => node.dataset.sidebarKey === key);
      const handle = key => [...document.querySelectorAll("[data-sidebar-drag]")].find(node => node.dataset.sidebarDrag === key);
      const focus = key => [...document.querySelectorAll("[data-sidebar-focus]")].find(node => node.dataset.sidebarFocus === key);
      if (innerWidth < 760) document.querySelector("#open-sidebar").click();
      const menuItem = async label => (await wait(() => [...document.querySelectorAll("#sidebar-session-menu button")].find(node => node.textContent.trim() === label), label));
      const options = async action => { focus("list-options").click(); (await menuItem(t(action))).click(); };
      const submitDialog = () => document.querySelector(".sidebar-organizer-dialog form").requestSubmit();
      const projectOrder = () => [...document.querySelectorAll(".session-project")].map(node => node.dataset.projectId).join();
      const idle = () => !focus("view:workspace")?.disabled;
      await wait(() => row(`s:alpha/${two}`) && row(`s:default/${free}`) && idle(), "legacy layout rendered");
      check(projectOrder() === "beta,alpha", "legacy project order restored");
      check(row("p:alpha").contains(row(`s:alpha/${one}`)) && row("p:alpha").contains(row(`s:alpha/${two}`)), "alpha owns both sessions");
      check(document.querySelector(".sidebar-tasks").contains(row(`s:default/${free}`)), "default task restored");
      check(!document.querySelector("[data-sidebar-group],.session-item-row .sidebar-drag-handle"), "no group targets or session dragging");
      reports.legacyLayout = true;
      const add = focus("add-project");
      const toolbar = document.querySelector(".sidebar-organize-toolbar");
      check(toolbar.children.length === 2 && toolbar.firstElementChild === focus("view:workspace") &&
        toolbar.lastElementChild === focus("view:timeline"), "only two view buttons");
      check(add && add.parentNode.matches(".project-list-heading") && add.title === t("nav.addProject"), "plus next to Projects");
      check(document.querySelectorAll('#session-list [data-icon="plus"]').length === 1, "only one plus in the sidebar list");
      check(focus("new:project:alpha").querySelector('[data-icon="compose"]') && focus("new:tasks").querySelector('[data-icon="compose"]'), "task icons distinct");
      add.click();
      await wait(() => document.querySelector("#project-dialog").open, "project dialog");
      document.querySelector("#cancel-project").click();
      await wait(() => !document.querySelector("#project-dialog").open, "project dialog closed");
      reports.addProjectEntry = true;
      function drag(source, target, after = false) {
        const start = handle(source), destination = row(target); start.scrollIntoView({ block: "nearest" }); destination.scrollIntoView({ block: "nearest" });
        const sb = start.getBoundingClientRect(), tb = destination.querySelector(":scope > .session-group-heading")?.getBoundingClientRect() || destination.getBoundingClientRect();
        const list = document.querySelector("#session-list");
        start.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true, pointerId: 71, button: 0, clientX: sb.left + 5, clientY: sb.top + sb.height / 2 }));
        list.dispatchEvent(new PointerEvent("pointermove", { bubbles: true, cancelable: true, pointerId: 71,
          clientX: tb.left + 40, clientY: tb.top + (after ? tb.height - 2 : 2) }));
        list.dispatchEvent(new PointerEvent("pointerup", { bubbles: true, pointerId: 71 }));
      }
      await wait(() => {
        const target = row("p:beta").querySelector(".session-project-heading").getBoundingClientRect();
        return target.left >= 0 && row("p:beta").contains(document.elementFromPoint(target.left + 40, target.top + 2));
      }, "drawer open and drop target reachable");
      drag("p:alpha", "p:beta");
      await wait(() => idle() && projectOrder() === "alpha,beta", "project drag saved");
      check((await layout()).placements.map(p => p.key).join() === "p:alpha,p:beta", "project-only order");
      reports.dragging = true;
      handle("p:beta").dispatchEvent(new KeyboardEvent("keydown", { key: "ArrowUp", bubbles: true, cancelable: true }));
      await wait(() => idle() && projectOrder() === "beta,alpha", "keyboard project order"); reports.keyboardOrder = true;
      focus("project:alpha").click();
      await wait(() => idle() && focus("project:alpha").getAttribute("aria-expanded") === "false", "project collapse saved");
      focus("project:alpha").click();
      await wait(() => idle() && focus("project:alpha").getAttribute("aria-expanded") === "true", "project expanded"); reports.collapse = true;
      focus("view:timeline").click();
      await wait(() => idle() && document.querySelector(".sidebar-time-heading") && !row("p:alpha"), "timeline view");
      check(document.querySelectorAll(".session-item").length === 4, "timeline contains every conversation once");
      check(!focus("add-project") && document.querySelector(".sidebar-organize-toolbar").children.length === 2, "no timeline plus");
      focus("view:workspace").click();
      await wait(() => idle() && focus("add-project"), "workspace restored");
      focus("section:projects").click();
      await wait(() => idle() && focus("section:projects").getAttribute("aria-expanded") === "false", "projects collapsed");
      focus("add-project").click();
      await wait(() => document.querySelector("#project-dialog").open, "add project");
      const workspace = document.querySelector("#project-workspace");
      workspace.value = query.get("workspace"); workspace.dispatchEvent(new Event("input", { bubbles: true }));
      document.querySelector("#project-form").requestSubmit();
      await wait(() => idle() && row("p:gamma") && !document.querySelector("#project-dialog").open, "new project visible in workspace");
      if (innerWidth < 760) document.querySelector("#open-sidebar").click();
      check(focus("section:projects").getAttribute("aria-expanded") === "true" &&
        !(await layout()).collapsed.includes("section:projects"), "creation reveals project");
      reports.addFromCollapsedProjects = true;
      document.querySelector("#reset-sidebar-layout").click();
      submitDialog();
      await wait(() => idle() && !document.querySelector(".sidebar-organizer-dialog") && projectOrder() === "alpha,beta,gamma", "reset ordering");
      check(document.querySelectorAll(".session-item").length === 4, "reset keeps all conversations");
      reports.reset = true;
      focus("project:beta").click();
      await wait(async () => idle() && (await layout()).collapsed.includes("project:beta"), "saved for restart");
      const session = id => row(`s:alpha/${id}`)?.querySelector(".session-item");
      const key = (node, key) => node.dispatchEvent(new KeyboardEvent("keydown", { key, bubbles: true, cancelable: true }));
      const mouse = (node, opts) => node.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, ...opts }));
      const right = node => {
        check(!node.dispatchEvent(new MouseEvent("contextmenu", { bubbles: true, cancelable: true,
          clientX: 70, clientY: 98 })), "suppressed native menu");
        const items = [...document.querySelectorAll("#sidebar-session-menu > button")];
        check(items.length && items.every(item => {
          const svg = item.querySelector(":scope > .menu-icon:first-child > svg");
          return svg?.childElementCount && svg.getBoundingClientRect().width >= 12 &&
            svg.getBoundingClientRect().left - item.getBoundingClientRect().left <= 14;
        }), "context actions have visible leading SVG icons");
      };
      const control = selector => wait(() => document.querySelector(selector + ":enabled"), selector);
      const initial = location.hash;
      right(session(one));
      check(document.querySelector("#sidebar-session-menu [role=separator]"), "separated contextual menu");
      const exportButton = await menuItem(t("side.export"));
      exportButton.dispatchEvent(new PointerEvent("pointerenter", { pointerType: "mouse" }));
      check(exportButton.isConnected && exportButton.getAttribute("aria-expanded") === "true", "export opens on hover");
      check(document.querySelector("[data-session-action=export_json]") && location.hash === initial, "background session export submenu");
      let backup;
      document.addEventListener("click", event => {
        const download = event.target.closest("a[download]");
        if (!download) return;
        event.preventDefault(); backup = fetch(download.href).then(response => response.json());
      }, true);
      document.querySelector("#sidebar-session-menu [data-session-action=export_json]").click();
      const backupError = document.querySelector("#session-backup-dialog [data-backup-error]");
      await wait(() => backup || !backupError.hidden, "download from session menu");
      check(backup && (await backup).session_id === one && location.hash === initial, "JSON export from background session: " + backupError.textContent);
      reports.sidebarBackup = true;
      key(session(one), "F2");
      const edit = await control("input.sidebar-rename");
      edit.value = "Renamed alpha"; edit.dispatchEvent(new Event("input", { bubbles: true })); key(edit, "Enter");
      await wait(() => !document.querySelector("input.sidebar-rename") && session(one)?.textContent.includes("Renamed alpha"), "inline rename");
      reports.inlineRename = true;
      const confirm = async action => (await control(`[data-confirm-batch="${action}"]`)).click();
      mouse(session(one), { ctrlKey: true }); mouse(session(two), { shiftKey: true });
      check(document.querySelectorAll('.session-item[aria-pressed="true"]').length === 2 && location.hash === initial, "ctrl and shift select in place");
      for (const item of document.querySelectorAll(".session-item[aria-pressed=true]")) {
        const box = item.querySelector(".sidebar-check");
        const frame = box.getBoundingClientRect();
        const mark = box.querySelector("svg path")?.getBoundingClientRect();
        check(mark?.height > 0 && Math.abs(mark.left + mark.right - frame.left - frame.right) < 1 &&
          Math.abs(mark.top + mark.bottom - frame.top - frame.bottom) < 1, "checkmark centered in selection box");
      }
      check(!document.querySelector(".session-item[aria-pressed=false] .sidebar-check svg"), "unchecked rows have no mark");
      (await control("[data-batch-action=trash]")).click(); await confirm("trash");
      await wait(() => !session(one) && !session(two), "batch moved to bin");
      (await control(".sidebar-undo button")).click();
      await wait(() => session(one) && session(two), "batch undo");
      reports.batchUndo = true;
      mouse(session(two), { ctrlKey: true });
      (await control("[data-batch-action=trash]")).click(); await confirm("trash");
      await wait(() => !session(two) && !document.querySelector("[data-confirm-batch]") && focus("list-options"), "move one to bin");
      await options("side.bin");
      await wait(() => session(two) && !session(one), "trash only");
      check(!row(`s:default/${query.get("old")}`), "archive not in bin");
      await options("side.emptyBin"); await confirm("purge");
      await wait(() => !session(two) && !document.querySelector("[data-confirm-batch]"), "empty bin");
      await options("side.old");
      check(row(`s:default/${query.get("old")}`), "historical archive survived");
      focus("section:projects").click();
      await wait(() => session(one) && !session(two) && focus("project:beta")?.getAttribute("aria-expanded") === "false", "back from archive");
      reports.emptyBin = true;
      const live = () => row(`s:beta/${query.get("busy")}`);
      const running = await wait(() => document.querySelector(".sidebar-live-count:not([hidden])"), "running count");
      running.click();
      await wait(live, "find hidden live session");
      right(live().querySelector(".session-item"));
      check(!document.querySelector("[data-session-action=trash]") && location.hash === initial, "no immediate trash during run");
      (await control('#sidebar-session-menu [data-session-action="stopTrash"]')).click();
      await wait(() => document.querySelector("#session-action-dialog").open, "confirm stop first");
      document.querySelector("#confirm-session-action").click();
      const error = document.querySelector("#session-action-error");
      await wait(() => !document.querySelector("#session-action-dialog").open || !error.hidden, "stop then move", 24000);
      check(error.hidden && location.hash === initial, "background stop and trash: " + error.textContent);
      await wait(() => !live(), "left running filter");
      await options("side.bin");
      await wait(live, "stopped in bin");
      const undo = await wait(() => [...document.querySelectorAll(".sidebar-undo button")].at(-1), "undo stopped task");
      undo.click();
      await wait(() => !live(), "restore stopped session");
      focus("section:projects").click();
      check(focus("project:beta").getAttribute("aria-expanded") === "false" && location.hash === initial, "stop preserves layout and selection");
      reports.backgroundStopTrash = true;
      check(document.documentElement.scrollWidth <= innerWidth, "no horizontal overflow"); check(!errors.length, JSON.stringify(errors));
      output.textContent = JSON.stringify({ passed: true, reports });
    } catch (error) { output.textContent = JSON.stringify({ passed: false, reports, error: String(error.stack), errors, toasts }); }
  })();
})();

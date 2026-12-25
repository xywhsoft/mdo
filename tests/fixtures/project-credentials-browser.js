import { api } from "./js/api/client.js";
import { loadLocale } from "./js/i18n.js";
import { createMemoryManagement } from "./js/features/settings/memory-management.js";

const find = selector => document.querySelector(selector);
const result = find("#result");
function check(ok, stage) { if (!ok) throw new Error(stage); }
async function waitFor(check, stage) {
  for (let i = 0; i < 200; i++) {
    if (check()) return;
    await new Promise(resolve => setTimeout(resolve, 15));
  }
  throw new Error(stage);
}
try {
  await loadLocale("zh-CN");
  await api.get("/project-purge-intent");
  const projects = (await api.get("/projects")).data;
  const memory = createMemoryManagement({
    panel: find("[data-settings-panel=memory]"),
    projectsStore: { get: () => ({ data: projects }), subscribe: () => () => {} },
  });
  const toggle = find("#credential-enabled");
  const panel = find("#project-credentials");
  const add = find("#credential-add");
  const row = ".credential-item";
  memory.setActive(true);
  check(panel.hidden, "global scope");
  memory.selectScope("default");
  await waitFor(() => !toggle.disabled && toggle.checked, "initial");
  toggle.click();
  await waitFor(() => !toggle.disabled && !toggle.checked, "disabled");
  toggle.click();
  check(find("dialog[open]") && !toggle.checked, "consent");
  find("dialog .secondary-button").click();
  check(!toggle.checked, "cancel");
  toggle.click();
  find("dialog [type=submit]").click();
  await waitFor(() => !add.hidden && !add.disabled, "enabled");
  add.click();
  find("dialog input").value = "test-alias";
  find("dialog input[type=password]").value = "ui-fixture";
  find("dialog [type=submit]").click();
  await waitFor(() => find(row) && !toggle.disabled, "added");
  check(!document.body.textContent.includes("ui-fixture") && !find("dialog"), "no echo");
  const oldRow = find(row);
  find(row + " button").click();
  check(find("dialog input[type=password]").value === "", "empty replacement");
  find("dialog input[type=password]").value = "updated-fixture";
  find("dialog [type=submit]").click();
  await waitFor(() => !oldRow.isConnected && !toggle.disabled && !find("dialog"), "rotated");
  toggle.click();
  await waitFor(() => !toggle.disabled && !toggle.checked, "off again");
  check(add.hidden && document.querySelectorAll(row + " button").length === 1, "only deletion");
  find(row + " button").click();
  find("dialog [type=submit]").click();
  await waitFor(() => !find(row) && !toggle.disabled, "deleted");
  memory.selectScope("isolated");
  await waitFor(() => !toggle.disabled && toggle.checked, "independent project");
  add.click();
  memory.selectScope("");
  check(panel.hidden && !find("dialog"), "scope reset");
  memory.destroy();
  result.textContent = "passed";
} catch (error) { result.textContent = error.message; }

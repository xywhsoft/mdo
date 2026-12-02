import { errorMessage, toast } from "../../utils/dom.js";
import { targetState } from "../../api/target.js";

const extensionSections = new Set(["agents", "subagents", "tools", "skills",
  "mcp", "commands", "knowledge"]);

export function createResourcePanels() {
  const loaders = {
    "local-models": async () => (await import("./local-models.js"))
      .createLocalModelPanel(document.querySelector("#settings-local-models-list")),
    "models": async () => {
      const panel = (await import("./model-config-panel.js"))
        .createModelConfigPanel(document.querySelector("#settings-models-list"));
      return { destroy: () => panel.destroy(),
        selectSection: section => { if (section === "models") void panel.ensureLoaded(); } };
    },
    "extension-list": async () => (await import("./extension-panels.js")).createExtensionPanels(),
    "extensions": async () => (await import("./plugin-workbench.js"))
      .createPluginWorkbench(document.querySelector("#settings-extensions-list")),
  };
  const panels = new Map(), loading = new Map();
  const groupFor = section => extensionSections.has(section) ? "extension-list" : section;
  let selected = "", disposed = false, pendingResource = null;
  function rememberResource(event) {
    if (extensionSections.has(event.detail?.kind) && !panels.has("extension-list"))
      pendingResource = { detail: event.detail, target: targetState().selected?.id };
  }
  window.addEventListener("mdo-open-resource", rememberResource);
  return Object.freeze({
    hasPendingChanges: () => [...panels.values()].some(panel => panel.hasPendingChanges?.()),
    selectSection(section) {
      selected = section;
      for (const panel of panels.values()) panel.selectSection(section);
      const group = groupFor(section);
      if (!Object.hasOwn(loaders, group) || panels.has(group) || loading.has(group)) return;
      loading.set(group, loaders[group]().then(panel => {
        if (disposed) { panel.destroy(); return; }
        panels.set(group, panel);
        panel.selectSection(selected);
        if (group === "extension-list" && pendingResource) {
          const { detail, target } = pendingResource;
          pendingResource = null;
          if (target === targetState().selected?.id)
            window.dispatchEvent(new CustomEvent("mdo-open-resource", { detail }));
        }
      }).catch(error => {
        if (!disposed && groupFor(selected) === group) toast(errorMessage(error), "error");
      }).finally(() => loading.delete(group)));
    },
    destroy() {
      disposed = true;
      window.removeEventListener("mdo-open-resource", rememberResource);
      for (const panel of panels.values()) panel.destroy();
      panels.clear();
    },
  });
}

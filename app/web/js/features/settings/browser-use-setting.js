import { createApplicationClient } from "../../api/application.js";
import { subscribeTarget, targetState } from "../../api/target.js";
import { subscribeLocale, t } from "../../i18n.js";
import { errorMessage } from "../../utils/dom.js";
import { changeDirectory } from "./directory-documents.js";

// Use the plugin manager's persisted selection, including preset changes.
// No second preference or autosave request should race the activation plan.
export function createBrowserUseSetting(row) {
  if (!row) return null;
  const input = row.querySelector("input"), status = row.querySelector('[role="status"]');
  const sdk = createApplicationClient(() => ({ extension: "mdo.plugin-manager" }));
  const device = () => targetState().selected?.id || "local";
  let owner = device(), active = false, saving = false, item, request, failure = "";
  function render() {
    row.hidden = !item && !failure;
    input.checked = item?.enabled === true;
    input.disabled = !item || saving || Boolean(failure);
    status.textContent = failure || item?.error ||
      (item?.state === "recovery" ? t("ui.pluginWorkbench.recoveryMode", {}, "恢复模式") :
        item && item.enabled !== item.effective_enabled ? t("settings.browserUseRestart", {}, "设置已保存，重启 mdo 后生效。") : "");
    status.hidden = !status.textContent;
  }
  async function refresh() {
    if (!active || saving) return;
    request?.abort();
    request = new AbortController();
    const { signal } = request;
    try {
      const result = await sdk.call("plugin.list", {}, { signal });
      if (signal.aborted) return;
      item = result.items.find(p => p.id === "plugin:mdo.browser-use" && p.source === "builtin");
      failure = "";
    } catch (e) {
      if (signal.aborted) return;
      failure = errorMessage(e);
    }
    render();
  }
  const isolate = event => event.stopPropagation();
  async function change(event) {
    isolate(event);
    if (saving || !item || owner !== device()) return render();
    const enabled = input.checked;
    request?.abort();
    request = new AbortController();
    const { signal } = request;
    saving = true;
    render();
    try {
      const result = await changeDirectory("plugins", item, "enable", { enabled }, { signal });
      if (result && !signal.aborted) window.dispatchEvent(new CustomEvent("mdo-plugins-changed"));
    } catch (e) {
      if (!signal.aborted) {
        status.textContent = errorMessage(e);
        status.hidden = false;
        input.disabled = false;
      }
      return;
    } finally {
      if (!signal.aborted) saving = false;
    }
    if (!signal.aborted) await refresh();
  }
  const reset = () => {
    request?.abort();
    saving = false;
    item = null;
    failure = "";
    render();
  };
  const stopTarget = subscribeTarget(() => {
    if (owner !== device()) { owner = device(); reset(); void refresh(); }
  });
  const stopLocale = subscribeLocale(render);
  const events = ["mdo-plugins-changed", "mdo-plugin-runtime-state"];
  for (const name of events) window.addEventListener(name, refresh);
  input.addEventListener("input", isolate);
  input.addEventListener("change", change);
  return {
    selectSection(section) {
      active = section === "agent";
      if (active) void refresh();
      else reset();
    },
    destroy() {
      active = false;
      reset();
      stopTarget();
      stopLocale();
      for (const name of events) window.removeEventListener(name, refresh);
      input.removeEventListener("input", isolate);
      input.removeEventListener("change", change);
    },
  };
}

import { api, resourceId } from "../../api/client.js";
import { isRemoteTarget } from "../../api/target.js";
import { t, uiMessage, setUiText } from "../../i18n.js";
import { element } from "../../utils/dom.js";

const label = key => uiMessage("credentials." + key);
const button = (key, className = "secondary-button", type = "button") =>
  element("button", { className, text: label(key), attrs: { type } });

// Only the temporary local form owns the value. Neither the settings
// autosave controller nor the memory editor receives it.
function ask(action, project, name, signal) {
  return new Promise(resolve => {
    const dialog = element("dialog", { className: "dialog device-password-dialog",
      attrs: { "aria-label": t("credentials." + action) } });
    const form = element("form", { className: "remote-form", attrs: { autocomplete: "off" } });
    const submit = button(action, action === "delete" ? "danger-button" : "primary-button", "submit");
    const cancel = element("button", { className: "secondary-button", text: uiMessage("memory.cancel"),
      attrs: { type: "button" } });
    const alias = element("input", { attrs: { required: "", maxlength: 64, autocapitalize: "none",
      spellcheck: "false", pattern: "[A-Za-z0-9_\\-][A-Za-z0-9._\\-]{0,63}", placeholder: "production-ssh" } });
    const password = element("input", { attrs: { type: "password", required: "", maxlength: 4096,
      autocomplete: "new-password", spellcheck: "false" } });
    const saving = action === "add" || action === "replace";
    form.append(element("h2", { text: label(action) }),
      element("strong", { text: project.id === "default" ? t("nav.defaultProject") : project.name || project.id }));
    if (name) form.append(element("code", { text: "@credential/" + name }));
    if (action === "enable") form.append(element("p", { text: label("risk") }));
    if (action === "delete") form.append(element("p", { text: label("deleteHint") }));
    if (action === "add") form.append(element("label", {}, [element("span", { text: label("alias") }), alias]));
    if (saving) form.append(element("label", {}, [element("span", { text: label("value") }), password]),
      element("p", { text: label("private") }));
    form.append(element("div", { className: "device-password-actions" }, [cancel, submit]));
    function finish(result) {
      signal.removeEventListener("abort", abort);
      password.value = "";
      dialog.close();
      dialog.remove();
      resolve(result);
    }
    function abort() { finish(null); }
    signal.addEventListener("abort", abort, { once: true });
    dialog.addEventListener("cancel", event => { event.preventDefault(); abort(); });
    cancel.addEventListener("click", abort);
    form.addEventListener("submit", event => {
      event.preventDefault();
      if (saving && new TextEncoder().encode(password.value).length > 4096) {
        password.setCustomValidity(t("credentials.credential_invalid"));
        password.reportValidity();
        return;
      }
      finish({ action, ...(saving || name ? { name: name || alias.value } : {}),
        ...(saving ? { password: password.value } : {}) });
    });
    password.addEventListener("input", () => password.setCustomValidity(""));
    dialog.append(form);
    document.body.append(dialog);
    dialog.showModal();
    (action === "add" ? alias : saving ? password : cancel).focus();
  });
}

export function createProjectCredentials(panel) {
  const root = panel.querySelector("#project-credentials");
  const toggle = root.querySelector("#credential-enabled");
  const add = root.querySelector("#credential-add");
  const status = root.querySelector("#credential-status");
  const list = root.querySelector("#credential-list");
  let current = null;

  function render(state, error = "") {
    const data = state.data;
    toggle.checked = !!data?.enabled;
    toggle.disabled = !data || state.busy;
    add.hidden = !data?.enabled;
    add.disabled = state.busy;
    status.dataset.tone = error ? "error" : "neutral";
    setUiText(status, error ? label(error) : state.busy ? uiMessage("memory.loading")
      : data?.enabled ? label("usage") : data?.names.length ? label("retained") : "");
    list.replaceChildren();
    for (const name of data?.names || []) {
      const row = element("div", { className: "credential-item" }, [
        element("code", { text: "@credential/" + name }),
      ]);
      for (const action of data.enabled ? ["replace", "delete"] : ["delete"]) {
        const control = button(action, "");
        control.disabled = state.busy;
        control.setAttribute("aria-label", t("credentials." + action) + " " + name);
        control.addEventListener("click", () => void update(state, action, name));
        row.append(control);
      }
      list.append(row);
    }
  }

  async function update(state, action, name = "") {
    if (!state || state !== current || state.busy || isRemoteTarget()) return;
    const signal = state.controller.signal;
    const revision = state.data?.revision;
    const body = !action || action === "disable" ? { action } : await ask(action, state.project, name, signal);
    if (!body || state !== current || signal.aborted || isRemoteTarget()) return;
    state.busy = true;
    render(state);
    let error = "";
    try {
      const result = action ? await api.post(state.path, { ...body, revision }, { signal })
        : await api.get(state.path, { signal });
      state.data = result.data;
    } catch (cause) {
      error = ["credential_conflict", "credential_exists", "credential_limit", "credential_invalid",
        "credential_unsupported"].includes(cause?.code) ? cause.code : "credential_unavailable";
      // A failed transport can follow a committed mutation. Never re-submit
      // with a stale revision or imply the old authorization is still current.
      if (["credential_conflict", "credential_unavailable"].includes(error)) state.data = null;
    } finally {
      delete body.password;
      state.busy = false;
      if (state === current) render(state, error);
    }
  }
  function select(project) {
    current?.controller.abort();
    current = null;
    list.replaceChildren();
    toggle.checked = false;
    root.hidden = !project || isRemoteTarget();
    if (root.hidden) return;
    current = { project, path: "/project-credentials/" + resourceId(project.id),
      controller: new AbortController(), data: null, busy: false };
    void update(current);
  }
  function onToggle() {
    const enable = toggle.checked;
    toggle.checked = !enable;
    void update(current, enable ? "enable" : "disable");
  }
  const onAdd = () => void update(current, "add");
  toggle.addEventListener("change", onToggle);
  add.addEventListener("click", onAdd);
  return { select, destroy() {
    select(null);
    toggle.removeEventListener("change", onToggle);
    add.removeEventListener("click", onAdd);
  } };
}

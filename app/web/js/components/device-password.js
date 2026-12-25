import { t } from "../i18n.js";
import { element } from "../utils/dom.js";

const text = (key, args = {}) => t(`devices.password.${key}`, args);

// A native modal also works before app boot and above the transfer dialog.
// Only the lifetime of the open form owns its input elements.
export function passwordDialog({ action, name, challenge, signal, save }) {
  if (signal?.aborted) return Promise.resolve(null);
  const connecting = action === "connect";
  const title = connecting ? text("prompt", { name }) : text(action);
  const dialog = element("dialog", { className: "dialog device-password-dialog", attrs: { "aria-label": title } });
  const form = element("form", { className: "remote-form", attrs: { autocomplete: "off" } });
  const status = element("div", { className: "device-password-status", attrs: { role: "status" } });
  const show = element("input", { attrs: { type: "checkbox" } });
  const cancel = element("button", { text: text("cancel"), className: "secondary-button", attrs: { type: "button" } });
  const submit = element("button", { text: text(connecting ? "connect" : action === "remove" ? "remove" : "save"),
    className: "primary-button", attrs: { type: "submit" } });
  const inputs = [];
  function field(key) {
    const input = element("input", { attrs: { type: "password", autocomplete: "off", maxlength: "512", required: "", spellcheck: "false" } });
    inputs.push(input);
    form.append(element("label", {}, [element("span", { text: text(key) }), input]));
    return input;
  }
  form.append(element("h2", { text: title }));
  if (!connecting) form.append(element("p", { text: text("disconnect") }));
  const current = action === "change" || action === "remove" ? field("current") : null;
  const password = action !== "remove" ? field(connecting ? "password" : "new") : null;
  const repeat = !connecting && password ? field("confirm") : null;
  form.append(element("label", {}, [show, element("span", { text: text("show") })]), status,
    element("div", { className: "device-password-actions" }, [cancel, submit]));
  dialog.append(form);
  show.addEventListener("change", () => {
    for (const input of inputs) input.type = show.checked ? "text" : "password";
  });
  const until = Date.now() + (challenge?.retry_after || 0) * 1000;
  let busy = false, interval = 0;
  function countdown() {
    const seconds = Math.max(0, Math.ceil((until - Date.now()) / 1000));
    const wrong = challenge?.error === "incorrect" ? text("password_incorrect") : "";
    status.textContent = [wrong, seconds ? text("wait", { seconds }) : ""].filter(Boolean).join(" ");
    submit.disabled = busy || seconds > 0;
    if (!seconds) clearInterval(interval);
  }
  if (challenge?.retry_after) interval = setInterval(countdown, 250);
  countdown();
  return new Promise(resolve => {
    function finish(result) {
      clearInterval(interval); signal?.removeEventListener("abort", abort);
      for (const input of inputs) input.value = "";
      if (dialog.open) dialog.close();
      dialog.remove(); resolve(result);
    }
    function abort() { finish(null); }
    signal?.addEventListener("abort", abort, { once: true });
    cancel.addEventListener("click", abort);
    dialog.addEventListener("cancel", event => { event.preventDefault(); if (!busy) abort(); });
    form.addEventListener("submit", async event => {
      event.preventDefault();
      if (busy || submit.disabled || Date.now() < until) return;
      if (connecting) return finish(password.value);
      if (password && ([...password.value].length < 8 || new TextEncoder().encode(password.value).length > 512)) {
        status.textContent = text("password_invalid"); return;
      }
      if (repeat && repeat.value !== password.value) { status.textContent = text("mismatch"); return; }
      busy = cancel.disabled = submit.disabled = true;
      for (const input of inputs) input.disabled = true;
      status.textContent = text("saving");
      try {
        const result = await save({ action: action === "remove" ? "remove" : "set",
          ...(password ? { password: password.value } : {}), ...(current ? { current_password: current.value } : {}) });
        finish(result);
      } catch (error) {
        busy = submit.disabled = cancel.disabled = false;
        for (const input of inputs) input.disabled = false;
        status.textContent = passwordError(error);
        if (current) { current.value = ""; current.focus(); }
      }
    });
    document.body.append(dialog); dialog.showModal(); inputs[0].focus();
  });
}
export function passwordError(error) {
  return text(["password_incorrect", "password_storage_failed", "password_login_required", "password_invalid",
    "remote_login_required", "password_busy", "password_owner_required"].includes(error?.code) ? error.code : "failed");
}
export function askDevicePassword(name, challenge, signal) {
  return passwordDialog({ action: "connect", name, challenge, signal });
}

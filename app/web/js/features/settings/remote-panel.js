import { uiMessage, setUiText as writeUiText, t as uiText, t, subscribeLocale } from "../../i18n.js";

import { api } from "../../api/client.js";
import { isRemoteTarget, targetState, subscribeTarget } from "../../api/target.js";
import { errorMessage } from "../../utils/dom.js";
import { connectorRequest } from "../../api/connector.js";
import { passwordDialog, passwordError } from "../../components/device-password.js";
import { createLoginWindow } from "../account/login-window.js";

export function createRemotePanel() {
  const panel = document.querySelector("#remote-panel"), form = panel.querySelector("form");
  const status = panel.querySelector("[data-remote-status]"), submit = form.querySelector("[type=submit]");
  let snapshot = null, pending = false, timer = 0, dirty = false, failure = "";
  const receive = form.elements.allow_receive;
  const security = panel.querySelector("[data-remote-password]");
  const passwordButtons = security.querySelectorAll("[data-password-action]");
  let receiveSupported = true;
  function render() {
    if (!snapshot) return;
    panel.querySelector("[data-remote-android]").hidden = snapshot.platform !== "android";
    const stages = { disabled: uiText("devices.stage.disabled", {}, "已关闭"), connecting: uiText("devices.stage.connecting", {}, "正在连接"), reconnecting: uiText("devices.stage.reconnecting", {}, "正在重连"), online: uiText("devices.online", {}, "在线"), revoked: uiText("devices.stage.revoked", {}, "授权已撤销") };
    writeUiText(status, uiMessage(`devices.stage.${snapshot.stage}`, {}, stages[snapshot.stage] || snapshot.stage));
    if (snapshot.error) status.textContent += ` · ${snapshot.error}`;
    if (failure) status.textContent += ` · ${failure}`;
    if (snapshot.allow_remote && !snapshot.persistent)
      status.textContent += " · " + t("devices.temporary", {}, "此平台只在本次运行中保持授权");
    writeUiText(panel.querySelector("[data-remote-target]"), isRemoteTarget() ?
      uiMessage("devices.targetSettings", { name: targetState().selected.name }, `这些设置作用于目标设备 ${targetState().selected.name}。`) :
      uiMessage("devices.localSettings", {}, "开启后，此设备主动连接中继；同账号的其他设备可以控制它。"));
    const readonly = isRemoteTarget() && (targetState().selected.mode === "view" ||
      !targetState().connected || targetState().runtimeChanged);
    for (const control of form.elements) control.disabled = pending || readonly;
    if (receive) receive.disabled = pending || readonly || !receiveSupported;
    submit.disabled = pending || readonly;
    security.hidden = isRemoteTarget();
    const locked = snapshot.password_required;
    const unavailable = snapshot.password_unavailable || snapshot.persistence_available === false;
    security.querySelector("[data-password-info]").textContent = unavailable ? t("devices.password.password_storage_failed") :
      locked ? t("devices.password.enabled") : t("devices.password.disabled");
    for (const button of passwordButtons) {
      const action = button.dataset.passwordAction;
      button.hidden = action === "set" ? locked : !locked;
      button.disabled = pending || (unavailable && action !== "reset");
    }
  }
  const savePassword = body => connectorRequest("/connector/password", body);
  async function resetPassword() {
    if (!window.confirm(t("devices.password.resetConfirm"))) return;
    await savePassword({ action: "begin_reset" });
    const login = createLoginWindow({ scope: () => "local-password-reset", request: api, allowBrowser: () => true });
    try {
      if (await login.open((await api.get("/account")).data)) return await savePassword({ action: "reset" });
    } finally { login.dispose(); }
  }
  for (const button of passwordButtons) button.addEventListener("click", async () => {
    if (!snapshot || pending || isRemoteTarget()) return;
    pending = true; failure = ""; render();
    try {
      const action = button.dataset.passwordAction;
      const result = action === "reset" ? await resetPassword() : await passwordDialog({ action, save: savePassword });
      if (result) {
        snapshot = result;
        if (action === "reset") form.elements.allow_remote.checked = false;
      }
    } catch (error) { failure = passwordError(error); }
    finally { pending = false; render(); await refresh(); }
  });
  async function refresh() {
    clearTimeout(timer);
    try {
      snapshot = (await api.get("/remote")).data;
      if (!dirty) { form.elements.device_name.value = snapshot.name || ""; form.elements.allow_remote.checked = snapshot.allow_remote; }
      if (receive && !dirty) {
        try { receive.checked = (await api.get("/device-transfers/policy")).data.allow_receive; receiveSupported = true; }
        catch (cause) { if (cause.status === 404) receiveSupported = false; else throw cause; }
      }
      render();
    } catch (error) { writeUiText(status, errorMessage(error)); }
    finally { timer = setTimeout(refresh, pending ? 500 : snapshot?.allow_remote || !panel.hidden ? 10000 : 30000); }
  }
  form.addEventListener("input", () => { dirty = true; });
  form.addEventListener("submit", async event => {
    event.preventDefault(); if (pending) return;
    const allow = form.elements.allow_remote.checked, name = form.elements.device_name.value.trim();
    if (allow && (!name || new TextEncoder().encode(name).length > 96)) {
      writeUiText(status, uiMessage("devices.nameInvalid", {}, "设备名称须为 1–96 个 UTF-8 字节。")); return;
    }
    pending = true; failure = ""; render();
    try {
      const next = (await api.post("/remote", allow ? { allow_remote: true, name } : { allow_remote: false })).data;
      const until = Date.now() + 20000, job = next.job.id;
      while (Date.now() < until) {
        const state = (await api.get("/remote")).data;
        if (state.job.id !== job || state.job.state === "failed") throw new Error(state.error || "Device operation changed");
        if (state.job.state === "done") {
          snapshot = state;
          if (receive && receiveSupported) await api.put("/device-transfers/policy", { allow_receive: receive.checked });
          dirty = false; break;
        }
        await new Promise(resolve => setTimeout(resolve, 300));
      }
      if (dirty) throw new Error(t("devices.operationTimeout", {}, "设备操作超时，请重新读取状态后再操作。"));
    } catch (error) { failure = errorMessage(error); }
    finally { pending = false; render(); await refresh(); }
  });
  subscribeLocale(render); subscribeTarget(render); void refresh();
  window.addEventListener("pagehide", () => clearTimeout(timer), { once: true });
  return { hasPendingChanges: () => pending || dirty };
}

import { localeDefinitions } from "../../locale-registry.js";
import { setUiText as writeUiText, uiMessage, currentLocale, loadLocale, supportedLocales, t } from "../../i18n.js";

import { applyAppearance, applySettings, loadSettings, restoreSettings } from "../../state/settings.js";
import { errorMessage, toast } from "../../utils/dom.js";

import { createSettingsAutosave, changedSettingsValues } from "./settings-autosave.js";
import { createBrowserUseSetting } from "./browser-use-setting.js";
import { createSettingsPages } from "./settings-pages.js";

function number(form, name) {
  return Number(form.elements[name].value);
}

const outputDefaults = {
  process_preview_kib: 32,
  process_turn_kib: 128,
  process_capture_mib: 64,
  process_store_mib: 1024,
  process_retention_days: 7,
  process_auto_save: true,
  process_fold_warnings: true,
};

export function validateOutputLimits(form) {
  const { process_preview_kib: preview, process_turn_kib: turn,
    process_capture_mib: capture, process_store_mib: store } = form.elements;
  if (!preview || !turn || !store || !capture) return true;
  const small = Number(turn.value) < Number(preview.value);
  const full = Number(store.value) < Number(capture.value);
  turn.setCustomValidity(small ? t("settings.outputRange") : "");
  store.setCustomValidity(full ? t("settings.outputRange") : "");
  return !small && !full;
}

export function settingsPatch(form) {
  const proxySecretRef = form.elements.proxy_secret_ref.value.trim();
  return {
    locale: form.elements.locale.value,
    appearance: {
      theme: form.elements.theme.value,
      font_size: form.elements.font_size.value,
      density: form.elements.density.value,
    },
    composer: { submit_mode: form.elements.submit_mode.value },
    notifications: { sound: form.elements.completion_sound.checked },
    power: { prevent_sleep: form.elements.prevent_sleep.checked },
    agent: {
      permission_profile: form.elements.permission_profile.value,
      line_ending: form.elements.line_ending.value,
      reasoning_effort: form.elements.reasoning_effort.value,
      user_instructions: form.elements.user_instructions.value,
      reply_language: form.elements.reply_language.value === "custom"
        ? form.elements.reply_language_custom.value.trim() : form.elements.reply_language.value,
      web_search: form.elements.web_search.checked,
      memory: form.elements.memory.checked,
      schedules: form.elements.schedules.checked,
      max_turns: number(form, "max_turns"),
      max_task_model_calls: number(form, "max_task_model_calls"),
      max_task_tokens: number(form, "max_task_tokens"),
      ...(form.elements.model_request_timeout_seconds ? {
        model_request_timeout_seconds: number(form, "model_request_timeout_seconds"),
      } : {}),
      recovery_retries: form.elements.recovery_retries ? number(form, "recovery_retries") : 10,
      ...Object.fromEntries(Object.keys(outputDefaults).filter(name => form.elements[name])
        .map(name => [name, typeof outputDefaults[name] === "boolean"
          ? form.elements[name].checked : number(form, name)])),
      async_compaction: form.elements.async_compaction.checked,
      max_parallel_tools: number(form, "max_parallel_tools"),
      max_parallel_subagents: number(form, "max_parallel_subagents"),
    },
    transport: {
      ca_pem_path: form.elements.ca_pem_path.value.trim(),
      proxy: {
        kind: form.elements.proxy_kind.value,
        ...(form.elements.proxy_kind.value === "system" ? {} : {
        host: form.elements.proxy_host.value.trim(),
        port: number(form, "proxy_port"),
        user: form.elements.proxy_user.value.trim(),
        bypass: form.elements.proxy_bypass.value.split(/[,\r\n]+/).map(value => value.trim()).filter(Boolean).join(","),
        ...(form.elements.proxy_clear_secret.checked ? { credential: null }
          : proxySecretRef ? { credential: { secret_ref: proxySecretRef } } : {}),
        }),
      },
    },
    workspace: {
      open_mode: form.elements.open_mode.value,
      confirm_external_write: form.elements.confirm_external_write.checked,
    },
  };
}

export function validateSettingsProxy(form, snapshot) {
  const kind = form.elements.proxy_kind.value;
  const manual = kind === "http-connect" || kind === "socks5";
  for (const name of ["proxy_host", "proxy_port", "proxy_user", "proxy_secret_ref",
    "proxy_bypass", "proxy_clear_secret"]) form.elements[name].disabled = kind === "system";
  form.elements.proxy_host.required = manual;
  form.elements.proxy_port.min = manual ? "1" : "0";
  const user = form.elements.proxy_user;
  const hasCredential = Boolean(snapshot?.transport?.proxy?.credential_configured) ||
    Boolean(form.elements.proxy_secret_ref.value.trim());
  user.setCustomValidity(manual && !form.elements.proxy_clear_secret.checked &&
    hasCredential && !user.value.trim() ? t("settings.proxyUserRequired", {},
      "配置密码引用时须填写代理用户名。") : "");
  return kind === "system" || (form.elements.proxy_host.validity.valid &&
    form.elements.proxy_port.validity.valid && user.validity.valid);
}

export function createSettingsView({ form, store, navigation, onApplied }) {
  const lifetime = new AbortController();
  const browserUse = createBrowserUseSetting(document.querySelector("#settings-browser-use"));
  const revision = document.querySelector("#settings-revision");
  const feedback = document.querySelector("#settings-feedback");
  const actions = document.querySelector("#settings-actions");
  const applyButton = document.querySelector("#apply-settings");
  const discardButton = document.querySelector("#discard-settings");
  const restoreButton = document.querySelector("#restore-settings");
  const restoreConfirm = document.querySelector("#restore-confirm");
  const cancelRestoreButton = document.querySelector("#cancel-restore");
  const confirmRestoreButton = document.querySelector("#confirm-restore");
  const pages = createSettingsPages({
    workspace: document.querySelector("#settings-workspace"), form, navigation,
  });
  const proxyCredential = document.querySelector("#proxy-credential-state");
  const powerStatus = document.querySelector("#settings-power-status");
  const instructionsCount = document.querySelector("#settings-instructions-count");
  const pendingLink = document.querySelector("#settings-pending-link");
  let snapshot = null;
  let baselineFingerprint = "";
  let baselineValues = {};
  let submittedValues = null;
  let saveFailure = "";
  let busy = false;
  let selectedSection = "general";
  let lastEditedSection = "general";
  let localeReady = Promise.resolve();
  let previewActive = false;

  function values() {
    return Object.fromEntries([...form.elements].filter((field) => field.name)
      .map((field) => [field.name,
        field.type === "checkbox" ? field.checked : field.value]));
  }

  function fingerprint() {
    return snapshot ? JSON.stringify(settingsPatch(form)) : "";
  }

  function syncPendingLink() {
    pendingLink.hidden = !snapshot || fingerprint() === baselineFingerprint ||
      pages.usesPreferences(selectedSection);
  }

  function previewAppearance() {
    if (!snapshot) return;
    applyAppearance({ appearance: {
      theme: form.elements.theme.value,
      font_size: form.elements.font_size.value,
      density: form.elements.density.value,
    } });
  }

  function syncShortActions() {
    // Short mobile viewports can release the footer when it has no action.
    const idle = !busy && Boolean(snapshot) &&
      fingerprint() === baselineFingerprint &&
      feedback.dataset.tone !== "error";
    actions.dataset.shortState = !idle ? "active"
      : restoreButton.disabled ? "empty" : "restore";
  }

  function feedbackText(text, tone = "neutral") {
    writeUiText(feedback, text);
    feedback.dataset.tone = tone;
    syncShortActions();
  }

  function setBusy(value) {
    busy = value;
    const dirty = Boolean(snapshot) && fingerprint() !== baselineFingerprint;
    applyButton.disabled = value || !dirty;
    discardButton.disabled = value || !dirty;
    restoreButton.disabled = value || !snapshot?.user_patches?.settings;
    syncShortActions();
  }

  function validatePower() {
    const runtime = snapshot?.power_runtime;
    return !form.elements.prevent_sleep.checked || !runtime?.checked ||
      runtime.available;
  }

  function renderPowerStatus(settings) {
    const runtime = settings.power_runtime;
    writeUiText(powerStatus, !runtime?.checked
      ? uiMessage("settings.preventSleepChecking")
      : !runtime.available
        ? uiMessage("settings.preventSleepUnavailable")
        : uiMessage("settings.preventSleepReady"));
  }

  function focusAfterAction(preferred = feedback) {
    if (document.activeElement !== document.body &&
        document.activeElement !== document.documentElement) return;
    const target = preferred?.isConnected && !preferred.disabled &&
      preferred.getClientRects().length ? preferred : visibleFeedbackTarget();
    if (target?.isConnected && target.getClientRects().length)
      target.focus({ preventScroll: true });
  }

  function visibleFeedbackTarget() {
    return feedback.getClientRects().length ? feedback :
      pages.navigationTarget();
  }

  function renderStatus(settings) {
    writeUiText(revision, uiMessage("settings.autosaveDescription", {},
      "有效更改会自动保存。"));
    feedbackText(settings.transaction_service.runtime_consistent
      ? t("settings.synced", {}, "配置与本地服务保持同步。")
      : t("settings.runtimeError", { error: settings.transaction_service.last_error },
        `运行时配置需要处理：${settings.transaction_service.last_error}`),
    settings.transaction_service.runtime_consistent ? "neutral" : "error");
  }

  function renderProxyCredential(settings) {
    const configured = Boolean(settings.transport?.proxy?.credential_configured);
    document.querySelector("#proxy-clear-secret-row").hidden = !configured;
    writeUiText(proxyCredential, configured
      ? uiMessage("settings.proxyCredentialConfigured", {},
        "代理密码引用已配置；输入新引用可替换，或勾选清除。")
      : uiMessage("settings.proxyCredentialMissing", {}, "未配置代理密码引用。"));
  }

  function validateInstructions() {
    const customLanguage = form.elements.reply_language_custom;
    const custom = form.elements.reply_language.value === "custom";
    document.querySelector("#setting-reply-language-custom-row").hidden = !custom;
    customLanguage.required = custom;
    customLanguage.setCustomValidity(custom &&
      (!customLanguage.value.trim() || new TextEncoder().encode(customLanguage.value.trim()).length > 128 ||
        /[\x00-\x1f\x7f<>]/u.test(customLanguage.value))
      ? t("settings.replyLanguageInvalid") : "");
    const field = form.elements.user_instructions;
    const bytes = new TextEncoder().encode(field.value).length;
    field.setCustomValidity(bytes > 8192
      ? t("settings.instructionsTooLong", {}, "自定义指令不能超过 8192 字节。") : "");
    writeUiText(instructionsCount, uiMessage("settings.instructionsBytes",
      { bytes }, `${bytes} / 8192 字节`));
    instructionsCount.dataset.tone = bytes > 8192 ? "error" : "neutral";
    return bytes <= 8192 && customLanguage.validity.valid;
  }

  function validateProxy() {
    return validateSettingsProxy(form, snapshot);
  }

  function fill(settings, preserve = true) {
    const field = document.activeElement;
    const editing = form.contains(field) ? { field, value: field.value,
      start: field.selectionStart, end: field.selectionEnd,
      direction: field.selectionDirection, top: field.scrollTop, left: field.scrollLeft } : null;
    const retained = preserve && snapshot
      ? changedSettingsValues(submittedValues ?? baselineValues, values()) : {};
    snapshot = settings;
    if (form.elements.locale.options.length !== localeDefinitions.length || [...form.elements.locale.options].some((option,index) => option.value !== localeDefinitions[index].id))
      form.elements.locale.replaceChildren(...localeDefinitions.map(locale => new Option(locale.name, locale.id)));
    form.elements.locale.value = supportedLocales.includes(settings.locale)
      ? settings.locale : "zh-CN";
    form.elements.theme.value = settings.appearance.theme;
    form.elements.font_size.value = settings.appearance.font_size;
    form.elements.density.value = settings.appearance.density;
    form.elements.submit_mode.value = settings.composer.submit_mode;
    form.elements.prevent_sleep.checked = settings.power?.prevent_sleep ?? false;
    form.elements.prevent_sleep.disabled = Boolean(settings.power_runtime?.checked &&
      !settings.power_runtime.available && !form.elements.prevent_sleep.checked);
    renderPowerStatus(settings);
    form.elements.completion_sound.checked = Boolean(settings.notifications?.sound);
    form.elements.open_mode.value = settings.workspace.open_mode;
    form.elements.confirm_external_write.checked = settings.workspace.confirm_external_write;
    form.elements.permission_profile.value = settings.agent.permission_profile ?? "balanced";
    form.elements.line_ending.value = settings.agent.line_ending ?? "system";
    form.elements.reasoning_effort.value = settings.agent.reasoning_effort;
    form.elements.user_instructions.value = settings.agent.user_instructions ?? "";
    const replyLanguage = settings.agent.reply_language ?? "";
    form.elements.reply_language.value = ["", "zh-CN", "en-US", "ru-RU"].includes(replyLanguage)
      ? replyLanguage : "custom";
    form.elements.reply_language_custom.value = form.elements.reply_language.value === "custom" ? replyLanguage : "";
    validateInstructions();
    for (const [name, fallback] of Object.entries(outputDefaults)) {
      const field = form.elements[name];
      if (field) field[typeof fallback === "boolean" ? "checked" : "value"] = settings.agent[name] ?? fallback;
    }
    form.elements.async_compaction.checked = !!settings.agent.async_compaction;
    form.elements.max_parallel_tools.value = settings.agent.max_parallel_tools;
    form.elements.max_turns.value = settings.agent.max_turns ?? 0;
    form.elements.max_task_model_calls.value = settings.agent.max_task_model_calls ?? 0;
    form.elements.max_task_tokens.value = settings.agent.max_task_tokens ?? 0;
    if (form.elements.model_request_timeout_seconds)
      form.elements.model_request_timeout_seconds.value = settings.agent.model_request_timeout_seconds ?? 600;
    if (form.elements.recovery_retries) form.elements.recovery_retries.value = settings.agent.recovery_retries ?? 10;
    form.elements.max_parallel_subagents.value = settings.agent.max_parallel_subagents;
    form.elements.web_search.checked = settings.agent.web_search;
    form.elements.memory.checked = settings.agent.memory;
    form.elements.schedules.checked = settings.agent.schedules;
    form.elements.ca_pem_path.value = settings.transport?.ca_pem_path ?? "";
    const proxy = settings.transport?.proxy ?? {};
    form.elements.proxy_kind.value = proxy.kind ?? "none";
    form.elements.proxy_host.value = proxy.host ?? "";
    form.elements.proxy_port.value = proxy.port ?? 0;
    form.elements.proxy_user.value = proxy.user ?? "";
    form.elements.proxy_secret_ref.value = "";
    form.elements.proxy_clear_secret.checked = false;
    form.elements.proxy_bypass.value = (proxy.bypass ?? "").split(",").map(value => value.trim()).filter(Boolean).join("\n");
    validateProxy();
    renderProxyCredential(settings);
    baselineFingerprint = fingerprint();
    baselineValues = values();
    for (const [name, value] of Object.entries(retained)) {
      const field = form.elements[name];
      if (field.type === "checkbox") field.checked = value;
      else field.value = value;
    }
    // Assigning the accepted value and then a newer edit moves a text cursor.
    // Keep the active editor's selection and scroll when its text is retained.
    if (editing && document.activeElement === editing.field &&
        editing.field.value === editing.value) {
      if (typeof editing.start === "number")
        editing.field.setSelectionRange(editing.start, editing.end, editing.direction);
      editing.field.scrollTop = editing.top;
      editing.field.scrollLeft = editing.left;
    }
    syncPendingLink();
    restoreConfirm.hidden = true;
    validateInstructions();
    validateOutputLimits(form);
    validateProxy();
    // A later confirmed read may prove an earlier save already succeeded.
    // Clear its stale warning only if no local field remains unsaved.
    if (!busy && fingerprint() === baselineFingerprint) saveFailure = "";
    if (fingerprint() === baselineFingerprint && !busy && !saveFailure) renderStatus(settings);
    else markDirty();
    if (previewActive) previewAppearance();
    else applyAppearance(settings);
    setBusy(busy);
    const selectedLocale = previewActive ? form.elements.locale.value : settings.locale;
    localeReady = loadLocale(selectedLocale).then((applied) => {
      if (applied && snapshot === settings) {
        renderProxyCredential(settings);
        renderPowerStatus(settings);
        validateInstructions();
        if (fingerprint() === baselineFingerprint && !busy && !saveFailure) renderStatus(settings);
        else markDirty();
      }
    }).catch((error) => toast(errorMessage(error), "error"));
  }

  function markDirty(event) {
    if (event) saveFailure = "";
    const section = event?.target?.closest?.("[data-settings-panel]")?.dataset.settingsPanel;
    if (pages.usesPreferences(section)) lastEditedSection = section;
    if (previewActive) previewAppearance();
    const validInstructions = validateInstructions();
    const validOutput = validateOutputLimits(form);
    const validProxy = validateProxy();
    const validPower = validatePower();
    const dirty = Boolean(snapshot) && fingerprint() !== baselineFingerprint;
    syncPendingLink();
    applyButton.disabled = busy || !dirty;
    discardButton.disabled = busy || !dirty;
    feedbackText(!validInstructions
      ? !form.elements.reply_language_custom.validity.valid
        ? t("settings.replyLanguageInvalid") : t("settings.instructionsTooLong", {}, "自定义指令不能超过 8192 字节。")
      : !validOutput ? t("settings.outputRange")
      : !validProxy
        ? t("settings.proxyInvalid", {}, "代理地址、端口或用户名需要检查。")
      : !validPower
        ? t("settings.preventSleepUnavailable")
      : busy
        ? t("settings.saving", {}, "正在保存…")
      : saveFailure
        ? saveFailure
      : dirty
        ? t("settings.pending", {}, "有未保存的更改；有效输入会自动保存。")
        : t("settings.synced", {}, "配置与本地服务保持同步。"),
    validInstructions && validOutput && validProxy && validPower && !saveFailure ? "neutral" : "error");
    if (event) autosave.schedule();
  }
  form.addEventListener("input", markDirty);
  form.addEventListener("change", markDirty);
  function reportSettingsValidity() {
    const invalid = [...form.elements].find((field) =>
      field.willValidate && !field.validity.valid);
    if (!invalid) return true;
    // Native form validation cannot focus a field in a hidden settings panel.
    // Reveal its section before reporting that field, keeping every edit.
    const section = invalid.closest("[data-settings-panel]")?.dataset.settingsPanel;
    if (section && section !== selectedSection) navigation.openSettings(section);
    feedbackText(t("settings.invalidInput"), "error");
    invalid.focus();
    pages.keepFocusedFieldVisible();
    invalid.reportValidity();
    return false;
  }
  pendingLink.addEventListener("click", () => {
    navigation.openSettings(lastEditedSection);
    pages.focusNavigation();
  });
  form.elements.locale.addEventListener("change", async () => {
    try {
      const applied = await loadLocale(form.elements.locale.value);
      if (!applied) return;
      if (snapshot) renderStatus(snapshot);
      if (snapshot) renderProxyCredential(snapshot);
      if (snapshot) renderPowerStatus(snapshot);
      validateInstructions();
      markDirty();
    }
    catch (error) {
      form.elements.locale.value = currentLocale();
      markDirty();
      toast(errorMessage(error), "error");
    }
  });

  const autosave = createSettingsAutosave({
    capture() {
      if (!snapshot || busy || !restoreConfirm.hidden ||
          fingerprint() === baselineFingerprint || !validateInstructions() ||
          !validateProxy() || !validatePower() ||
          [...form.elements].some((field) => field.willValidate && !field.validity.valid))
        return null;
      return { patch: settingsPatch(form), etag: snapshot.etag, values: values() };
    },
    write: (submitted, options) => applySettings(submitted.patch, submitted.etag, options),
    onStart(submitted) {
      saveFailure = "";
      submittedValues = submitted.values;
      setBusy(true);
      feedbackText(t("settings.saving", {}, "正在保存…"));
    },
    onSettled(error) {
      saveFailure = "";
      const saveConflict = error?.status === 412 && error?.code !== "settings_confirmation_failed";
      if (saveConflict) saveFailure = t("settings.saveConflict", {},
        "设置已在其他窗口更新。你的修改仍保留，可点击保存重试。");
      else if (["settings_confirmation_failed", "settings_save_unconfirmed", "settings_save_unavailable"].includes(error?.code))
        saveFailure = errorMessage(error);
      else if (error?.name === "AbortError") {
        submittedValues = null;
        setBusy(false);
        markDirty();
        return;
      }
      else if (error) saveFailure = t("settings.saveFailed", { error: errorMessage(error) },
        `保存失败：${errorMessage(error)}。更改已保留，可点击保存重试。`);
      submittedValues = null;
      setBusy(false);
      syncPendingLink();
      if (error) feedbackText(saveFailure, "error");
      else if (fingerprint() !== baselineFingerprint) markDirty();
      else feedbackText(t("settings.saved", {}, "已保存"), "success");
      if (!error) void Promise.resolve(onApplied?.()).catch(() => {});
      if (saveConflict) {
        // A second window changed settings. Read its values once, rebase the
        // unsaved fields, and leave the retry to the user with a fresh ETag.
        setBusy(true);
        void loadSettings().then((loaded) => {
          setBusy(false);
          syncPendingLink();
          if (loaded.status === "ready" && fingerprint() === baselineFingerprint) {
            saveFailure = "";
            feedbackText(t("settings.saved", {}, "已保存"), "success");
          }
          else if (saveFailure) feedbackText(saveFailure, "error");
          else { markDirty(); autosave.schedule(); }
        });
      }
    },
  });
  form.addEventListener("compositionstart", () => autosave.composing(true));
  form.addEventListener("compositionend", () => autosave.composing(false));
  function saveNow() {
    if (!snapshot || busy || !reportSettingsValidity() || !validatePower()) return;
    void autosave.flush().then(() => focusAfterAction());
  }
  applyButton.addEventListener("click", saveNow);
  form.noValidate = true;
  form.addEventListener("submit", (event) => {
    event.preventDefault();
    saveNow();
  });

  discardButton.addEventListener("click", () => {
    autosave.cancel();
    saveFailure = "";
    if (snapshot) fill(snapshot, false);
    // fill() disables the clicked button; move focus before the browser blurs it.
    visibleFeedbackTarget()?.focus({ preventScroll: true });
  });
  function closeRestoreConfirm() {
    restoreConfirm.hidden = true;
    autosave.schedule();
    (restoreButton.disabled ? visibleFeedbackTarget() : restoreButton)
      ?.focus({ preventScroll: true });
  }
  restoreButton.addEventListener("click", () => {
    autosave.cancel();
    restoreConfirm.hidden = false;
    cancelRestoreButton.focus({ preventScroll: true });
  });
  cancelRestoreButton.addEventListener("click", closeRestoreConfirm);
  restoreConfirm.addEventListener("keydown", (event) => {
    if (event.key !== "Escape" || busy) return;
    event.preventDefault();
    closeRestoreConfirm();
  });
  confirmRestoreButton.addEventListener("click", async () => {
    if (!snapshot || busy) return;
    cancelRestoreButton.disabled = true;
    confirmRestoreButton.disabled = true;
    submittedValues = values();
    saveFailure = "";
    setBusy(true);
    let restored = false;
    try {
      await restoreSettings(snapshot.etag, { signal: lifetime.signal });
      restored = true;
      restoreConfirm.hidden = true;
      feedbackText(t("settings.restored", {}, "已恢复默认设置。"), "success");
      toast(t("settings.restoreToast", {}, "已恢复默认设置"));
      onApplied?.();
    } catch (error) {
      if (error?.name === "AbortError") return;
      if (error?.code === "settings_confirmation_failed") {
        restoreConfirm.hidden = true;
        saveFailure = errorMessage(error);
      }
      feedbackText(errorMessage(error), "error");
    } finally {
      if (!lifetime.signal.aborted) {
        busy = false;
        submittedValues = null;
        setBusy(false);
        cancelRestoreButton.disabled = false;
        confirmRestoreButton.disabled = false;
        focusAfterAction(
          restoreConfirm.hidden ? feedback : confirmRestoreButton);
        if (restored) autosave.schedule();
      }
    }
  });

  const unsubscribe = store.subscribe((state) => {
    if (state.status === "loading" && !state.data) {
      writeUiText(revision, uiMessage("settings.loading", {}, "正在读取当前配置…"));
      return;
    }
    if (state.status === "error") {
      // The write handler knows whether this was a failed save or only a
      // failed confirmation read, and publishes its final result once.
      if (!busy) feedbackText(errorMessage(state.error), "error");
      return;
    }
    if (state.status === "ready" && state.data) fill(state.data);
  });

  return Object.freeze({
    localeReady() { return localeReady; },
    hasPendingChanges() {
      return busy || (Boolean(snapshot) && fingerprint() !== baselineFingerprint);
    },
    setActive(value) {
      const next = Boolean(value);
      if (previewActive === next) return;
      previewActive = next;
      if (!snapshot) return;
      if (!next) {
        applyAppearance(snapshot);
        localeReady = loadLocale(snapshot.locale)
          .catch((error) => toast(errorMessage(error), "error"));
        return;
      }
      previewAppearance();
      const selectedLocale = form.elements.locale.value;
      localeReady = loadLocale(selectedLocale).then((applied) => {
        if (!applied || !previewActive || form.elements.locale.value !== selectedLocale) return;
        renderProxyCredential(snapshot);
        renderPowerStatus(snapshot);
        validateInstructions();
        if (fingerprint() === baselineFingerprint && !busy && !saveFailure) renderStatus(snapshot);
        else markDirty();
      }).catch((error) => toast(errorMessage(error), "error"));
    },
    selectSection(section) {
      selectedSection = pages.selectSection(section);
      browserUse?.selectSection(selectedSection);
      syncPendingLink();
      return selectedSection;
    },
    destroy() {
      lifetime.abort();
      browserUse?.destroy();
      autosave.destroy();
      unsubscribe();
      pages.destroy();
    },
  });
}

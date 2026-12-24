addEventListener("load", async () => {
  let step = "load";
  const find = sel => document.querySelector("#service-panel " + sel);
  const action = value => find('[data-action="' + value + '"]');
  async function wait(label, fn) {
    step = label;
    for (let i = 0; i < 100; i++) {
      if (fn()) return;
      await new Promise(resolve => setTimeout(resolve, 50));
    }
    throw Error(label);
  }
  const result = document.createElement("pre");
  try {
    // The submit button depends on two independent catalogs. Exercise
    // model removal only after the initial Agent selection is available.
    await wait("catalog", () => action("create_app")?.elements.model_id.value &&
      action("create_app").elements.agent_id.value === "mdo.default");
    const form = action("create_app");
    form.parentNode.open = true;
    form.elements.name.value = "Service UI";
    step = "same locale must preserve pending input";
    const { currentLocale, loadLocale } = await import("/js/i18n.js");
    await loadLocale(currentLocale());
    if (!form.isConnected || form.elements.name.value !== "Service UI") throw Error();
    form.elements.name.dispatchEvent(new Event("input", { bubbles: true }));
    const originalLocale = currentLocale();
    await loadLocale(originalLocale === "zh-CN" ? "en-US" : "zh-CN");
    await loadLocale(originalLocale);
    if (!form.isConnected || form.elements.name.value !== "Service UI") throw Error();
    step = "model catalog and layout";
    const { modelsStore } = await import("/js/state/catalogs.js");
    const catalog = modelsStore.get().data;
    const model = form.elements.model_id, save = form.querySelector('[type="submit"]');
    const rect = el => el.getBoundingClientRect();
    const setModels = models => modelsStore.setData({ ...catalog, login_state: "ready", models });
    setModels([]);
    if (!model.disabled || !save.disabled || model.value || !model.selectedOptions[0]?.textContent ||
        !model.parentElement.querySelector("small").textContent) throw Error();
    if (rect(model).width < form.clientWidth - 1 || rect(model).top <= rect(form.elements.project_id).bottom ||
        rect(form.elements.max_active).top <= rect(model).bottom || form.scrollWidth > form.clientWidth + 1) throw Error();
    const limits = ["max_active", "max_pending", "requests_per_minute"].map(name => rect(form.elements[name]).top);
    if (new Set(limits).size !== (form.clientWidth < 500 ? 3 : 1)) throw Error();
    setModels(catalog.models);
    if (model.disabled || !model.value || save.disabled || form.elements.name.value !== "Service UI") throw Error();
    step = "choose default and additional Agents";
    form.elements.agent_id.value = "agent.reviewer";
    form.elements.agent_id.dispatchEvent(new Event("change"));
    form.querySelector('[name=extra_agent][value="agent.fixer"]').click();
    const execute = el => el.querySelector('[name=scope][value=execute]');
    if (execute(form).checked || !form.querySelector(".service-execute-warning").hidden) throw Error();
    step = "baseline preference";
    const capture = form.elements.capture_git_baseline;
    if (!capture.checked || capture.disabled) throw Error();
    capture.click();
    execute(form).click();
    if (!capture.checked || !capture.disabled || form.querySelector(".service-execute-warning").hidden ||
        form.scrollWidth > form.clientWidth + 1) throw Error();
    execute(form).click();
    if (capture.checked || capture.disabled) throw Error();
    form.requestSubmit();
    await wait("create", () => action("issue_key"));
    const chat = action("update_app");
    chat.parentNode.open = true;
    if (chat.elements.capture_git_baseline.checked || action("issue_key").elements.capture_git_baseline) throw Error();
    execute(chat).click();
    chat.requestSubmit();
    await wait("execution baseline", () => !chat.isConnected && action("update_app")?.elements.capture_git_baseline.disabled);
    step = "unavailable saved model";
    const settings = action("update_app");
    if (!settings.elements.capture_git_baseline.checked) throw Error();
    if (settings.elements.agent_id.value !== "agent.reviewer" ||
        !settings.querySelector('[name=extra_agent][value="agent.fixer"]').checked) throw Error();
    const original = settings.elements.model_id.value;
    setModels([{ id: "another-model", name: "Long model title ".repeat(20) }]);
    if (!original || settings.elements.model_id.value || !settings.querySelector('[type="submit"]').disabled) throw Error();
    modelsStore.setData(catalog);
    if (settings.elements.model_id.value !== original || settings.querySelector('[type="submit"]').disabled) throw Error();
    const issue = action("issue_key");
    issue.parentNode.open = true;
    issue.elements.name.value = "Automation";
    if (execute(issue).checked) throw Error();
    execute(issue).click();
    // Leave an administrative POST unresolved. Only the fixture's deadline
    // runs faster. The form must unlock without a second credential request.
    const realFetch = window.fetch, realTimer = window.setTimeout;
    let attempts = 0, aborted = false;
    try {
      window.fetch = (path, options) => {
        if (!String(path).endsWith("/connector/service") || options.method !== "POST" ||
            JSON.parse(options.body).action !== "issue_key") return realFetch(path, options);
        attempts++;
        options.signal?.addEventListener("abort", () => { aborted = true; });
        return new Promise(() => {});
      };
      window.setTimeout = (fn, ms, ...args) => realTimer(fn, ms === 30000 ? 100 : ms, ...args);
      issue.requestSubmit();
      await wait("bounded credential issue", () => find("[role=status] p"));
      if (attempts !== 1 || !aborted || issue.closest("[inert]") || !issue.isConnected) throw Error();
    } finally {
      window.fetch = realFetch; window.setTimeout = realTimer;
    }
    issue.requestSubmit();
    await wait("issue", () => action("dismiss"));
    const secret = find("[role=status] code").textContent;
    step = "one-time";
    if (secret.length !== 101) throw Error();
    action("refresh").click();
    await loadLocale(currentLocale());
    if (find("[role=status] code")?.textContent !== secret) throw Error();
    action("dismiss").click();
    if (document.body.textContent.includes(secret)) throw Error();
    action("rotate").click();
    const overlap = find('[name="overlap"]');
    if (overlap.value !== "0" || !overlap.checkValidity()) throw Error();
    overlap.value = "10081";
    if (overlap.checkValidity()) throw Error();
    overlap.value = "0";
    action("confirm").click();
    await wait("rotate", () => action("dismiss"));
    if (find("[role=status] code").textContent === secret) throw Error();
    location.hash = "#/settings/remote";
    await wait("hidden", () => !find("code"));
    location.hash = "#/settings/service";
    await wait("return", () => action("revoke"));
    if (find("[role=status] code")) throw Error();
    action("revoke").click();
    const revokeWarning = action("confirm").parentNode.querySelector("small").textContent;
    if (!revokeWarning || action("confirm").textContent === revokeWarning) throw Error();
    action("confirm").click();
    await wait("revoke", () => !action("revoke") && !action("confirm") && action("configure") && !action("configure").closest("[inert]"));
    const config = action("configure");
    config.elements.port.value = __TEST_PORT__;
    config.elements.enabled.checked = true;
    config.requestSubmit();
    await wait("enable", () => find(".service-online"));
    await wait("review", () => find(".service-operator small"));
    action("stopAll").click();
    action("confirm").click();
    await wait("stop report", () => find("[role=status] p") && !action("confirm") && action("stopAll"));
    const hook = action("webhook");
    hook.closest("details").open = true;
    hook.elements.url.value = "https://example.org/test";
    hook.elements.confirm.checked = true;
    hook.requestSubmit();
    await wait("hook signing key", () => find("[role=status] code")?.textContent.length === 64);
    action("dismiss").click();
    const remove = action("webhook");
    remove.closest("details").open = true;
    await wait("hook list", () => remove.closest("details").querySelector(".service-operator button"));
    remove.elements.url.value = "";
    remove.elements.confirm.checked = true;
    remove.requestSubmit();
    await wait("remove hook", () => !remove.isConnected && !action("webhook").elements.url.value);
    step = "layout";
    find(".service-sharing").parentElement.open = true;
    await wait("share editor", () => action("share")?.elements.session_id.options.length > 1);
    const share = action("share");
    share.elements.session_id.selectedIndex = 1;
    const local = share.elements.session_id.value;
    share.elements.confirm.checked = true;
    share.requestSubmit();
    await wait("share granted", () => action("takeover"));
    action("openSession").click();
    await wait("open original", () => location.hash === "#/projects/default/sessions/" + local && !find("form"));
    location.hash = "#/settings/service";
    await wait("return from session", () => find(".service-sharing"));
    find(".service-sharing").parentElement.open = true;
    await wait("reopen grants", () => action("takeover"));
    action("takeover").click();
    if (action("confirm").parentNode.textContent.includes(revokeWarning)) throw Error();
    action("confirm").click();
    await wait("takeover", () => action("handback"));
    action("handback").click(); action("confirm").click();
    await wait("handback", () => action("takeover"));
    action("unshare").click(); action("confirm").click();
    await wait("unshared", () => !action("unshare") && action("share") && !action("confirm"));
    const log = find(".service-audit");
    log.parentElement.open = true;
    await wait("audit", () => log.textContent.includes("unshare") && log.textContent.includes("revoke_key"));
    if (log.textContent.includes(secret)) throw Error();
    log.parentElement.querySelector("input[type=checkbox]").click();
    await wait("errors only", () => log.querySelector("p") && !log.textContent.includes("unshare"));
    const panel = document.querySelector("#service-panel");
    if (!panel.clientWidth || panel.scrollWidth > panel.clientWidth + 1) throw Error();
    result.textContent = JSON.stringify({ passed: true, width: panel.clientWidth });
  } catch {
    document.querySelector("#service-panel [role=status] article")?.remove();
    result.textContent = JSON.stringify({ passed: false, step, error: Boolean(find("[role=status] p")),
      alert: find("[role=status] p")?.textContent, valid:action("configure")?.checkValidity(), enabled: action("configure")?.elements.enabled.checked, port:action("configure")?.elements.port.value, panel: Boolean(find("h2")), path: location.hash, text: find("form")?.dataset.action });
  }
  result.id = "result";
  result.hidden = true;
  document.body.append(result);
});

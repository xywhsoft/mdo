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
    await wait("catalog", () => action("create_app")?.elements.model_id.value);
    const form = action("create_app");
    form.parentNode.open = true;
    form.elements.name.value = "Service UI";
    form.requestSubmit();
    await wait("create", () => action("issue_key"));
    const issue = action("issue_key");
    issue.parentNode.open = true;
    issue.elements.name.value = "Automation";
    issue.requestSubmit();
    await wait("issue", () => action("dismiss"));
    const secret = find("[role=status] code").textContent;
    step = "one-time";
    if (secret.length !== 101) throw Error();
    action("dismiss").click();
    if (document.body.textContent.includes(secret)) throw Error();
    action("rotate").click();
    action("confirm").click();
    await wait("rotate", () => action("dismiss"));
    if (find("[role=status] code").textContent === secret) throw Error();
    location.hash = "#/settings/remote";
    await wait("hidden", () => !find("code"));
    location.hash = "#/settings/service";
    await wait("return", () => action("revoke"));
    if (find("[role=status] code")) throw Error();
    action("revoke").click(); action("confirm").click();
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
    share.elements.confirm.checked = true;
    share.requestSubmit();
    await wait("share granted", () => action("takeover"));
    action("takeover").click(); action("confirm").click();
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

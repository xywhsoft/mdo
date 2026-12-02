import { element, errorMessage } from "../../utils/dom.js";
import { copyText } from "../../utils/clipboard.js";
import { createApplicationClient } from "../../api/application.js";
import { isRemoteTarget } from "../../api/target.js";
import { createSession } from "../../state/sessions.js";
import { loadModels } from "../../state/catalogs.js";
import { navigation } from "../../state/navigation.js";

// The native manager owns paths, credentials and process identity. This view
// submits deployment parameters, never command lines or saved loopback URLs.
export function createLocalModelDeployments({ tr, bytes, button, layer, field, toggle, call, load, snapshot, current }) {
  const numberFields = ["context_tokens", "max_output_tokens", "output_tokens", "parallel", "gpu_layers", "threads", "idle_seconds"];
  const switches = ["auto_start", "auto_start_on_use", "allow_uncertain_resources"];
  let pending = 0;
  function wrapped(run) { return async () => { const valid = current(); pending++; try { await run(valid); } finally { pending--; } }; }
  async function command(body, valid) { const data = await call(body); if (!valid()) return null; await loadModels(); if (valid()) await load(); return data; }
  async function chat(row, valid) {
    await loadModels();
    if (!valid()) return;
    const session = await createSession({ project_id: navigation.workspace().projectId || "default",
      model_id: "local-model." + row.id, title: row.name });
    if (valid()) navigation.select(session.project_id, session.id);
  }
  function startAndVerify(row) {
    const view = layer(tr("startVerify"));
    const status = element("p", { text: tr("service.starting"), attrs: { role: "status", "aria-live": "polite" } });
    const validTarget = current(), valid = () => validTarget() && !view.signal.aborted;
    let needsApproval = false;
    const tryAgain = button("retry", run), continueChat = button("chat", async () => {
      continueChat.disabled = true;
      try { await chat(row, valid); if (valid()) view.dispose(); }
      catch (e) { if (valid()) status.textContent = errorMessage(e); }
      finally { continueChat.disabled = false; }
    });
    tryAgain.hidden = continueChat.hidden = true;
    view.body.append(status);
    view.footer.append(button("close", () => view.close()), tryAgain, continueChat);
    void run();
    async function run() {
      if (!valid() || tryAgain.disabled) return;
      tryAgain.disabled = true; tryAgain.hidden = true;
      status.textContent = tr("service.starting");
      let watching = true;
      const progress = async () => {
        while (valid() && watching) {
          try {
            const state = (await load({ lifecycle: true, signal: view.signal }))?.deployments?.[row.id];
            if (valid() && watching && state)
              status.textContent = tr(state.service_state === "ready" ? "verifying" : `service.${state.service_state}`);
          } catch { /* The command reports an actionable error. */ }
          await new Promise(resolve => setTimeout(resolve, 750));
        }
      };
      void progress();
      try {
        const result = await call({ action: "start_verify", id: row.id, allow_unknown: needsApproval }, view.signal);
        watching = false;
        if (!valid()) return;
        status.textContent = result.verified ? tr(result.tools ? "verifiedTools" : "verifiedReply") :
          result.error || tr("unverified");
        continueChat.hidden = !(result.verified || result.reply);
        tryAgain.hidden = result.verified;
        void load();
      } catch (e) {
        if (valid()) {
          needsApproval = e.code === "local_model_resource_approval";
          status.textContent = needsApproval ? tr("resourceAttemptNotice") : errorMessage(e);
          tryAgain.hidden = false;
        }
      } finally {
        watching = false; tryAgain.disabled = false;
        tryAgain.textContent = tr(needsApproval ? "tryStart" : "retry");
      }
    }
  }
  function presentation(row) {
    const actions = [];
    const running = ["starting", "loading", "ready", "stopping"].includes(row.service_state);
    const proof = row.verification?.fingerprint === row.fingerprint ? row.verification : null;
    const act = (key, body) => button(key, wrapped(async valid => { try { await command(body, valid); } catch (e) { if (valid()) showError(e); } }));
    let primary, configure;
    if (running) {
      primary = act("stop", { action: "stop", id: row.id });
      actions.push(button("forceStop", () => confirm("forceStopNotice", { action: "stop", id: row.id, force: true })));
    } else {
      primary = button("startVerify", () => startAndVerify(row));
      configure = button("configure", () => edit(row.installation, row));
      actions.push(button("duplicate", () => edit(row.installation, row, true)));
      if (snapshot().installations[row.installation]?.recipe_ref) actions.push(button("switchVersion", () => switchVersion(row)));
      if (row.can_rollback) actions.push(button("rollback", () => confirm("rollbackNotice", { action: "deployment_rollback", id: row.id, deployment_revision: row.revision })));
      actions.push(button("deleteDeployment", () => confirm("deleteDeploymentNotice", { action: "deployment_delete", id: row.id, deployment_revision: row.revision })));
    }
    if (row.service_state === "ready") {
      configure = button("connection", () => web(row));
      actions.unshift(button("chat", wrapped(async valid => {
        try { await chat(row, valid); }
        catch (e) { if (valid()) showError(e); }
      })), button("verify", wrapped(async valid => { const view = layer(tr("verify")), text = element("p", { text: tr("verifying"), attrs: { role: "status" } }); view.body.append(text); view.update({ beforeClose: () => !text.dataset.busy }); text.dataset.busy = "1";
        try { const result = await command({ action: "verify", id: row.id }, valid); if (valid() && result) text.textContent = result.verified ? tr(result.tools ? "verifiedTools" : "verifiedReply") : result.error || tr("unverified"); }
        catch (e) { if (valid()) text.textContent = errorMessage(e); } finally { delete text.dataset.busy; } })));
    }
    actions.push(button("logs", () => logs(row)));
    return {
      primary, configure, actions,
      badge: { text: tr(`service.${row.service_state}`), tone: row.service_state === "failed" ? "error" : "" },
      runtime: `${row.runtime.engine} ${row.runtime.build} · ${row.runtime.backend}`,
      verification: proof?.reply ? tr(proof.tools ? "verifiedTools" : "verifiedReply") : tr("unverified"),
    };
  }
  function switchVersion(row) {
    const installed = snapshot().installations, ref = installed[row.installation]?.recipe_ref;
    const choices = Object.values(installed).filter(j => j.state === "installed" && j.id !== row.installation && j.recipe_ref === ref);
    const view = layer(tr("switchVersion")), text = element("p", { text:tr(choices.length ? "switchNotice" : "noAlternative"), attrs:{role:"status"} }); view.body.append(text); if (!choices.length) return;
    const select = element("select", { attrs:{"aria-label":tr("switchVersion")} }); for (const j of choices) select.append(element("option", { text:`${j.name} · ${j.profile_id} · ${j.recipe_version_id}`, attrs:{value:j.id} })); view.body.append(select); let busy = false; view.update({ beforeClose: () => !busy });
    const save = button("confirm", wrapped(async valid => { if (busy) return; busy = true; save.disabled = true; try { await command({ action:"deployment_switch", id:row.id, deployment_revision:row.revision, installation:select.value, name:row.name }, valid); if (valid()) view.dispose(); } catch(e) { if (valid()) text.textContent = errorMessage(e); } finally { busy = false; save.disabled = false; } })); view.footer.append(button("cancel", () => view.close()), save);
  }
  function showError(e) { const view = layer(tr("operationFailed")); view.body.append(element("p", { className: "extension-error", text: errorMessage(e) })); }
  function confirm(key, body) {
    const view = layer(tr(key)), text = element("p", { text: tr(key), attrs: { role: "status" } }); view.body.append(text); let busy = false; view.update({ beforeClose: () => !busy });
    const save = button("confirm", wrapped(async valid => { if (busy) return; busy = true; save.disabled = true; try { await command(body, valid); if (valid()) view.dispose(); } catch (e) { if (valid()) text.textContent = errorMessage(e); } finally { busy = false; save.disabled = false; } })); view.footer.append(button("cancel", () => view.close()), save);
  }
  async function edit(installation, previous, duplicate = false) {
    const valid = current(), view = layer(tr(previous && !duplicate ? "configure" : "createDeployment")), status = element("p", { attrs: { role: "status" }, text: tr("loading") }); view.body.append(status); let busy = true; view.update({ beforeClose: () => !busy });
    try {
      const options = await call({ action: "deployment_options", installation }); if (!valid()) return;
      const config = previous?.config || options.config, form = element("form", { className: "extension-settings-form local-model-config" }), name = field(form, "name", previous?.name || snapshot().installations[installation]?.name || ""); name.required = true;
      let runtime, backend;
      if (options.imported) {
        const label = element("label", { className: "extension-field" }); runtime = element("select", { attrs: { name: "runtime_ref" } });
        for (const row of options.runtimes || []) if (row.installation?.version_id && row.id?.startsWith("external-tool:")) runtime.append(element("option", { text: `${row.name || row.id} · ${row.version || ""}`, attrs: { value: row.id } }));
        if (previous) runtime.value = previous.runtime.ref;
        label.append(element("span", { text: tr("runtime") }), runtime); form.append(label);
        backend = choice(form, "backend", options.backends || ["cpu", "vulkan", "cuda", "metal"], previous?.runtime.backend || "cpu");
        form.append(element("p", { text: tr("importRuntimeNotice") }));
      }
      const controls = {};
      for (const key of numberFields) { const input = controls[key] = field(form, key, String(config[key])); input.type = "number"; input.required = true; input.step = "1"; input.min = key === "gpu_layers" ? "-1" : key === "context_tokens" ? "512" : ["threads", "idle_seconds"].includes(key) ? "0" : "1"; input.max = String(({ context_tokens:1048576, max_output_tokens:1048575, output_tokens:1048575, parallel:64, gpu_layers:100000, threads:256, idle_seconds:604800 })[key]); }
      controls.reasoning_mode = choice(form, "reasoning_mode", ["default", "off", "on"], config.reasoning_mode);
      for (const key of switches) controls[key] = toggle(form, key, !!config[key]);
      const tools = toggle(form, "toolsCapability", (previous?.capabilities || options.capabilities || []).includes("tools"));
      form.append(element("p", { text: tr("configNotice") })); view.body.append(form);
      const estimate = element("p", { attrs: { role: "status" } });
      view.body.append(estimate, element("p", { text: tr("estimateNotice") }));
      function readConfig() {
        const effective = { ...config };
        for (const key of numberFields) effective[key] = Number(controls[key].value);
        for (const key of switches) effective[key] = controls[key].checked;
        effective.reasoning_mode = controls.reasoning_mode.value;
        return effective;
      }
      let estimateTimer, estimateRequest;
      function scheduleEstimate() {
        clearTimeout(estimateTimer); estimateRequest?.abort();
        estimateTimer = setTimeout(async () => {
          if (view.signal.aborted || !valid()) return;
          const request = estimateRequest = new AbortController();
          try {
            const data = await call({ action:"estimate", installation, config:readConfig(),
              backend:backend?.value || previous?.runtime.backend || options.backend || "cpu" }, request.signal);
            if (valid() && !request.signal.aborted) estimate.textContent =
              `${tr("estimate")} · ${tr("ram")} ${bytes(data.ram_bytes)} · ${tr("vram")} ${bytes(data.vram_bytes)}`;
          } catch { if (!request.signal.aborted) estimate.textContent = ""; }
        }, 220);
      }
      view.signal.addEventListener("abort", () => { clearTimeout(estimateTimer); estimateRequest?.abort(); }, { once:true });
      form.addEventListener("input", scheduleEstimate); form.addEventListener("change", scheduleEstimate);
      scheduleEstimate();
      const save = button("confirm", wrapped(async stillValid => {
        if (busy || !form.reportValidity()) return; busy = true; save.disabled = true; form.inert = true; status.textContent = tr("saving");
        try { const effective = readConfig();
          const capabilities = (previous?.capabilities || options.capabilities || ["text"]).filter(c => c !== "tools"); if (tools.checked) capabilities.push("tools");
          const body = { action: previous && !duplicate ? "deployment_update" : "deployment_create", name: name.value.trim(), config: effective, capabilities };
          if (runtime && !runtime.value) throw Error(tr("noCompatibleRuntime"));
          if (runtime) Object.assign(body, { runtime_ref:runtime.value, backend:backend.value });
          if (previous && !duplicate) Object.assign(body, { id: previous.id, deployment_revision: previous.revision }); else Object.assign(body, { installation });
          await command(body, stillValid); if (stillValid()) view.dispose();
        } catch (e) { if (stillValid()) status.textContent = errorMessage(e); } finally { busy = false; save.disabled = false; form.inert = false; }
      })); form.addEventListener("submit", e => { e.preventDefault(); save.click(); }); view.footer.append(button("cancel", () => view.close()), save); status.textContent = "";
    } catch (e) { if (valid()) status.textContent = errorMessage(e); } finally { busy = false; }
  }
  function choice(form, key, values, value) { const label = element("label", { className: "extension-field" }), select = element("select", { attrs: { name:key } }); for (const v of values) select.append(element("option", { text: tr(`${key}.${v}`), attrs: { value:v } })); select.value = value; label.append(element("span", { text: tr(key) }), select); form.append(label); return select; }
  async function logs(row) { const valid = current(), view = layer(tr("logs")), text = element("pre", { className: "local-model-requirements" }); view.body.append(text); const refresh = button("refresh", async () => { try { const data = await call({ action:"logs", id:row.id }); if (valid()) text.textContent = data.text || tr("noLogs"); } catch(e) { if (valid()) text.textContent = errorMessage(e); } }); view.footer.append(refresh); refresh.click(); }
  async function web(row) {
    let access, key; const target = current(), view = layer(tr("connection"), () => { if (key) key.value = ""; access = null; });
    const valid = () => target() && !view.signal.aborted;
    const status = element("p", { text: tr(isRemoteTarget() ? "remoteConnectionNotice" : "connectionNotice"), attrs: { role:"status" } }); view.body.append(status);
    async function checkConnection() {
      if (!valid() || !access) return false;
      const latest = (await load({ lifecycle:true, signal:view.signal })).deployments?.[row.id];
      if (!valid() || !access) return false;
      if (latest?.service_state === "ready" && latest.web_url === access.url &&
          (!access.started_at || latest.started_at === access.started_at)) return true;
      if (key) key.value = "";
      access = null; status.textContent = tr("connectionChanged");
      for (const control of view.element.querySelectorAll(".local-model-connection-row input, .local-model-connection-row button, .local-model-open-web")) {
        control.disabled = true;
        if (control instanceof HTMLInputElement) control.value = "";
      }
      return false;
    }
    try { access = await call({ action:"web_access", id:row.id }, view.signal); if (!valid()) return;
      if (!/^http:\/\/127\.0\.0\.1:[1-9][0-9]{0,4}$/.test(access.url)) throw Error(tr("operationFailed"));
      const form = element("div", { className:"extension-settings-form" });
      for (const [label, value] of [["webAddress", access.url], ["apiAddress", access.api_base || access.url + "/v1"], ["apiModel", access.model], ["temporaryKey", access.key]]) {
        if (!value) continue;
        const line = element("div", { className:"local-model-connection-row" });
        const input = field(line, label, value);
        input.readOnly = true; input.spellcheck = false;
        if (label === "temporaryKey") { key = input; key.type = "password"; key.autocomplete = "off"; }
        line.append(button(label === "temporaryKey" ? "copyKey" : "copyValue", async () => {
          if (!valid()) return;
          try { if (await checkConnection()) { await copyText(input.value); if (valid()) status.textContent = tr(label === "temporaryKey" ? "keyCopied" : "valueCopied"); } }
          catch (e) { if (valid()) status.textContent = errorMessage(e); }
        }));
        form.append(line);
      }
      view.body.append(form);
      const open = button(isRemoteTarget() ? "openTargetWeb" : "openWeb", async () => { try { if (await checkConnection()) await createApplicationClient().call("system.open", { target:access.url }); } catch(e) { if (valid()) status.textContent = errorMessage(e); } });
      open.classList.add("local-model-open-web");
      view.footer.append(open);
    } catch(e) { if (valid()) status.textContent = errorMessage(e); }
  }
  return { presentation, edit, startAndVerify, hasPendingChanges: () => pending > 0 };
}

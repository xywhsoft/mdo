import { sharingPanel } from "./service-sharing.js";
import { t, currentLocale, subscribeLocale } from "../../i18n.js";
import { createRequestRecovery } from "../../api/request-recovery.js";

const admin = "/connector/service";
const tr = key => t("service." + key);
const scopes = ["read", "submit", "answer", "cancel", "files", "execute"];
function node(tag, ...children) {
  const el = document.createElement(tag);
  el.append(...children);
  return el;
}
function group(className, ...nodes) {
  const result = node("div", ...nodes);
  result.className = className;
  return result;
}
const row = (...nodes) => group("service-row", ...nodes);
function button(key, action) {
  const el = node("button", tr(key));
  el.dataset.action = key;
  el.type = action ? "button" : "submit";
  el.className = action ? "secondary-button" : "primary-button";
  if (action) el.onclick = action;
  return el;
}
function webhookPanel(app, api, state, current, save) {
  const panel = editor("webhook", "webhook", form => {
    form.append(node("small", tr("hookHint")));
    const url = field(form, "hookUrl", "url", app.webhook_url || "", "url");
    url.maxLength = 768;
    url.placeholder = "https://example.com/hooks/mdo";
    url.required = false;
    field(form, "hookLocal", "allow_loopback", false, "checkbox");
    field(form, "hookEnv", "environment", false, "checkbox");
    form.append(node("small", "MDO_WEBHOOK_" + app.id));
    field(form, "hookConfirm", "confirm", false, "checkbox").required = true;
  }, (action, fields) => save(action, { app_id: app.id, url: fields.url.trim(),
    environment: !!fields.environment, allow_loopback: !!fields.allow_loopback, confirm: !!fields.confirm }));
  const box = node("div");
  box.className = "service-operator";
  panel.append(box);
  const alive = () => current() && panel.isConnected;
  const send = (action, extra) => api.post(admin, { revision: state.revision, app_id: app.id, action, ...extra });
  async function refresh(run_id) {
    if (box.inert || !alive()) return;
    box.inert = true;
    try {
      if (run_id) await send("redeliver", { run_id, confirm: true });
      if (!alive()) return;
      const { data } = await send("deliveries");
      if (!alive()) return;
      box.replaceChildren(button("refresh", () => refresh()));
      let shown = 0;
      function more() {
        for (const item of data.items.slice(shown, shown + 30)) {
          const label = [item.state, item.http_status, tr("attempts") + " " + item.attempts].filter(Boolean).join(" · ");
          const line = row(node("div", label, node("small", item.run_id)));
          if (app.webhook_id === item.webhook_id && ["failed", "delivered"].includes(item.state)) {
            const controls = row();
            const reset = () => controls.replaceChildren(button("retryDelivery", () => controls.replaceChildren(
              node("small", tr("retryDelivery")), button("confirm", () => refresh(item.run_id)), button("abort", reset))));
            reset();
            line.append(controls);
          }
          box.append(line);
          shown++;
        }
        if (shown < data.items.length) {
          const next = button("more", () => { next.remove(); more(); });
          box.append(next);
        }
      }
      more();
    } catch {
      if (alive()) box.replaceChildren(node("small", tr("error")), button("refresh", () => refresh()));
    } finally {
      if (alive()) box.inert = false;
    }
  }
  panel.ontoggle = () => { if (panel.open && app.webhook_id) refresh(); };
  return panel;
}

function operatorPanel(app, api, state, current, open) {
  const list = node("div");
  list.className = "service-operator";
  const panel = node("details", node("summary", tr("operator")), list);
  const alive = () => panel.isConnected && current();
  const send = (action, fields) => api.post(admin, { revision: state.revision, app_id: app.id, action, ...fields });
  async function refresh(action, run_id) {
    if (!alive() || list.inert) return;
    list.inert = true;
    try {
      if (action) await send(action, { run_id, confirm: true });
      if (!alive()) return;
      const { data } = await send("pending");
      if (!alive()) return;
      list.replaceChildren(button("refresh", () => refresh()));
      if (!data.items.length) list.append(node("small", tr("idle")));
      for (const job of data.items) {
        const controls = row();
        const confirm = action => controls.replaceChildren(
          node("small", tr(action === "resume_job" ? "resumeJob" : "stopJob")),
          button("confirm", () => refresh(action, job.run_id)), button("abort", reset));
        function reset() {
          controls.replaceChildren();
          if (job.suspended && app.enabled && state.listening)
            controls.append(button("resumeJob", () => confirm("resume_job")));
          if (job.reason !== "result_storage") controls.append(button("stopJob", () => confirm("stop_job")));
        }
        reset();
        list.append(row(node("div", node("strong", job.status), node("small", job.run_id),
          node("small", job.reason || "")), controls));
      }
    } catch {
      if (alive()) list.replaceChildren(node("small", tr("error")), button("refresh", () => refresh()));
    } finally {
      if (alive()) list.inert = false;
    }
  }
  panel.ontoggle = () => { if (panel.open) refresh(); };
  panel.open = open;
  return panel;
}

function auditPanel(app, api, revision, current) {
  const panel = node("details", node("summary", tr("audit")));
  const log = node("div");
  log.className = "service-audit";
  const errors = node("input"), id = node("input");
  errors.type = "checkbox";
  id.type = "search";
  id.placeholder = tr("runFilter");
  id.setAttribute("aria-label", id.placeholder);
  id.maxLength = 32;
  const controls = row(id, node("label", errors, tr("errorsOnly")), button("refresh", refresh));
  panel.append(controls, log);
  const alive = () => current() && panel.isConnected;
  async function refresh() {
    if (!alive() || controls.inert) return;
    controls.inert = true;
    try {
      const { data } = await api.post(admin, { revision, app_id: app.id, action: "audit",
        errors_only: errors.checked, run_id: id.value.trim() || undefined });
      if (!alive()) return;
      log.replaceChildren(node("small", tr("auditTotals") + " " +
        [data.unauthorized, data.throttled, data.write_failures].join(" / ")));
      if (!data.items.length) log.append(node("p", tr("noEvents")));
      for (const item of data.items) {
        const when = new Date(item.at / 1000).toLocaleString();
        const ref = item.run_id || item.session_id || item.request_id || item.key_id;
        const summary = [when, item.action, item.state || item.status, item.code,
          item.elapsed_us && Math.round(item.elapsed_us / 1000) + " ms"].filter(Boolean).join(" · ");
        log.append(node("div", summary, node("small", ref || "")));
      }
    } catch {
      if (alive()) log.replaceChildren(node("p", tr("error")));
    } finally {
      if (alive()) controls.inert = false;
    }
  }
  errors.onchange = refresh;
  id.onkeydown = e => { if (e.key === "Enter") refresh(); };
  panel.ontoggle = () => { if (panel.open) refresh(); };
  return panel;
}
function labelled(form, label, input) {
  const check = input.type === "checkbox";
  const wrapper = check ? node("label", input, tr(label)) : node("label", tr(label), input);
  wrapper.className = check ? "service-check" : "service-field";
  form.append(wrapper);
  return input;
}
function field(form, label, name, value, type = "text", max) {
  const input = node("input");
  input.name = name;
  input.type = type;
  input.autocomplete = "off";
  input.required = type !== "checkbox" && type !== "datetime-local";
  if (type === "checkbox") input.checked = value;
  else input.value = value;
  if (type === "number") { input.min = 1; input.max = max; }
  if (type === "text") input.maxLength = 96;
  return labelled(form, label, input);
}
function select(form, label, name, items = [], value) {
  const input = node("select");
  input.name = name;
  input.required = true;
  for (const entry of items) input.add(new Option(entry.name || entry.id, entry.id));
  if (value) input.value = value;
  return labelled(form, label, input);
}
function updateModelPicker(input, catalog) {
  const models = catalog.data?.models ?? [];
  // Only auto-select for a new app with no explicit choice. Never silently
  // replace a saved or manually selected model if a provider disappears.
  const wanted = input.dataset.modelId;
  const selected = models.find(model => model.id === (wanted || input.value));
  const missing = wanted && !selected;
  const hint = input.parentElement.querySelector("small");
  const empty = !models.length;
  input.replaceChildren();
  if (empty || missing) {
    let key = "modelMissing";
    if (empty) {
      if (catalog.status === "error" || catalog.data?.login_state === "unavailable") key = "modelsFailed";
      else if (catalog.status !== "ready" || catalog.data?.login_state === "pending") key = "modelsLoading";
      else key = "modelsEmpty";
    }
    const placeholder = new Option(tr(key), "");
    placeholder.disabled = true;
    input.add(placeholder);
    hint.textContent = key === "modelsEmpty" ? tr("modelsHint") : "";
  } else hint.textContent = "";
  for (const model of models) input.add(new Option(model.name || model.id, model.id));
  input.value = empty || missing ? "" : selected?.id || models[0].id;
  input.disabled = empty;
  input.onchange = () => {
    input.dataset.modelId = input.value;
    syncAppSubmit(input.form);
  };
  syncAppSubmit(input.form);
}
function syncAppSubmit(form) {
  const agent = form.elements.agent_id;
  form.querySelector('button[type="submit"]').disabled =
    !form.elements.model_id.value || !agent.value || !agent.validity.valid;
}
function agentPicker(form, app) {
  const input = select(form, "defaultAgent", "agent_id");
  const hint = node("small");
  input.parentElement.append(hint);
  const others = node("fieldset");
  others.className = "service-agents";
  form.append(others);
  let current = app?.agent_id || "mdo.default";
  const allowed = new Set(app?.agent_ids || [current]);
  let items = [];
  const label = item => item.name && item.name !== item.id ? item.name + " · " + item.id : item.id;
  function sync() {
    const missing = [...allowed].some(id => !items.some(a => a.id === id));
    const error = allowed.size > 16 ? "agentLimit" : missing ? "agentMissing" : "";
    hint.textContent = error ? tr(error) : "";
    input.setCustomValidity(hint.textContent);
    syncAppSubmit(form);
  }
  function render() {
    input.replaceChildren();
    if (!items.some(item => item.id === current)) {
      const empty = new Option(items.length ? tr("agentMissing") : tr("agentsEmpty"), "");
      empty.disabled = true;
      input.add(empty);
    }
    for (const item of items) input.add(new Option(label(item), item.id));
    input.value = items.some(item => item.id === current) ? current : "";
    input.disabled = !items.length;
    const extra = items.filter(item => item.id !== current);
    for (const id of allowed) {
      if (id !== current && !extra.some(a => a.id === id)) extra.push({ id, name: tr("agentUnavailable") });
    }
    others.hidden = !extra.length;
    others.replaceChildren(node("legend", tr("moreAgents")));
    for (const item of extra) {
      const check = node("input");
      check.type = "checkbox";
      check.name = "extra_agent";
      check.value = item.id;
      check.checked = allowed.has(item.id);
      check.onchange = () => {
        if (check.checked) allowed.add(item.id); else allowed.delete(item.id);
        sync();
      };
      others.append(node("label", check, label(item)));
    }
    sync();
  }
  input.onchange = () => {
    allowed.delete(current);
    current = input.value;
    allowed.add(current);
    render();
  };
  input.updateAgents = catalog => {
    items = (catalog.data?.items || []).filter(item => Number(item.flags) & 1);
    render();
  };
}
function permissions(form, choices, checked, capture) {
  const box = node("fieldset", node("legend", tr("scopes")));
  const inputs = choices.map(key => {
    const input = field(box, key, "scope", checked.includes(key), "checkbox");
    input.value = key;
    return input;
  });
  const warning = node("small", tr("executeWarning"));
  warning.className = "service-execute-warning";
  box.append(warning);
  form.append(box);
  let baseline, hint;
  if (capture !== undefined) {
    const option = node("div");
    baseline = field(option, "gitBaseline", "capture_git_baseline", capture, "checkbox");
    baseline.onchange = () => { capture = baseline.checked; };
    hint = node("small");
    option.append(hint);
    form.append(option);
  }
  const sync = () => {
    inputs[0].required = !inputs.some(input => input.checked);
    const execute = inputs.some(input => input.value === "execute" && input.checked);
    warning.hidden = !execute;
    if (baseline) {
      baseline.checked = execute || capture;
      baseline.disabled = execute;
      hint.textContent = tr(execute ? "gitBaselineRequired" : "gitBaselineHint");
    }
  };
  box.onchange = sync;
  sync();
}
function editor(title, action, build, save) {
  const form = node("form");
  form.dataset.action = action;
  build(form);
  form.append(button("save"));
  form.onsubmit = event => {
    event.preventDefault();
    if (form.elements.model_id && (!form.elements.model_id.value || !form.elements.agent_id.value)) return;
    const data = new FormData(form);
    const fields = Object.fromEntries(data);
    if (form.elements.capture_git_baseline)
      fields.capture_git_baseline = form.elements.capture_git_baseline.checked;
    if (data.has("agent_id")) {
      fields.agent_ids = [fields.agent_id, ...data.getAll("extra_agent")];
      delete fields.extra_agent;
    }
    if (data.has("scope")) {
      fields.scopes = data.getAll("scope");
      delete fields.scope;
    }
    for (const key of ["port", "max_active", "max_pending", "requests_per_minute"]) if (key in fields) fields[key] = Number(fields[key]);
    if ("expires_at" in fields) fields.expires_at = fields.expires_at ? Date.parse(fields.expires_at) / 1000 : 0;
    if (action === "configure") {
      fields.enabled = data.has("enabled");
      fields.https = data.has("https");
    }
    save(action, fields);
  };
  return title ? node("details", node("summary", tr(title)), form) : form;
}

export function createServiceSettings(panel, { api: transport, projectsStore, modelsStore, loadModels, agentsStore, loadAgents, sessionsStore, loadSessions, subscribeTarget, isRemoteTarget, copyText, openSession }) {
  let active = false, version = 0, busy = false, state = null;
  let language, edited = false;
  const content = node("div"), notice = node("div");
  const requests = new Set();
  // Each panel action owns its deadline. Only the settings GET may retry.
  // A timed-out mutation can already have committed on the server.
  async function request(path, body) {
    const read = body === undefined;
    const recovery = createRequestRecovery({ requestMs: read ? 8000 : 30000 });
    requests.add(recovery);
    try {
      return await recovery.request(signal => {
        if (!active || isRemoteTarget()) throw new DOMException("Panel closed", "AbortError");
        return read ? transport.get(path, { signal }) : transport.post(path, body, { signal });
      }, { retry: read });
    } finally { requests.delete(recovery); recovery.dispose(); }
  }
  const api = { get: request, post: request };
  content.addEventListener("input", () => { edited = true; });
  notice.setAttribute("role", "status");
  function clear() {
    ++version;
    for (const request of requests) request.dispose();
    requests.clear();
    busy = false;
    state = null;
    notice.replaceChildren();
    content.replaceChildren();
    panel.replaceChildren();
  }
  function refresh() {
    clear();
    if (!active) return;
    language = currentLocale();
    if (isRemoteTarget()) return panel.append(node("p", tr("local")));
    const reload = () => {
      if ((busy && state) || notice.querySelector("code")) return;
      void loadModels(); void loadAgents(); refresh();
    };
    const header = node("div", row(node("h2", tr("title")), button("refresh", reload)), node("p", tr("intro")));
    header.className = "settings-section-heading";
    panel.append(header, notice, content);
    load();
  }
  async function load(action, fields) {
    if (!active || busy || isRemoteTarget() || (action && !state)) return;
    const ticket = version;
    busy = true;
    content.inert = true;
    notice.replaceChildren();
    try {
      const reply = action ? await api.post(admin, { revision: state.revision, action, ...fields }) : await api.get(admin);
      if (version !== ticket || isRemoteTarget()) return;
      const review = action === "configure" && fields.enabled && !state.enabled;
      const { secret, ...view } = reply.data;
      state = view;
      if (secret) {
        const code = node("code", secret);
        const copy = button("copy", async () => {
          try { await copyText(code.textContent); copy.textContent = tr("copied"); }
          catch { code.focus(); window.getSelection()?.selectAllChildren(code); }
        });
        code.tabIndex = 0;
        const close = button("dismiss", () => { notice.replaceChildren(); content.inert = false; });
        notice.append(node("article", node("strong", tr(action === "webhook" ? "hookSecret" : "secret")), code, row(copy, close)));
        copy.focus();
      }
      render(review);
    } catch (error) {
      if (version === ticket) notice.append(node("p", error.code === "listen_failed" ? tr("failure") : tr("error")));
    } finally {
      if (version === ticket) { busy = false; content.inert = Boolean(notice.querySelector("code")); }
    }
  }
  function updateModels(catalog) {
    for (const input of content.querySelectorAll('select[name="model_id"]')) updateModelPicker(input, catalog);
  }
  function updateAgents(catalog) {
    for (const input of content.querySelectorAll('select[name="agent_id"]')) input.updateAgents(catalog);
  }
  function appForm(app) {
    return editor(app ? "settings" : "newApp", app ? "update_app" : "create_app", form => {
      const identity = group("service-fields");
      field(identity, "name", "name", app?.name || "").placeholder = tr("appNameHint");
      if (!app) {
        const projects = projectsStore.get().data?.items || [];
        select(identity, "project", "project_id", projects.some(p => p.id === "default") ? projects :
          [{ id: "default" }, ...projects], "default");
      }
      form.append(identity);
      const model = select(form, "model", "model_id");
      model.dataset.modelId = app?.model_id || "";
      model.parentElement.append(node("small"));
      agentPicker(form, app);
      const limits = group("service-limits");
      field(limits, "active", "max_active", app?.max_active ?? 2, "number", 16);
      field(limits, "pending", "max_pending", app?.max_pending ?? 100, "number", 1000);
      field(limits, "rpm", "requests_per_minute", app?.requests_per_minute ?? 600, "number", 6000);
      form.append(limits);
      permissions(form, scopes, app?.scopes ?? ["read", "submit"], app?.capture_git_baseline ?? true);
    }, (action, data) => load(action, app ? { ...data, app_id: app.id } : data));
  }
  function credential(key) {
    const actions = row();
    function confirm(action) {
      const fields = { key_id: key.id };
      actions.replaceChildren();
      if (action === "rotate_key") {
        const minutes = field(actions, "overlap", "overlap", 0, "number", 10080);
        minutes.min = 0;
        actions.append(button("confirm", () => {
          if (minutes.reportValidity()) load(action, { ...fields, overlap_seconds: minutes.valueAsNumber * 60 });
        }));
      } else {
        actions.append(node("small", tr("invalidateKey")), button("confirm", () => load(action, fields)));
      }
      actions.append(button("abort", reset));
    }
    function reset() {
      actions.replaceChildren(button("rotate", () => confirm("rotate_key")), button("revoke", () => confirm("revoke_key")));
    }
    if (key.active) reset();
    else actions.append(tr("inactive"));
    const name = node("div", node("strong", key.name), node("small", key.id.slice(0, 8) + " · " + key.scopes.map(tr).join(" · ")));
    if (key.expires_at) name.append(node("small", tr("expiryLabel") + " " + new Date(key.expires_at * 1000).toLocaleString()));
    if (key.last_used_at) name.append(node("small", tr("last") + " " + new Date(key.last_used_at * 1000).toLocaleString()));
    return row(name, actions);
  }
  function render(review = false) {
    edited = false;
    const s = state;
    const status = node("strong", tr(s.moved ? "moved" : s.error ? "failure" : s.listening ? "online" : "offline"));
    status.classList.toggle("service-online", s.listening);
    if (s.moved) {
      const buttons = row();
      function reset() {
        buttons.replaceChildren(button("resetAccess", () => buttons.replaceChildren(
          button("confirm", () => load("reset_after_move", { confirm: true })), button("abort", reset))));
      }
      reset();
      content.replaceChildren(node("article", status, node("p", tr("resetWarning")), buttons));
      return;
    }
    const host = s.address.includes(":") ? "[" + s.address + "]" : s.address;
    const url = (s.https ? "https://" : "http://") + host + ":" + s.port + "/service/v1";
    const metrics = node("small", tr("requests") + " " + s.requests + " · " + tr("connections") + " " + s.connections +
      (s.last_request_at ? " · " + tr("lastRequest") + " " + new Date(s.last_request_at * 1000).toLocaleString() : ""));
    content.replaceChildren(node("article", group("service-status", row(status, metrics), node("code", url)),
      editor("", "configure", form => {
        const listener = group("service-listener");
        field(listener, "enabled", "enabled", s.enabled, "checkbox");
        field(listener, "port", "port", s.port, "number", 65535);
        form.append(listener, node("small", tr("switchHint")));
        const net = node("details", node("summary", tr("network")), node("small", tr("networkHint")));
        net.className = "service-network";
        const addresses = group("service-fields");
        field(addresses, "address", "address", s.address);
        const range = field(addresses, "cidr", "cidr", s.cidr);
        range.required = false;
        range.placeholder = "192.168.1.0/24";
        net.append(addresses);
        field(net, "https", "https", s.https, "checkbox");
        net.append(node("small", tr("tlsHint")));
        form.append(net);
      }, load)));
    if (s.applications.length) {
      const ticket = version;
      const actions = row();
      function reset() {
        actions.replaceChildren(button("stopAll", () => actions.replaceChildren(
          node("small", tr("stopAllWarning")), button("confirm", stop), button("abort", reset))));
      }
      async function stop() {
        if (ticket !== version || isRemoteTarget() || actions.inert) return;
        actions.inert = true;
        try {
          const { data } = await api.post(admin, { revision: s.revision, action: "stop_all", confirm: true });
          if (ticket !== version || !actions.isConnected || isRemoteTarget()) return;
          notice.replaceChildren(node("p", tr("stopCount") + " " + data.changed + " · " + tr("failedApps") + " " + data.failed_apps));
          render(true);
        } catch {
          actions.inert = false;
          actions.replaceChildren(node("small", tr("error")), button("abort", reset));
        }
      }
      reset();
      content.firstElementChild.append(actions);
    }
    for (const app of s.applications) {
      const toggle = button(app.enabled ? "disable" : "enable", () => load("update_app", { app_id: app.id, enabled: !app.enabled }));
      const card = node("article", row(node("strong", app.name), toggle),
        node("small", [app.id.slice(0, 8), app.project_id, app.model_id, ...app.scopes.map(tr)].join(" · ")), appForm(app));
      const ticket = version;
      card.append(sharingPanel(app, { node, row, tr, button, api, loadSessions, sessionsStore, openSession, revision: s.revision,
        current: () => ticket === version && active && !isRemoteTarget() }));
      card.append(webhookPanel(app, api, s, () => ticket === version && active && !isRemoteTarget(), load));
      card.append(operatorPanel(app, api, s, () => ticket === version && active && !isRemoteTarget(), review));
      card.append(auditPanel(app, api, s.revision, () => ticket === version && active && !isRemoteTarget()));
      for (const key of s.keys) if (key.app_id === app.id) card.append(credential(key));
      if (app.enabled) card.append(editor("issue", "issue_key", form => {
        const fields = group("service-fields");
        field(fields, "name", "name", "");
        field(fields, "expire", "expires_at", "", "datetime-local");
        form.append(fields);
        permissions(form, app.scopes, app.scopes.filter(scope => scope !== "execute"));
      }, (action, data) => load(action, { ...data, app_id: app.id })));
      content.append(card);
    }
    content.append(node("article", appForm()));
    updateAgents(agentsStore.get());
    updateModels(modelsStore.get());
  }
  agentsStore.subscribe(updateAgents);
  modelsStore.subscribe(updateModels);
  subscribeTarget(refresh);
  subscribeLocale(locale => {
    // Startup can finish loading the same locale after the form is live.
    // Never discard input, a pending mutation or a one-time credential.
    if (!active || edited || (busy && state) || notice.querySelector("code")) return;
    if (locale !== language || panel.querySelector("h2")?.textContent !== tr("title")) refresh();
  });
  return { setActive(value) { if (value !== active) { active = value; refresh(); } } };
}

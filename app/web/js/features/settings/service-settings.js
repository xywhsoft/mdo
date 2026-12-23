import { sharingPanel } from "./service-sharing.js";
import { t, subscribeLocale } from "../../i18n.js";

const admin = "/connector/service";
const tr = key => t("service." + key);
const scopes = ["read", "submit", "answer", "cancel", "files"];
function node(tag, ...children) {
  const el = document.createElement(tag);
  el.append(...children);
  return el;
}
function row(...nodes) {
  const result = node("div", ...nodes);
  result.className = "service-row";
  return result;
}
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
  form.append(type === "checkbox" ? node("label", input, tr(label)) : node("label", tr(label), input));
  return input;
}
function select(form, label, name, items, value) {
  const input = node("select");
  input.name = name;
  input.required = true;
  for (const entry of items) input.add(new Option(entry.name || entry.id, entry.id));
  if (value) input.value = value;
  form.append(node("label", tr(label), input));
}
function permissions(form, choices, checked) {
  const box = node("fieldset", node("legend", tr("scopes")));
  const inputs = choices.map(key => {
    const input = field(box, key, "scope", checked.includes(key), "checkbox");
    input.value = key;
    return input;
  });
  const sync = () => { inputs[0].required = !inputs.some(input => input.checked); };
  box.onchange = sync;
  sync();
  form.append(box);
}
function editor(title, action, build, save) {
  const form = node("form");
  form.dataset.action = action;
  build(form);
  form.append(button("save"));
  form.onsubmit = event => {
    event.preventDefault();
    const data = new FormData(form);
    const fields = Object.fromEntries(data);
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

export function createServiceSettings(panel, { api, projectsStore, modelsStore, sessionsStore, loadSessions, subscribeTarget, isRemoteTarget, copyText, openSession }) {
  let active = false, version = 0, busy = false, state = null;
  const content = node("div"), notice = node("div");
  notice.setAttribute("role", "status");
  function clear() {
    ++version;
    busy = false;
    state = null;
    notice.replaceChildren();
    content.replaceChildren();
    panel.replaceChildren();
  }
  function refresh() {
    clear();
    if (!active) return;
    if (isRemoteTarget()) return panel.append(node("p", tr("local")));
    const header = node("div", row(node("h2", tr("title")), button("refresh", refresh)), node("p", tr("intro")));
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
  function appForm(app) {
    return editor(app ? "settings" : "newApp", app ? "update_app" : "create_app", form => {
      field(form, "name", "name", app?.name || "");
      if (!app) {
        const projects = projectsStore.get().data?.items || [];
        select(form, "project", "project_id", projects.some(p => p.id === "default") ? projects :
          [{ id: "default" }, ...projects], "default");
      }
      select(form, "model", "model_id", modelsStore.get().data?.models || [], app?.model_id);
      field(form, "active", "max_active", app?.max_active ?? 2, "number", 16);
      field(form, "pending", "max_pending", app?.max_pending ?? 100, "number", 1000);
      field(form, "rpm", "requests_per_minute", app?.requests_per_minute ?? 600, "number", 6000);
      permissions(form, scopes, app?.scopes ?? ["read", "submit"]);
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
    content.replaceChildren(node("article", row(status, node("code", url)),
      node("small", tr("requests") + " " + s.requests + " · " + tr("connections") + " " + s.connections +
        (s.last_request_at ? " · " + tr("lastRequest") + " " + new Date(s.last_request_at * 1000).toLocaleString() : "")),
      node("small", tr("switchHint")),
      editor("", "configure", form => {
        field(form, "enabled", "enabled", s.enabled, "checkbox");
        field(form, "port", "port", s.port, "number", 65535);
        const net = node("details", node("summary", tr("network")), node("small", tr("networkHint")));
        net.className = "service-network";
        field(net, "address", "address", s.address);
        field(net, "https", "https", s.https, "checkbox");
        const range = field(net, "cidr", "cidr", s.cidr);
        range.required = false;
        range.placeholder = "192.168.1.0/24";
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
        field(form, "name", "name", "");
        field(form, "expire", "expires_at", "", "datetime-local");
        permissions(form, app.scopes, app.scopes);
      }, (action, data) => load(action, { ...data, app_id: app.id })));
      content.append(card);
    }
    content.append(node("article", appForm()));
  }
  subscribeTarget(refresh);
  subscribeLocale(refresh);
  return { setActive(value) { if (value !== active) { active = value; refresh(); } } };
}

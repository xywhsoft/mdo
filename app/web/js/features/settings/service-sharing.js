/* A local settings control. Never request local session titles after switching
 * to a remote device and never cache them outside this panel's lifetime. */
export function sharingPanel(app, { node, row, tr, button, api, current, loadSessions, sessionsStore, openSession, revision }) {
  const panel = node("details", node("summary", tr("sharing")));
  const body = node("div");
  body.className = "service-sharing";
  panel.append(body);
  let generation = 0;
  let consent = 0;
  const alive = ticket => ticket === generation && current() && panel.isConnected;
  const send = (action, fields) => api.post("/connector/service",
    { revision, app_id: app.id, action, ...fields });
  async function refresh(action, fields = {}, cursor) {
    if (!current() || body.inert) return;
    const ticket = ++generation;
    body.inert = true;
    try {
      if (action) {
        await send(action, { ...fields, consent_revision: consent });
        if (!alive(ticket)) return;
      }
      const [{ data }] = await Promise.all([send("bindings", { cursor }), loadSessions()]);
      if (!alive(ticket)) return;
      consent = data.consent_revision;
      body.replaceChildren(row(node("strong", tr("bindings")), button("refresh", () => refresh())));
      if (!data.items.length) body.append(node("small", tr("noBindings")));
      for (const entry of data.items) body.append(binding(entry));
      if (data.next_cursor) body.append(button("more", () => refresh(null, {}, data.next_cursor)));
      const sources = (sessionsStore.get().data?.items || []).filter(item =>
        item.project_id === app.project_id && item.status !== "trash" && !item.id.startsWith("5e7a1ce0"));
      body.append(share(sources));
    } catch {
      if (alive(ticket)) body.replaceChildren(node("small", tr("error")), button("refresh", () => refresh()));
    } finally {
      if (alive(ticket)) body.inert = false;
    }
  }
  function binding(entry) {
    const id = entry.session_id;
    const box = node("div");
    const actions = row();
    const title = node("div", node("strong", entry.title), node("small", id.slice(0, 8) + " · " +
      (entry.taken ? tr("taken") : tr("grant_" + (entry.mode || "control")))));
    if (entry.local_session_id) title.append(button("openSession", () => {
      if (current() && box.isConnected) openSession(app.project_id, entry.local_session_id);
    }));
    box.append(row(title, actions));
    function confirm(action, warning, extra) {
      actions.replaceChildren(node("small", tr(warning)),
        button("confirm", () => refresh(action, { session_id: id, confirm: true, ...extra })),
        button("abort", reset));
    }
    function reset() {
      actions.replaceChildren();
      if (entry.taken) {
        actions.append(button("handback", () => confirm("handback", "returnWarning")));
        if (entry.mode !== "read") actions.append(button("filtered", () =>
          actions.replaceChildren(share([entry], true), button("abort", reset))));
      } else {
        actions.append(button("takeover", () => confirm("takeover", "takeWarning")));
        if (entry.running) actions.append(button("takeStop", () => confirm("takeover", "stopWarning", { stop: true })));
      }
      if (entry.explicit) actions.append(button("unshare", () => confirm("unshare", "unshareWarning")));
    }
    reset();
    return box;
  }
  function share(items, filtered = false) {
    const form = node("form");
    form.dataset.action = "share";
    const source = node("select"), mode = node("select");
    source.name = "session_id";
    source.required = true;
    if (!filtered) source.add(new Option(tr("chooseSession"), ""));
    for (const item of items) {
      const id = item.session_id || item.id;
      source.add(new Option(item.title + " · " + id.slice(0, 8), id));
    }
    mode.name = "mode";
    for (const key of filtered ? ["continue", "control"] : ["read", "continue", "control"])
      mode.add(new Option(tr("grant_" + key), key));
    const excerpt = node("textarea");
    excerpt.name = "context";
    excerpt.placeholder = tr("excerpt");
    excerpt.setAttribute("aria-label", tr("excerpt"));
    excerpt.rows = 4;
    const check = node("input");
    check.type = "checkbox";
    check.required = true;
    check.name = "confirm";
    const warning = node("small");
    function update() {
      check.checked = false;
      excerpt.hidden = mode.value === "read";
      excerpt.required = !excerpt.hidden;
      warning.textContent = tr(excerpt.hidden ? "readWarning" : "shareWarning");
    }
    mode.onchange = update;
    source.onchange = () => { excerpt.value = ""; update(); };
    excerpt.oninput = () => { check.checked = false; };
    update();
    const fields = node("div", node("label", tr("shareSession"), source), node("label", tr("grant"), mode));
    fields.className = "service-fields";
    form.append(fields, warning, excerpt, node("label", check, tr("consent")), button("shareSave"));
    form.onsubmit = event => {
      event.preventDefault();
      if (!check.checked || !source.value) return;
      refresh("share", { mode: mode.value, session_id: source.value, confirm: true,
        ...(excerpt.hidden ? {} : { context: excerpt.value }) });
    };
    return form;
  }
  panel.ontoggle = () => {
    if (panel.open) refresh();
    else { ++generation; body.inert = false; body.replaceChildren(); }
  };
  return panel;
}

import { api, allowsApiWrite } from "../../api/client.js";
import { setUiText, subscribeLocale, t } from "../../i18n.js";
import { errorMessage, toast } from "../../utils/dom.js";

const path = "/settings/web-search";

export function createWebSearchSettings(panel, { onApplied } = {}) {
  const find = id => panel.querySelector(`#${id}`);
  const source = find("search-source"), profile = find("search-profile");
  const key = find("search-api-key"), keyStatus = find("search-key-status");
  const engine = find("search-glm-engine"), engineRow = find("search-glm-engine-row");
  const apply = find("save-search-source"), save = find("save-search-profile");
  const remove = find("remove-search-key"), retry = find("reload-search-settings");
  const status = find("search-settings-status");
  let active = false, busy = false, snapshot = null, reader = null;

  function render() {
    const glm = profile.value === "glm";
    const configured = Boolean(snapshot?.data.configured[profile.value]);
    const writable = active && !busy && !reader && Boolean(snapshot?.etag) &&
      allowsApiWrite(path, { method: "PUT" });
    for (const option of source.options)
      option.disabled = option.value !== "mdo" && !snapshot?.data.configured[option.value];
    for (const field of [source, profile, key, engine]) field.disabled = !writable;
    engineRow.hidden = !glm;
    apply.disabled = !writable || source.value === snapshot?.data.provider || source.selectedOptions[0]?.disabled;
    save.disabled = !writable || (!key.value.trim() && (!glm || engine.value === snapshot?.data.glm_engine));
    remove.hidden = !configured || profile.value === snapshot?.data.provider;
    remove.disabled = !writable;
    setUiText(keyStatus, t(configured ? "searchSettings.keySaved" : "searchSettings.keyMissing"));
  }

  async function load({ preserveDraft = false } = {}) {
    const sourceDraft = preserveDraft && source.value !== snapshot?.data.provider ? source.value : "";
    const engineDraft = preserveDraft && profile.value === "glm" &&
      engine.value !== snapshot?.data.glm_engine ? engine.value : "";
    reader?.abort();
    const controller = reader = new AbortController();
    retry.hidden = true;
    setUiText(status, t("searchSettings.loading"));
    render();
    try {
      const result = await api.get(path, { signal: controller.signal });
      if (reader !== controller || !active) return;
      snapshot = result;
      source.value = sourceDraft === "mdo" || result.data.configured[sourceDraft]
        ? sourceDraft : result.data.provider;
      engine.value = engineDraft || result.data.glm_engine;
      setUiText(status, "");
    } catch (error) {
      if (reader !== controller || !active) return;
      snapshot = null;
      retry.hidden = false;
      setUiText(status, errorMessage(error));
    } finally {
      if (reader === controller) {
        reader = null;
        render();
      }
    }
  }

  async function write(body) {
    if (busy || !snapshot?.etag) return;
    busy = true;
    render();
    let accepted = false;
    try {
      await api.put(path, body, { ifMatch: snapshot.etag });
      accepted = true;
      if (Object.hasOwn(body, "key")) key.value = "";
      void Promise.resolve(onApplied?.()).catch(() => {});
    } catch (error) {
      toast(errorMessage(error), "error");
    } finally {
      if (active) await load({ preserveDraft: !accepted });
      busy = false;
      render();
    }
    if (accepted && snapshot) setUiText(status, t("settings.saved"));
  }

  find("search-source-form").addEventListener("submit", event => {
    event.preventDefault();
    if (!apply.disabled) void write({ provider: source.value });
  });
  find("search-provider-form").addEventListener("submit", event => {
    event.preventDefault();
    if (save.disabled) return;
    const value = key.value.trim();
    const patch = { profile: profile.value };
    if (value) patch.key = value;
    if (profile.value === "glm") patch.engine = engine.value;
    void write(patch);
  });
  remove.addEventListener("click", () => {
    if (!remove.hidden && !remove.disabled) void write({ profile: profile.value, key: null });
  });
  retry.addEventListener("click", () => void load());
  for (const field of [source, engine]) field.addEventListener("change", render);
  key.addEventListener("input", render);
  profile.addEventListener("change", () => {
    key.value = "";
    engine.value = snapshot?.data.glm_engine ?? "search_std";
    render();
  });
  subscribeLocale(render);

  return {
    setActive(next) {
      if (active === next) return;
      active = next;
      if (active) void load();
      else {
        reader?.abort();
        reader = null;
        snapshot = null;
        key.value = "";
        render();
      }
    },
    refreshRevision(etag) {
      if (active && !busy && snapshot?.etag && snapshot.etag !== etag)
        void load({ preserveDraft: true });
    },
    hasPendingChanges: () => busy || Boolean(key.value.trim()) || Boolean(snapshot &&
      (source.value !== snapshot.data.provider ||
        (profile.value === "glm" && engine.value !== snapshot.data.glm_engine))),
  };
}

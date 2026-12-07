import { setUiText, uiMessage } from "../../i18n.js";
import { mountIcons } from "../../components/icons.js";
import { openLayer } from "../../components/layers.js";
import { copyText } from "../../utils/clipboard.js";
import { element } from "../../utils/dom.js";

const contextIcons = { file: "file", directory: "folder", session: "review", quote: "review", text: "file" };

export function previewPromptContext(item, opener = document.activeElement) {
  const value = item.content ?? item.path ?? "";
  const layer = openLayer({ title: item.label, icon: contextIcons[item.kind], width: "52rem", opener });
  layer.element.classList.add("prompt-context-preview");
  if (!value) {
    layer.body.append(element("p", { className: "prompt-context-preview-empty", text: uiMessage("context.emptyAttachment") }));
    return;
  }
  const content = element("pre", { className: "prompt-context-preview-content", text: value,
    attrs: { tabindex: "0", role: "region", "aria-labelledby": layer.element.getAttribute("aria-labelledby") } });
  const copy = element("button", { className: "secondary-button prompt-context-preview-copy", attrs: { type: "button" } }, [
    element("span", { className: "icon", attrs: { "data-icon": "copy", "aria-hidden": "true" } }),
    element("span", { text: uiMessage(item.content == null ? "context.copyPath" : "context.copyContent") }),
  ]);
  const status = element("span", { className: "prompt-context-preview-status", attrs: { role: "status" } });
  copy.addEventListener("click", async () => {
    try {
      await copyText(value);
      setUiText(status, uiMessage("timeline.copied"));
      status.classList.remove("is-error");
    } catch {
      setUiText(status, uiMessage("timeline.copyFailed"));
      status.classList.add("is-error");
    }
  });
  layer.body.append(content);
  layer.footer.append(status, copy);
  mountIcons(copy);
}

export function promptContextChips(contexts, { onRemove, disabled = false } = {}) {
  const strip = element("div", { className: "prompt-context-chips" });
  for (const item of contexts) {
    const preview = element("button", { className: "prompt-context-open", text: item.label,
      attrs: { type: "button", title: item.label, "data-context-id": item.id } });
    preview.addEventListener("click", () => previewPromptContext(item, preview));
    const chip = element("span", { className: "prompt-context-chip", attrs: { "data-context-kind": item.kind } }, [preview]);
    if (onRemove) {
      const remove = element("button", { text: "×", attrs: { type: "button",
        "aria-label": uiMessage("context.remove", { name: item.label }) } });
      remove.disabled = disabled;
      remove.addEventListener("click", () => onRemove(item.id)); chip.append(remove);
    }
    strip.append(chip);
  }
  return strip;
}

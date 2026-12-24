import { menuIcon } from "../../components/icons.js";
import { setUiAttribute as writeUiAttribute, uiMessage, subscribeLocale, t } from "../../i18n.js";

import { api } from "../../api/client.js";

import { clear, element, isImeKey, revealListOption } from "../../utils/dom.js";
import { replaceInputText } from "../../utils/text-edit.js";
import { createCompositionTracker } from "../../utils/composition.js";

const WAIT_MS = 180;
const VISIBLE_MAX = 8;
const QUERY_MAX_BYTES = 511;
const encoder = new TextEncoder();

function mentionAtCaret(input, allowEmpty = false) {
  if (input.selectionStart !== input.selectionEnd) return null;
  const caret = input.selectionStart;
  const before = input.value.slice(0, caret);
  // Only the first @ marks the reference. A later @ may be part of a filename.
  const match = /(?:^|\s)@([^\s]*)$/.exec(before);
  if (!match || (!allowEmpty && !match[1]) || match[1].length > QUERY_MAX_BYTES ||
      encoder.encode(match[1]).length > QUERY_MAX_BYTES) return null;
  // Completing from the middle of an existing reference must replace its
  // remaining suffix too; otherwise @alpha.c becomes @src/alpha.c ha.c.
  const suffix = /^[^\s]*/.exec(input.value.slice(caret))?.[0] ?? "";
  return { start: caret - match[0].length + (match[0][0] === "@" ? 0 : 1),
    end: caret + suffix.length, query: match[1] };
}

function fileReference(path) {
  return /\s/.test(path) ? `@"${path.replaceAll("\\", "\\\\").replaceAll('"', '\\"')}"` : `@${path}`;
}

export function createFileMentions({ composer, input, navigation, onReference }) {
  const slashMenuId = input.id && input.id !== "prompt" ? `${input.id}-slash-menu` : "slash-menu";
  const list = element("div", {
    className: "file-mention-menu",
    attrs: { id: input.id && input.id !== "prompt" ? `${input.id}-file-mention-menu` : "file-mention-menu", role: "listbox", "aria-label": uiMessage("mention.label", {}, "工作区文件") },
  });
  list.hidden = true;
  composer.append(list);
  let choices = [];
  let active = 0;
  let current = null;
  let timer = 0;
  let controller = null;
  let serial = 0;
  const composition = createCompositionTracker(input);

  function hide() {
    composer.removeAttribute("data-file-menu-open");
    window.clearTimeout(timer);
    controller?.abort();
    controller = null;
    serial += 1;
    current = null;
    choices = [];
    list.hidden = true;
    clear(list);
    if (input.getAttribute("aria-controls") === list.id) {
      input.setAttribute("aria-controls", slashMenuId);
      input.setAttribute("aria-expanded", "false");
      input.removeAttribute("aria-activedescendant");
    }
  }

  function render() {
    clear(list);
    list.hidden = choices.length === 0;
    composer.toggleAttribute("data-file-menu-open", !list.hidden);
    if (list.hidden) {
      if (input.getAttribute("aria-controls") === list.id) {
        input.setAttribute("aria-controls", slashMenuId);
        input.setAttribute("aria-expanded", "false");
        input.removeAttribute("aria-activedescendant");
      }
      return;
    }
    input.setAttribute("aria-controls", list.id);
    input.setAttribute("aria-expanded", "true");
    choices.forEach((path, index) => {
      const option = element("div", {
        className: "file-mention-option",
        attrs: { id: `file-mention-option-${index}`, role: "option",
          "aria-selected": String(index === active) },
      }, [menuIcon("file"), element("span", { text: path })]);
      option.addEventListener("pointerdown", (event) => {
        event.preventDefault();
      });
      option.addEventListener("click", () => insert(path));
      list.append(option);
    });
    input.setAttribute("aria-activedescendant", `file-mention-option-${active}`);
  }

  function moveActive(delta) {
    list.children[active]?.setAttribute("aria-selected", "false");
    active = (active + delta + choices.length) % choices.length;
    const option = list.children[active];
    option?.setAttribute("aria-selected", "true");
    input.setAttribute("aria-activedescendant", option.id);
    revealListOption(list, option);
  }

  function insert(path) {
    const token = mentionAtCaret(input, Boolean(onReference));
    if (!token || !choices.includes(path)) { hide(); return; }
    if (onReference) {
      if (onReference(path, token) !== false) hide();
      input.focus(); return;
    }
    const separator = input.value[token.end];
    const hasSeparator = /\s/.test(separator ?? "");
    // Include the existing separator in the same native edit. This keeps its
    // character and the caret after it together when the user undoes/redoes.
    const replacement = fileReference(path) + (hasSeparator ? separator : " ");
    if (!replaceInputText(input, token.start,
      token.end + (hasSeparator ? 1 : 0), replacement)) {
      hide(); return;
    }
    hide();
    input.focus();
  }

  function update(event) {
    if (composition.isComposing(input) || event?.isComposing) { hide(); return; }
    const token = mentionAtCaret(input, Boolean(onReference));
    const selected = navigation.get();
    if (!token || selected.view !== "workspace" || !selected.projectId) {
      hide(); return;
    }
    const key = `${selected.projectId}/${selected.sessionId}/${token.query}`;
    if (current === key) return;
    hide();
    current = key;
    const generation = serial;
    timer = window.setTimeout(async () => {
      timer = 0;
      controller = new AbortController();
      try {
        const scope = selected.sessionId
          ? `/projects/${selected.projectId}/sessions/${selected.sessionId}`
          : `/projects/${selected.projectId}`;
        const result = await api.get(
          `${scope}/workspace/files?q=${encodeURIComponent(token.query)}${onReference ? "&include_directories=1" : ""}`,
          { signal: controller.signal });
        if (serial !== generation || current !== key ||
            mentionAtCaret(input, Boolean(onReference))?.query !== token.query) return;
        choices = (Array.isArray(result.data?.items) ? result.data.items : [])
          .filter((path) => typeof path === "string").slice(0, VISIBLE_MAX);
        active = 0;
        render();
      } catch (error) {
        if (error?.name !== "AbortError" && serial === generation) hide();
      } finally {
        if (serial === generation) controller = null;
      }
    }, WAIT_MS);
  }

  input.addEventListener("compositionstart", hide);
  input.addEventListener("compositionend", () => {
    if (document.activeElement === input) update();
    else hide();
  });
  input.addEventListener("input", update);
  input.addEventListener("click", update);
  input.addEventListener("keyup", (event) => {
    if (["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) update();
  });
  input.addEventListener("blur", () => {
    window.setTimeout(hide, 0);
  });
  input.ownerDocument?.defaultView?.addEventListener("blur", hide);
  navigation.subscribe(() => { hide(); update(); });
  subscribeLocale(() => writeUiAttribute(list, "aria-label", t("mention.label", {}, "工作区文件")));

  return Object.freeze({
    hide,
    onKeyDown(event) {
      if (list.hidden || isImeKey(event, composition.isComposing(input))) return false;
      if (event.key === "Escape") {
        event.preventDefault();
        event.stopPropagation();
        hide(); return true;
      }
      if (event.key === "ArrowDown" || event.key === "ArrowUp") {
        event.preventDefault();
        moveActive(event.key === "ArrowDown" ? 1 : -1);
        return true;
      }
      if ((event.key === "Enter" || event.key === "Tab") &&
          !event.shiftKey && !event.ctrlKey && !event.metaKey && !event.altKey) {
        event.preventDefault(); insert(choices[active]); return true;
      }
      return false;
    },
  });
}

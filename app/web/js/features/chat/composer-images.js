import { uiMessage, t as uiText, subscribeLocale, t } from "../../i18n.js";

import { api, attachmentUrl } from "../../api/client.js";
import { targetImage } from "../../api/target-image.js";
import { clear, element, toast } from "../../utils/dom.js";

import { imageNames, labelImageName } from "./image-names.js";

const TYPES = new Set(["image/png", "image/jpeg", "image/webp"]);
const EXTENSION_TYPES = new Map([
  ["png", "image/png"], ["jpg", "image/jpeg"],
  ["jpeg", "image/jpeg"], ["webp", "image/webp"],
]);
const MAX_IMAGE_BYTES = 8 * 1024 * 1024;

export function imageUploadType(file) {
  if (TYPES.has(file?.type)) return file.type;
  if (file?.type && file.type !== "application/octet-stream") return "";
  const extension = /\.([^.]+)$/.exec(file?.name ?? "")?.[1]?.toLowerCase();
  return EXTENSION_TYPES.get(extension) ?? "";
}

function hasDraggedFiles(transfer) {
  if (!transfer) return false;
  // WebViews do not all expose the same DataTransfer view before drop. The
  // file list can appear only at drop time, even when types lacked "Files".
  return [...(transfer.types ?? [])].includes("Files") ||
    [...(transfer.items ?? [])].some((item) => item.kind === "file") ||
    (transfer.files?.length ?? 0) > 0;
}

function transferredImage(file, item) {
  const mime = imageUploadType(file) ||
    ((!file.type || file.type === "application/octet-stream") &&
      TYPES.has(item?.type) ? item.type : "");
  return { file, mime };
}

export function imageTransferFiles(transfer) {
  const items = [...(transfer?.items ?? [])].filter((item) => item.kind === "file" ||
    (!item.kind && typeof item.getAsFile === "function"));
  const files = [...(transfer?.files ?? [])];
  // FileList owns the complete file order. A partially readable items view
  // must not hide its remaining files, or cause those files to upload twice.
  // File items follow the same order and can supply a missing OS MIME type.
  if (files.length) return files.map((file, index) => transferredImage(file, items[index]));
  // Some WebViews expose a file only through items, including at drop time.
  return items
    .map((item) => {
      const file = typeof item.getAsFile === "function" ? item.getAsFile() : null;
      return file ? transferredImage(file, item) : null;
    }).filter(Boolean);
}

function pastedImages(clipboard) {
  return imageTransferFiles(clipboard).filter((entry) => Boolean(entry.mime));
}

function imageError(key, fallback, code = "") {
  const error = new Error(t(key, {}, fallback));
  error.code = code;
  error.localizedMessageKey = key;
  error.localizedMessageFallback = fallback;
  return error;
}

export function unsupportedModelError() {
  return imageError("image.unsupportedModel",
    uiText("image.unsupportedModel", {}, "当前模型不支持图片，请先切换到支持图片的模型"),
    "image_model_unsupported");
}

function selectionError(key, fallback) {
  return imageError(key, fallback, "image_selection_invalid");
}

export function createComposerImages({ composer, prompt, button, input, strip,
  modelSelect, navigation, modelsStore, sessionStore, ensureSession, onChange,
  onBeforeRemove, onRemove,
  onUploading, onError, onDiscardedUpload, onFiles, uploadImage = api.uploadImage, bindButton = true }) {
  let ids = [];
  const uploadJobs = new Map();
  const removals = new Set();
  let writable = true;
  let dragDepth = 0;

  function clearDragTarget() {
    dragDepth = 0;
    composer.removeAttribute("data-drag-over");
  }

  function owner() {
    const { projectId, sessionId } = navigation.workspace?.() ?? navigation.get();
    return projectId && sessionId ? { projectId, sessionId } : null;
  }

  function scopeKey() {
    const { projectId, sessionId } = navigation.workspace?.() ?? navigation.get();
    return `${projectId || "default"}/${sessionId || "@new"}`;
  }

  function currentUpload() {
    return uploadJobs.get(scopeKey());
  }

  function uploadingCurrent() {
    return Boolean(currentUpload());
  }

  function removingCurrent() {
    const selected = owner();
    return Boolean(selected && removals.has(
      `${selected.projectId}/${selected.sessionId}`));
  }

  function render() {
    composer.dataset.dropLabel = onFiles ? t("file.dropHint") : t("image.dropHint", {}, "松开以添加图片");
    const focused = strip.contains(document.activeElement)
      ? document.activeElement : null;
    const focusedId = focused?.dataset.imageId;
    const focusedIndex = Number(focused?.dataset.imageIndex ?? 0);
    const focusedKind = focused?.classList.contains("composer-image-remove")
      ? "remove" : focused?.matches("[data-image-preview]") ? "preview" : "";
    clear(strip);
    const selected = owner();
    const uploading = uploadingCurrent();
    const removing = removingCurrent();
    strip.hidden = ids.length === 0 && !uploading && !removing;
    if (selected) for (const [index, id] of ids.entries()) {
      if (!/^[0-9a-f]{32}$/.test(id)) continue;
      const remove = element("button", {
        className: "composer-image-remove", text: "×",
        attrs: { type: "button", "aria-label": uiMessage("image.remove", { number: index + 1 },
          `移除图片 ${index + 1}`),
          "data-image-id": id, "data-image-index": String(index) },
      });
      remove.disabled = uploading || removing || !writable;
      remove.addEventListener("click", async () => {
        if (removals.has(`${selected.projectId}/${selected.sessionId}`)) return;
        let previous = [...ids];
        const key = `${selected.projectId}/${selected.sessionId}`;
        const restoreFocus = document.activeElement === remove;
        let changed = false;
        removals.add(key);
        onUploading(true);
        try {
          // Persist the cleanup intent before changing the draft. If the
          // process exits after the draft save, queue GET can resume cleanup.
          await onBeforeRemove?.(selected, id);
          if (scopeKey() !== key || !ids.includes(id)) return;
          previous = [...ids];
          const position = ids.indexOf(id);
          ids = ids.filter((_, itemIndex) => itemIndex !== position);
          changed = true;
          onChange([...ids]);
          render();
          if (await onRemove?.(selected, id, previous) === false)
            throw new Error(t("image.removeRollback", {}, "草稿未保存，图片已恢复"));
        } catch (error) {
          const current = owner();
          if (`${current?.projectId}/${current?.sessionId}` === key) {
            if (changed) {
              ids = previous;
              onChange([...ids]);
            }
            onError(error);
          }
        } finally {
          removals.delete(key);
          onUploading(false);
          render();
          const current = owner();
          if (restoreFocus && `${current?.projectId}/${current?.sessionId}` === key &&
              (document.activeElement === document.body ||
                strip.contains(document.activeElement))) {
            const choices = [...strip.querySelectorAll(".composer-image-remove")];
            (choices[Math.min(index, choices.length - 1)] ?? button)
              .focus({ preventScroll: true });
          }
        }
      });
      const caption = element("bdi", { className: "image-file-name",
        text: uiMessage("image.alt", { number: index + 1 }, `图片 ${index + 1}`) });
      const preview = element("button", { className: "composer-image-preview", attrs: {
          type: "button", "aria-label": uiMessage("image.view", { number: index + 1 },
            `查看图片 ${index + 1}`),
          "data-image-preview": "",
          "data-image-id": id, "data-image-index": String(index),
          "data-image-ref": `draft:${selected.projectId}/${selected.sessionId}/${id}/${index}`,
        } }, [targetImage(attachmentUrl(selected.projectId, selected.sessionId, id), {
          alt: t("image.alt", { number: index + 1 }, `图片 ${index + 1}`) }), caption]);
      strip.append(element("div", { className: "composer-image" }, [preview, remove]));
      labelImageName({ preview, caption, remove, owner: selected, id,
        viewLabel: (name) => t("image.viewNamed", { number: index + 1, name },
          `查看图片 ${index + 1}：${name}`),
        removeLabel: (name) => t("image.removeNamed", { number: index + 1, name },
          `移除图片 ${index + 1}：${name}`) });
    }
    if (uploading) strip.append(element("span", {
      className: "composer-image-uploading",
      text: uiMessage("image.saving", {}, "正在保存图片…"),
    }));
    const pending = currentUpload()?.pending ?? 0;
    if (pending) strip.append(element("span", {
      className: "composer-image-uploading",
      text: uiMessage("image.pendingCount", { count: pending }, `待添加 ${pending} 张图片`),
    }));
    if (removing) strip.append(element("span", {
      className: "composer-image-uploading",
      text: uiMessage("image.removing", {}, "正在移除图片…"),
    }));
    if (hasUnsupportedDraft()) strip.append(element("span", {
      className: "composer-image-unsupported",
      text: uiMessage("image.draftUnsupported", {},
        "当前模型不支持图片；切换模型或移除图片后再发送"),
    }));
    if (bindButton) button.disabled = !writable || uploading || removing || !currentModel();
    if (focusedKind && !removing) {
      const candidates = [...strip.querySelectorAll(focusedKind === "remove"
        ? ".composer-image-remove" : "[data-image-preview]")];
      const next = candidates.find((item) =>
        item.dataset.imageId === focusedId) ??
        candidates[Math.min(focusedIndex, candidates.length - 1)];
      (next ?? button).focus({ preventScroll: true });
    }
  }

  function currentModel() {
    const route = navigation.get();
    const session = sessionStore.get().data;
    // The editor may already target a different model for the next queued
    // message while the current run still owns the session's old model.
    const modelId = modelSelect?.value || (session?.id === route.sessionId &&
      session?.project_id === route.projectId ? session.model_id : "");
    return modelsStore.get().data?.models?.find((item) => item.id === modelId);
  }

  function imageCapable() {
    return Boolean(Number(currentModel()?.attachments ?? 0) & 1);
  }

  function hasUnsupportedDraft() {
    // A loading catalogue/selection is unknown, not a text-only model. Keep
    // the saved images visible without flashing a false compatibility error.
    const model = currentModel();
    return ids.length > 0 && Boolean(model) && !(Number(model.attachments ?? 0) & 1);
  }

  async function runUpload(job) {
    let discarded = false;
    try {
      const selected = owner() ?? await ensureSession(prompt.value);
      const sessionKey = `${selected.projectId}/${selected.sessionId}`;
      if (job.key !== sessionKey) {
        if (scopeKey() !== sessionKey) { discarded = true; return; }
        uploadJobs.delete(job.key);
        job.key = sessionKey;
        uploadJobs.set(sessionKey, job);
        onUploading(true);
        render();
      }
      while (job.batches.length && scopeKey() === job.key) {
        const batch = job.batches.shift();
        if (batch.queued) job.pending -= batch.images.length;
        for (const { file, mime } of batch.images) {
          if (scopeKey() !== job.key) { discarded = true; break; }
          let stored;
          try {
            stored = await uploadImage(selected.projectId,
              selected.sessionId, file, mime,
              { canContinue: () => scopeKey() === job.key });
          } catch (error) {
            if (scopeKey() === job.key) onError(error);
            else { discarded = true; break; }
          } finally {
            job.reserved -= 1;
          }
          if (!stored) continue;
          imageNames.remember(selected, stored.id, stored.file_name, stored.size);
          if (scopeKey() !== job.key) {
            discarded = true;
            // The response arrived after this editor moved away. Give the
            // unreferenced attachment to the same retrying cleanup path used
            // for removed queue images; a transient DELETE failure must not
            // leave it behind silently.
            onDiscardedUpload(selected, stored.id);
            break;
          }
          ids = [...ids, stored.id];
          onChange([...ids]);
          render();
        }
        render();
      }
    } catch (error) {
      if (scopeKey() === job.key) onError(error);
      else discarded = true;
    } finally {
      uploadJobs.delete(job.key);
      if (discarded || job.pending)
        toast(t("image.pendingCancelled", {},
          "会话已切换或保存失败，待添加图片未保存"), "error");
      onUploading(false);
      input.value = "";
      render();
    }
  }

  async function addFiles(files) {
    let candidates = [...files];
    if (!candidates.length) return;
    if (onFiles) {
      const ordinary = candidates.filter(candidate => !(candidate.mime ?? imageUploadType(candidate.file ?? candidate)));
      if (ordinary.length && !await onFiles(ordinary)) return;
      candidates = candidates.filter(candidate => Boolean(candidate.mime ?? imageUploadType(candidate.file ?? candidate)));
      if (!candidates.length) return;
    }
    if (removingCurrent()) {
      onError(selectionError("image.waitForCurrent",
        uiText("image.waitForCurrent", {}, "请等待当前图片操作完成后再添加")));
      return;
    }
    const job = currentUpload();
    // Creating an image-first task briefly marks the editor non-writable while
    // its session is being created. Already accepted uploads may still queue.
    if (!job && (!writable || prompt.readOnly || prompt.disabled)) { onError(imageError("image.readOnly",
      uiText("image.readOnly", {}, "当前会话不可添加图片"))); return; }
    if (!job && !imageCapable()) {
      onError(unsupportedModelError());
      return;
    }
    const images = [];
    let otherFiles = 0;
    let invalidSize = 0;
    for (const candidate of candidates) {
      const file = candidate.file ?? candidate;
      const mime = candidate.mime ?? imageUploadType(file);
      if (!mime) otherFiles += 1;
      else if (file.size === 0 || file.size > MAX_IMAGE_BYTES) invalidSize += 1;
      else images.push({ file, mime });
    }
    if (!images.length) {
      onError(otherFiles
        ? selectionError("image.typesOnly", uiText("image.typesOnly", {}, "仅支持 PNG、JPEG 和 WebP 图片"))
        : selectionError("image.maxSize", uiText("image.maxSize", {}, "请选择非空且不超过 8 MiB 的图片")));
      return;
    }
    if (images.length + ids.length + (job?.reserved ?? 0) > 4) {
      onError(selectionError("image.maxCount",
        uiText("image.maxCount", {}, "每条消息最多可添加 4 张图片")));
      return;
    }
    if (otherFiles) toast(t("image.skippedFiles", { count: otherFiles },
      `已跳过 ${otherFiles} 个非图片文件`));
    if (invalidSize) toast(t("image.skippedSize", { count: invalidSize },
      `已跳过 ${invalidSize} 张空白或超过 8 MiB 的图片`));
    if (job) {
      job.batches.push({ images, queued: true });
      job.reserved += images.length;
      job.pending += images.length;
      render();
      return;
    }
    const next = { key: scopeKey(), batches: [{ images, queued: false }],
      reserved: images.length, pending: 0 };
    uploadJobs.set(next.key, next);
    onUploading(true);
    render();
    void runUpload(next);
  }

  if (bindButton) button.addEventListener("click", () => {
    if (!imageCapable()) {
      onError(unsupportedModelError());
      return;
    }
    input.click();
  });
  input.addEventListener("change", () => {
    const restorePromptFocus = [button, input, document.body,
      document.documentElement].includes(document.activeElement);
    const files = [...(input.files ?? [])];
    // A rejected file should still trigger change when selected again.
    input.value = "";
    void addFiles(files);
    // The native picker can return focus to the hidden input or page root.
    // Keep keyboard entry available while upload continues, without moving
    // focus when another control already owns it.
    if (restorePromptFocus) prompt.focus({ preventScroll: true });
  });
  prompt.addEventListener("paste", (event) => {
    if (event.defaultPrevented) return;
    const images = onFiles ? imageTransferFiles(event.clipboardData) : pastedImages(event.clipboardData);
    if (!images.length) return;
    event.preventDefault();
    void addFiles(images);
  });
  composer.addEventListener("dragenter", (event) => {
    if (!hasDraggedFiles(event.dataTransfer)) return;
    dragDepth += 1;
    composer.setAttribute("data-drag-over", "");
  });
  composer.addEventListener("dragover", (event) => {
    if (!hasDraggedFiles(event.dataTransfer)) return;
    event.preventDefault();
    event.dataTransfer.dropEffect = "copy";
    composer.setAttribute("data-drag-over", "");
  });
  composer.addEventListener("dragleave", () => {
    if (dragDepth > 0) dragDepth -= 1;
    if (dragDepth === 0) clearDragTarget();
  });
  composer.addEventListener("drop", (event) => {
    if (!hasDraggedFiles(event.dataTransfer)) return;
    event.preventDefault();
    clearDragTarget();
    const files = imageTransferFiles(event.dataTransfer);
    if (!files.length) {
      onError(selectionError(onFiles ? "file.dropUnavailable" : "image.dropUnavailable",
        onFiles ? t("file.dropUnavailable") : uiText("image.dropUnavailable", {}, "无法读取拖放的文件，请使用“添加图片”选择")));
      return;
    }
    void addFiles(files);
  });
  // A file released outside the composer would otherwise replace the page in
  // some browsers, taking an unsent draft with it. Leave other drop targets
  // alone when they have already handled the event.
  for (const type of ["dragover", "drop"]) {
    window.addEventListener(type, (event) => {
      if (!hasDraggedFiles(event.dataTransfer) ||
          composer.contains(event.target)) return;
      clearDragTarget();
      if (event.defaultPrevented ||
          (event.target instanceof Element &&
            event.target.closest('input[type="file"]'))) return;
      event.preventDefault();
      if (type === "dragover") event.dataTransfer.dropEffect = "none";
    });
  }
  window.addEventListener("dragend", clearDragTarget);
  window.addEventListener("blur", clearDragTarget);
  subscribeLocale(render);

  render();
  return Object.freeze({
    get: () => [...ids],
    set(value) { ids = Array.isArray(value) ? [...value] : []; render(); },
    clear() { ids = []; render(); },
    isUploading: () => uploadingCurrent() || removingCurrent(),
    hasInFlight: () => Boolean(uploadJobs.size || removals.size),
    supportsCurrentModel: imageCapable,
    hasUnsupportedDraft,
    refresh: render,
    setWritable(value) { writable = Boolean(value); render(); },
  });
}

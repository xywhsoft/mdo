import { bindFileMenu, fileMenuItems, fileReference } from "./file-references.js";
import { currentLocale, setUiAttribute as writeUiAttribute, setUiText as writeUiText, uiMessage, t as uiText } from "../../i18n.js";

import { element as make, icon, iconButton, popupMenu } from "./controls.js";
import { createSourceView } from "./source-view.js";
import { fileEncoding, encodeFileText, fileBase64 } from "./file-codec.js";
import { renderSourceMarkdown } from "../../utils/source-markdown.js";
import { toast } from "../../utils/dom.js";
import { createFileActions, filePathKey, relocatedPath, fileParent } from "./file-actions.js";
import { createFileDrafts } from "./file-drafts.js";

const join = (path, name) => `${path.replace(/[\\/]$/, "")}/${name}`;
const name = path => path.split(/[\\/]/).at(-1);
const bytes = value => Uint8Array.from(atob(value), c => c.charCodeAt(0));
const failToast = error => toast(error.message || String(error), "error");
const EDIT_LIMIT = 1024 * 1024, VIEW_LIMIT = 2 * EDIT_LIMIT, IMAGE_LIMIT = 8 * EDIT_LIMIT;
const imageType = path => /\.png$/i.test(path) ? "image/png" : /\.jpe?g$/i.test(path) ? "image/jpeg" : /\.gif$/i.test(path) ? "image/gif" : /\.webp$/i.test(path) ? "image/webp" : "";

export async function mountFilesView(root, { panelId, sdk, context, params = {}, viewState = {}, signal, update, setDirty, addContext, openFile, fileEvents = new EventTarget() }) {
  root.classList.add("wb-files-view");
  const saved = viewState.files || {}, expanded = new Set(saved.expanded || []);
  const drafts = createFileDrafts({ context, panel: panelId }); let legacyDraft = null;
  let format = { encoding: "utf-8", bom: false, lineEnding: "\n" };
  let directory = saved.root || params.root || (await sdk.call("files.resolve", { path: ".", ...(context.project === "default" ? { prepare_default: true } : {}) }, { signal })).path;
  let hidden = Boolean(saved.hidden), file = null, draftRevision = "", text = "", decoder, readOffset = 0, binary = false, image = "", imageUrl = "", editing = false, dirty = false, loading = false, saving = false, conflict = false, missing = false, mutating = false, selectedEntry, editorPath = params.path, draftSource = saved.draft_path || "", draftFailed = false, treeDirty = false, source, watchTimer, searchTimer, saveTimer, treeTimer, sequence = 0, searchSequence = 0, watchAt = 0;
  const directories = new Map(), rowMenus = new Map();
  const bar = make("div", "wb-files-toolbar"), heading = make("span", "wb-file-path", uiMessage("modelConfig.file", {}, "文件")), body = make("div", "wb-files-body"), main = make("div", "wb-file-main"), content = make("div", "wb-file-content"), info = make("div", "wb-file-info"), tree = make("aside", "wb-file-tree"), treeHeading = make("div", "wb-tree-heading"), treeBody = make("div", "wb-tree-body"), search = make("input", "wb-file-search");
  const action = (glyph, label, run) => iconButton(glyph, label, run, failToast);
  const edit = action("compose", uiMessage("memory.editFile", {}, "编辑文件"), () => editFile()), save = action("download", uiMessage("ui.filesView.saveFile", {}, "保存文件"), () => saveFile()), quote = action("review", uiMessage("ui.panelManager.quoteInConversation", {}, "引用到对话"), () => quoteFile());
  const preview = action("file", uiMessage("ui.filesView.toggleMarkdownPreview", {}, "切换 Markdown 预览"), () => { main.dataset.markdown = main.dataset.markdown ? "" : "true"; renderContent(); });
  const showTree = action("folder", uiMessage("ui.filesView.toggleFileTree", {}, "切换文件树"), () => { tree.hidden = !tree.hidden; remember(); });
  const more = action("more", uiMessage("ui.filesView.moreFileActions", {}, "文件更多操作"), () => {}); writeUiAttribute(heading, "title", directory);
  const findBar = make("div", "wb-file-find"), find = make("input"), findStatus = make("span"); findBar.hidden = true; writeUiAttribute(find, "placeholder", uiMessage("ui.filesView.findInLoadedContent", {}, "查找已加载内容")); writeUiAttribute(find, "aria-label", find.placeholder);
  let findAt = -1, treeWidth = Math.max(150, Math.min(360, Number(saved.treeWidth) || 190));
  const moveTo = line => {
    if (editing) { const input = content.querySelector("textarea"), at = text.split("\n").slice(0, Math.max(0, Number(line) - 1)).join("\n").length; if (document.activeElement !== find) input?.focus(); input?.setSelectionRange(at, at); }
    else { if (main.dataset.markdown) { main.dataset.markdown = ""; renderContent(); } requestAnimationFrame(() => source?.go(line)); }
  };
  const findNext = () => {
    if (!find.value) return; findAt = text.indexOf(find.value, findAt + 1); if (findAt < 0) findAt = text.indexOf(find.value);
    writeUiText(findStatus, findAt < 0 ? uiMessage("ui.filesView.notFound", {}, "未找到") : uiMessage("ui.filesView.lineValue1", { value1: text.slice(0, findAt).split("\n").length }, "第 {value1} 行"));
    if (findAt >= 0) moveTo(text.slice(0, findAt).split("\n").length);
  };
  const showFind = () => { findBar.hidden = false; find.focus(); find.select(); };
  find.oninput = () => { findAt = -1; findNext(); }; find.onkeydown = event => { if (event.key === "Enter" && !event.isComposing) { event.preventDefault(); findNext(); } if (event.key === "Escape") { findBar.hidden = true; source?.root.focus(); } };
  findBar.append(find, findStatus, action("arrow-right", uiMessage("ui.terminalView.nextMatch", {}, "下一个匹配"), findNext), action("close", uiMessage("ui.filesView.closeFind", {}, "关闭查找"), () => { findBar.hidden = true; }));
  root.addEventListener("keydown", event => { if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "f") { event.preventDefault(); showFind(); } }, { signal });
  quote.onpointerdown = event => event.preventDefault();
  bar.append(heading, edit, save, quote, preview, showTree, more); main.append(content, info);
  writeUiAttribute(search, "placeholder", uiMessage("ui.filesView.searchFiles", {}, "搜索文件…")); writeUiAttribute(search, "aria-label", uiMessage("ui.filesView.searchProjectFiles", {}, "搜索项目文件"));
  const newEntry = action("plus", uiMessage("ui.filesView.newFileOrFolder", {}, "新建文件或文件夹"), () => {});
  treeHeading.append(make("span", "", name(directory) || directory), newEntry, action("refresh", uiMessage("ui.filesView.refreshDirectory", {}, "刷新目录"), () => refreshTree()));
  const separator = make("div", "wb-file-tree-resize"); separator.tabIndex = 0; separator.setAttribute("role", "separator"); writeUiAttribute(separator, "aria-label", uiMessage("ui.filesView.resizeDirectoryTree", {}, "调整目录树宽度")); separator.setAttribute("aria-orientation", "vertical"); tree.style.width = `${treeWidth}px`;
  let pointerX = 0, pointerWidth = 0;
  separator.onpointerdown = event => { pointerX = event.clientX; pointerWidth = treeWidth; separator.setPointerCapture(event.pointerId); event.preventDefault(); };
  const setTreeWidth = value => { treeWidth = Math.max(150, Math.min(360, Math.max(150, root.clientWidth - 150), value)); tree.style.width = `${treeWidth}px`; };
  separator.onpointermove = event => { if (separator.hasPointerCapture(event.pointerId)) setTreeWidth(pointerWidth + pointerX - event.clientX); };
  separator.onpointerup = event => { if (separator.hasPointerCapture(event.pointerId)) { separator.releasePointerCapture(event.pointerId); remember(); } };
  separator.onkeydown = event => { if (["ArrowLeft", "ArrowRight"].includes(event.key)) { event.preventDefault(); setTreeWidth(treeWidth + (event.key === "ArrowLeft" ? 20 : -20)); remember(); } };
  tree.append(separator, search, treeHeading, treeBody); body.append(main, tree); root.append(bar, findBar, body); tree.hidden = Boolean(saved.treeHidden);
  let previousWidth = 0; const sizing = new ResizeObserver(() => { const width = root.clientWidth; if (!width) return; if (width < 400 && width !== previousWidth && file) tree.hidden = true; previousWidth = width; }); sizing.observe(root);
  const currentPath = () => file?.path || "";
  const statePatch = () => ({ ...(editorPath ? { title: name(editorPath), params: { ...params, path: editorPath } } : {}), view_state: { ...viewState, files: { root: directory, expanded: [...expanded].slice(0, 256), hidden, selected: currentPath(), draft_path: draftSource, treeHidden: tree.hidden, treeWidth } } });
  const remember = (immediate = false) => {
    clearTimeout(saveTimer);
    const persist = () => !signal.aborted && update(statePatch()).catch(error => { if (!signal.aborted) failToast(new Error(uiText("ui.filesView.panelStateWasNotSavedValue1", { value1: error.message }, "面板状态未保存：{value1}"))); });
    if (immediate) return persist(); saveTimer = setTimeout(persist, 350);
  };
  const draft = () => {
    if (!dirty || !file) return true;
    try { drafts.write(currentPath(), { revision: draftRevision || file.revision, text, savedAt: Date.now() }); draftFailed = false; return true; }
    catch { draftFailed = true; writeUiText(info, uiMessage("ui.filesView.draftNotSavedLocallyYetKeepThisPageOpen", {}, "草稿暂未保存到本机；请保留页面并保存文件。")); return false; }
  };
  setDirty(() => dirty);
  const controls = () => {
    writeUiText(heading, currentPath() ? `${dirty ? "● " : ""}${name(currentPath())}` : uiMessage("modelConfig.file", {}, "文件")); writeUiAttribute(heading, "title", currentPath() || directory);
    edit.hidden = !file || binary || Boolean(image) || editing; edit.disabled = loading || mutating || !file || missing || file.size > EDIT_LIMIT;
    save.hidden = !editing; save.disabled = !dirty || loading || mutating || conflict || missing;
    newEntry.disabled = mutating;
    quote.disabled = !file || Boolean(image) || binary;
    preview.hidden = !file || !/\.md$/i.test(file.path) || editing;
  };
  const clearImage = () => { if (imageUrl) URL.revokeObjectURL(imageUrl); imageUrl = ""; };
  const renderContent = () => {
    source?.dispose(); source = null; content.replaceChildren(); controls();
    if (!file) { content.append(make("div", "wb-file-empty", uiMessage("ui.filesView.selectAFileFromTheDirectory", {}, "从目录中选择一个文件"))); return; }
    if (image) {
      const img = make("img", "wb-file-image"); img.src = imageUrl; img.alt = name(file.path);
      const zoom = make("input"); zoom.type = "range"; zoom.min = "25"; zoom.max = "200"; zoom.value = "100"; writeUiAttribute(zoom, "aria-label", uiMessage("ui.filesView.imageZoom", {}, "图片缩放")); zoom.oninput = () => { img.style.width = `${zoom.value}%`; img.style.maxWidth = "none"; };
      content.append(zoom, img); return;
    }
    if (binary) { content.append(make("p", "wb-file-empty", uiMessage("ui.filesView.binaryFileValue1Bytes", { value1: file.size.toLocaleString(currentLocale()) }, "二进制文件 · {value1} 字节"))); return; }
    if (editing) {
      const input = make("textarea", "wb-file-editor"); input.value = text; input.spellcheck = false; writeUiAttribute(input, "aria-label", uiMessage("ui.filesView.editValue1", { value1: name(file.path) }, "编辑 {value1}"));
      text = input.value;
      input.oninput = () => { text = input.value; dirty = true; draft(); controls(); };
      input.onkeydown = event => { if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "s") { event.preventDefault(); void saveFile().catch(failToast); } };
      content.append(input); return;
    }
    if (main.dataset.markdown) { const markdown = make("article", "wb-markdown-preview"); markdown.append(renderSourceMarkdown(text)); content.append(markdown); return; }
    source = createSourceView(text, file.path, { signal, line: params.line || 1 }); content.append(source.root);
  };
  const showInfo = () => {
    info.replaceChildren();
    if (!file) return;
    if (legacyDraft) info.append(action("refresh", uiMessage("ui.filesView.recoverLegacyDraftSourceDeviceUnknown", {}, "恢复旧版草稿（来源设备未记录）"), () => { text = legacyDraft.text; draftRevision = legacyDraft.revision; editing = dirty = true; conflict = draftRevision !== file.revision; legacyDraft = null; draft(); renderContent(); showInfo(); }));
    if (draftFailed) info.append(make("span", "wb-error", uiMessage("ui.filesView.draftHasNotBeenSavedLocallyKeepThisPage", {}, "草稿暂未保存到本机，请保留页面并保存文件。")));
    if (missing) { info.append(make("span", "wb-error", uiMessage("ui.filesView.theFileWasDeletedOrMovedCurrentContentAnd", {}, "文件已删除或移动；当前内容保留，未保存编辑仍是本机草稿。"))); }
    else if (conflict) {
      info.append(make("span", "wb-error", uiMessage("ui.filesView.theFileChangedExternallyYourEditsAreRetained", {}, "文件已被外部修改，编辑内容已保留。")), action("split", uiMessage("ui.filesView.compareDiskContent", {}, "比较磁盘内容"), () => compare()), action("refresh", uiMessage("ui.filesView.readFileFromDiskAgain", {}, "重新读取磁盘文件"), async () => {
        if (!confirm(uiMessage("ui.filesView.discardCurrentEditsAndUseTheVersionOnDisk", {}, "放弃当前编辑，使用磁盘上的版本？"))) return;
        try { drafts.clear(currentPath()); if (draftSource) drafts.clear(draftSource); } catch { /* Explicit discard also suppresses restoring this draft in the live view. */ }
        draftSource = "";
        dirty = false; await loadFile(file.path, { force: true, discardDraft: true });
      }));
    } else {
      info.append(make("span", "", uiMessage("ui.filesView.value1BytesValue2", { value1: file.size.toLocaleString(currentLocale()), value2: readOffset < file.size ? uiMessage("ui.filesView.value1BytesLoaded", { value1: readOffset.toLocaleString(currentLocale()) }, " · 已加载 {value1} 字节") : "" }, "{value1} 字节{value2}")));
      if (!editing && !image && !binary && readOffset < file.size && readOffset < VIEW_LIMIT) info.append(action("plus", uiMessage("ui.filesView.loadMoreOfThisFile", {}, "继续加载文件"), () => loadMore()));
      if (readOffset >= VIEW_LIMIT && readOffset < file.size) info.append(make("span", "", uiMessage("ui.filesView.previewCacheLimitReachedOpenTheFullFileIn", {}, "已达预览缓存上限；可在系统应用中打开完整文件。")));
    }
  };
  const readChunk = async (at, expected, path = file.path) => {
    const value = await sdk.call("files.read", { path, space: "native", offset: at, limit: 262144 }, { signal });
    if (value.revision !== expected) throw new Error(uiText("ui.filesView.theFileChangedDuringReadingReadItAgain", {}, "读取过程中，文件发生了变化，请重新读取。"));
    return value;
  };
  const loadMore = async () => {
    if (loading || !file || readOffset >= file.size) return;
    loading = true; const request = sequence;
    try {
      const value = await readChunk(readOffset, file.revision); if (request !== sequence || signal.aborted) return;
      readOffset = value.next;
      try { text += decoder.decode(bytes(value.base64), { stream: readOffset < file.size }); }
      catch { binary = true; renderContent(); showInfo(); throw new Error(uiText("ui.filesView.furtherDataCannotBeDecodedWithThisEncodingText", {}, "后续数据无法按文件编码解码，已停止文本预览。可在系统应用打开完整文件。")); }
      renderContent(); showInfo(); return true;
    } finally { if (request === sequence) { loading = false; controls(); } }
  };
  const loadFile = async (path, { force = false, discardDraft = false } = {}) => {
    if (saving) throw new Error(uiText("ui.filesView.theFileIsBeingSavedWaitBeforeSwitching", {}, "文件正在保存，请等待保存完成后再切换。"));
    if (dirty && !force && !confirm(uiMessage("ui.filesView.editsAreUnsavedReadOtherContentAnywayLocalDrafts", {}, "当前编辑尚未保存，仍要读取其他内容吗？本机草稿会保留。"))) return;
    if (dirty && !draft()) throw new Error(uiText("ui.filesView.theDraftCouldNotBeSavedSaveCurrentEdits", {}, "草稿未能保存，请先保存当前编辑后再切换文件。"));
    const fallbackDraft = !file || filePathKey(path) === filePathKey(file.path) ? draftSource : "";
    const request = ++sequence; loading = true; controls();
    try {
      const value = await sdk.call("files.read", { path, space: "native", offset: 0, limit: 262144 }, { signal });
      if (request !== sequence || signal.aborted) return;
      source?.dispose(); clearImage(); file = { ...value, path }; draftRevision = value.revision; text = ""; image = ""; binary = false; editing = false; dirty = false; conflict = false; missing = false; draftFailed = false; draftSource = fallbackDraft; readOffset = value.next; main.dataset.markdown = ""; selectedEntry = file; if (editorPath) editorPath = path;
      const buffer = bytes(value.base64), type = imageType(path);
      format = { ...fileEncoding(buffer), lineEnding: "\n" }; decoder = new TextDecoder(format.encoding, { fatal: true });
      if (type && file.size <= IMAGE_LIMIT) {
        const chunks = [buffer];
        while (readOffset < file.size) { const chunk = await readChunk(readOffset, file.revision); if (request !== sequence) return; chunks.push(bytes(chunk.base64)); readOffset = chunk.next; }
        const blob = new Blob(chunks, { type }), bitmap = await createImageBitmap(blob);
        if (request !== sequence || signal.aborted) { bitmap.close(); return; }
        const fits = bitmap.width * bitmap.height <= 16777216; bitmap.close();
        if (!fits) throw new Error(uiText("ui.filesView.imageExceeds16MillionPixelsAndCannotBePreviewed", {}, "图片超过 1600 万像素，无法在面板预览。"));
        imageUrl = URL.createObjectURL(blob); image = type;
      } else {
        try { text = decoder.decode(buffer, { stream: readOffset < file.size }); format.lineEnding = text.includes("\r\n") ? "\r\n" : text.includes("\r") ? "\r" : "\n"; binary = /\u0000/.test(text); } catch { binary = true; }
      }
      if (request !== sequence || signal.aborted) return;
      try {
        const stored = drafts.read(currentPath(), draftSource); legacyDraft = null;
        if (!discardDraft && !image && !binary && stored && typeof stored.text === "string" && stored.text.replace(/\r\n/g, "\n") !== text.replace(/\r\n/g, "\n") && stored.text.length <= EDIT_LIMIT) { text = stored.text; draftRevision = stored.revision; editing = true; dirty = true; conflict = draftRevision !== file.revision; draft(); }
        else if (!discardDraft && !stored) { const old = drafts.legacy(currentPath()); if (old && old.text.replace(/\r\n/g, "\n") !== text.replace(/\r\n/g, "\n")) legacyDraft = old; }
      } catch { /* The file remains readable when draft storage is unavailable. */ }
      renderContent(); showInfo(); if (root.clientWidth < 400) tree.hidden = true; await remember(true);
    } catch (error) { if (!signal.aborted && request === sequence) {
      let stored;
      if (error.status === 404) try { stored = drafts.read(path, fallbackDraft); } catch { /* Keep an unreadable draft; never overwrite it. */ }
      if (stored && typeof stored.text === "string" && stored.text.length <= EDIT_LIMIT) {
        clearImage(); image = ""; binary = false; file = { path, revision: stored.revision, size: 0, type: 1 }; draftRevision = stored.revision; text = stored.text; missing = true; dirty = editing = true; conflict = false; renderContent(); showInfo(); await remember(true);
      } else { content.replaceChildren(make("p", "wb-error", error.message)); info.replaceChildren(action("refresh", uiMessage("ui.filesView.readFileAgain", {}, "重新读取文件"), () => loadFile(path))); }
    } }
    finally { if (request === sequence) { loading = false; controls(); } }
  };
  const editFile = async () => {
    if (loading || mutating || missing || !file || file.size > EDIT_LIMIT || binary || image) return;
    const request = sequence;
    while (readOffset < file.size) { if (request !== sequence || !await loadMore()) return; }
    editing = true; renderContent(); content.querySelector("textarea")?.focus();
  };
  const locate = async line => {
    const target = Math.max(1, Math.floor(Number(line) || 1)), request = sequence;
    if (!file || image || binary) return;
    while (!editing && target > text.split("\n").length && readOffset < file.size && readOffset < VIEW_LIMIT) {
      if (request !== sequence || !await loadMore()) return;
    }
    if (request !== sequence || signal.aborted) return;
    if (target > text.split("\n").length) {
      info.prepend(make("span", "wb-error", readOffset < file.size ? uiMessage("ui.filesView.theTargetLineIsOutsideThePreviewCacheLocate", {}, "目标行超出预览缓存范围，请在外部编辑器中定位。") : uiMessage("ui.filesView.thisLineDoesNotExistInTheCurrentFile", {}, "文件当前版本没有该行。"))); return;
    }
    moveTo(target);
  };
  const saveFile = async () => {
    if (!dirty || loading || !file) return;
    if (mutating || missing) throw new Error(uiText("ui.filesView.theFileIsChangingOrWasRemovedYourEdits", {}, "文件正在变更或已被移除，编辑内容已保留，请先检查文件状态。"));
    if (conflict) throw new Error(uiText("ui.filesView.diskContentChangedCompareOrReloadItFirstYour", {}, "磁盘内容已改变，请先比较或重新读取；编辑草稿仍然保留。"));
    const encoded = encodeFileText(text, format);
    if (encoded.length > EDIT_LIMIT) throw new Error(uiText("ui.filesView.editsExceed1MibSaveThemWithAnExternal", {}, "编辑内容超过 1 MiB，请使用外部编辑器保存。"));
    loading = true; saving = true; controls();
    try {
      const saved = await sdk.call("files.write", { path: file.path, space: "native", revision: file.revision, base64: fileBase64(encoded) }, { signal });
      if (signal.aborted) return;
      file = { ...file, ...saved }; draftRevision = saved.revision; dirty = false; readOffset = file.size;
      try { drafts.clear(currentPath()); if (draftSource) drafts.clear(draftSource); } catch { /* A matching saved draft is ignored on reopen. */ }
      draftSource = ""; draftFailed = false; remember();
      showInfo(); controls(); toast(uiMessage("ui.filesView.fileSaved", {}, "文件已保存"), "success");
    } catch (error) { if (error.status === 412) { conflict = true; draft(); showInfo(); } throw error; }
    finally { loading = false; saving = false; controls(); }
  };
  const compare = async () => {
    const latest = await sdk.call("files.read", { path: file.path, space: "native", limit: 262144 }, { signal });
    const dialog = make("dialog", "wb-file-compare"), columns = make("div", "wb-file-compare-columns");
    for (const [label, value] of [[uiText("ui.filesView.yourEdits", {}, "你的编辑"), text], [uiText("ui.filesView.diskContentUpTo256Kib", {}, "磁盘内容（最多 256 KiB）"), latest.text || uiText("ui.filesView.thisRangeCannotBeShownAsCompleteUtf8", {}, "此范围无法作为完整 UTF-8 文本显示")]]) { const cell = make("section"), area = make("textarea"); area.readOnly = true; area.value = value; cell.append(make("h3", "", label), area); columns.append(cell); }
    dialog.append(columns, action("close", uiMessage("ui.filesView.closeComparison", {}, "关闭比较"), () => dialog.close())); document.body.append(dialog); dialog.showModal();
    dialog.addEventListener("close", () => dialog.remove(), { once: true }); signal.addEventListener("abort", () => dialog.remove(), { once: true });
  };
  const quoteFile = () => {
    if (!file) return;
    const selected = source?.selection() || (editing && (() => { const input = content.querySelector("textarea"); return input?.selectionEnd > input?.selectionStart ? { text: text.slice(input.selectionStart, input.selectionEnd), start: text.slice(0, input.selectionStart).split("\n").length } : null; })());
    if ((selected?.text.length || 0) > 32768) throw new Error(uiText("ui.filesView.selectionExceeds32KibSelectASmallerRange", {}, "选中内容超过 32 KiB，请缩小选择范围。"));
    addContext({ title: selected ? `${name(file.path)}:${selected.start}${selected.end > selected.start ? `-${selected.end}` : ""}` : name(file.path), source: file.path, context, content: `${missing ? uiText("ui.filesView.theFileWasRemovedTheFollowingContentIsFrom", {}, "文件已移除，以下内容来自界面缓存。\n") : ""}${selected?.text || uiText("ui.filesView.filePathValue1", { value1: file.path }, "文件路径：{value1}")}` });
  };
  const creationDirectory = () => selectedEntry && filePathKey(selectedEntry.path).startsWith(`${filePathKey(directory)}/`) ? selectedEntry.type === 2 ? selectedEntry.path : fileParent(selectedEntry.path) : directory;
  const fileActions = createFileActions({ sdk, context, signal, directory: () => directory, events: fileEvents,
    state: value => { mutating = value; root.toggleAttribute("aria-busy", value); controls(); },
    refresh: () => refreshTree({ keepSearch: true }),
    created: async (path, folder, metadata) => {
      if (folder) { expanded.add(path); selectedEntry = { ...metadata, path, type: 2 }; }
      await refreshTree({ keepSearch: true });
      if (!folder) { await loadFile(path); if (filePathKey(currentPath()) === filePathKey(path)) await editFile(); }
    },
  });
  const disposeRows = parent => { for (const [node, menu] of rowMenus) if (parent.contains(node) || !node.isConnected) { menu.dispose(); rowMenus.delete(node); } };
  const queueTreeRefresh = () => {
    treeDirty = true; clearTimeout(treeTimer); treeTimer = setTimeout(() => { if (!signal.aborted && !root.hidden) void refreshTree({ keepSearch: true }); }, 100);
  };
  let fileChanges = Promise.resolve();
  fileEvents.addEventListener("changed", event => { fileChanges = fileChanges.then(async () => {
    const change = event.detail; if (change.project !== context.project || signal.aborted) return;
    if (change.kind === "move") {
      const move = path => relocatedPath(path, change.path, change.destination, change.directory);
      directory = move(directory); const changedExpanded = [...expanded].map(move); expanded.clear(); changedExpanded.forEach(path => expanded.add(path));
      if (selectedEntry) selectedEntry = { ...selectedEntry, path: move(selectedEntry.path) };
      if (file && move(file.path) !== file.path) {
        const oldPath = file.path, oldDraft = draftSource || oldPath; file = { ...file, path: move(file.path) }; if (editorPath) editorPath = file.path;
        let savedDraft = false;
        if (dirty) savedDraft = draft();
        else try { drafts.write(file.path, drafts.own(oldPath, oldDraft) || { cleared: true }); savedDraft = true; } catch { /* Preserve the old clean marker as a fallback. */ }
        draftSource = savedDraft ? "" : oldDraft;
        writeUiAttribute(content.querySelector("textarea"), "aria-label", uiMessage("ui.filesView.editValue1", { value1: name(file.path) }, "编辑 {value1}"));
        clearTimeout(saveTimer); await update(statePatch());
        if (savedDraft) try { drafts.clear(oldPath); if (oldDraft !== oldPath) drafts.clear(oldDraft); } catch { /* Retain redundant draft data when cleanup fails. */ }
        controls(); showInfo();
      } else remember();
    } else if (change.kind === "remove" && file && relocatedPath(file.path, change.path, "", change.directory) !== file.path) { missing = true; draft(); showInfo(); controls(); }
    queueTreeRefresh();
  }).catch(error => { queueTreeRefresh(); controls(); showInfo(); if (!signal.aborted) failToast(error); }); }, { signal });
  const currentReference = () => file && fileReference(file.path, sdk, signal, "native", missing);
  heading.tabIndex = 0; bindFileMenu(heading, currentReference);
  const menus = [popupMenu(more, () => [
    { icon: "search", label: uiText("ui.filesView.findInLoadedContent", {}, "查找已加载内容"), disabled: !file || binary || Boolean(image), execute: showFind },
    { icon: "go-to", label: uiText("ui.filesView.goToLine", {}, "跳转到行…"), disabled: !file || binary || Boolean(image), execute: () => { const line = prompt(uiMessage("ui.filesView.enterLineNumber", {}, "输入行号"), "1"); if (line && /^\d+$/.test(line)) moveTo(line); } },
    ...(file ? fileMenuItems(currentReference()) : []),
    { icon: "rename", label: uiText("ui.filesView.renameFile", {}, "重命名文件…"), disabled: !file || missing || mutating, execute: () => fileActions.rename(file) },
    { icon: "trash", label: uiText("ui.filesView.deleteFile", {}, "删除文件…"), disabled: !file || missing || mutating, execute: () => fileActions.remove(file) },
    { icon: "file-plus", label: uiText("ui.filesView.newFile", {}, "新建文件…"), disabled: mutating, execute: () => fileActions.create(creationDirectory()) },
    { icon: "folder-plus", label: uiText("ui.filesView.newFolder", {}, "新建文件夹…"), disabled: mutating, execute: () => fileActions.create(creationDirectory(), true) },
    { icon: "eye", label: uiText("ui.filesView.showHiddenFiles", {}, "显示隐藏文件"), checked: hidden, execute: () => { hidden = !hidden; remember(); return refreshTree(); } },
    { icon: "folder-open", label: uiText("ui.filesView.openAnotherDirectory", {}, "打开其他目录…"), execute: async () => { const path = prompt(uiMessage("ui.filesView.enterTheDirectoryPathToBrowse", {}, "输入要浏览的目录路径"), directory); if (!path) return; directory = (await sdk.call("files.resolve", { path, space: "native" }, { signal })).path; expanded.clear(); remember(); return refreshTree(); } },
  ], { signal, onError: failToast }), popupMenu(newEntry, () => [
    { icon: "file-plus", label: uiText("ui.filesView.newFile", {}, "新建文件…"), disabled: mutating, execute: () => fileActions.create(creationDirectory()) },
    { icon: "folder-plus", label: uiText("ui.filesView.newFolder", {}, "新建文件夹…"), disabled: mutating, execute: () => fileActions.create(creationDirectory(), true) },
  ], { signal, onError: failToast })];
  const entryRow = (item, path, label = item.name, searching = false) => {
    const row = make("div", "wb-tree-entry"), line = make("div", "wb-tree-line"), button = make("button", "wb-tree-item"), children = make("div", "wb-tree-children"), entry = { ...item, path };
    button.type = "button"; writeUiAttribute(button, "title", path); button.dataset.path = path; button.append(icon(item.type === 2 ? "folder" : "file"), make("span", "wb-tree-label", label));
    const actions = action("more", uiMessage("ui.filesView.moreActionsValue1", { value1: label }, "更多操作：{value1}"), () => {}); actions.classList.add("wb-tree-actions");
    line.append(button, actions); row.append(line);
    const manage = () => [
      { icon: "rename", label: uiText("ui.filesView.rename", {}, "重命名…"), disabled: mutating, execute: () => fileActions.rename(entry) },
      { icon: "trash", label: uiText("ui.filesView.delete", {}, "删除…"), disabled: mutating, execute: () => fileActions.remove(entry) },
    ];
    const ref = fileReference(path, sdk, signal);
    rowMenus.set(row, popupMenu(actions, () => item.type !== 2 ? [...fileMenuItems(ref), ...manage()] : [
      { icon: "file-plus", label: uiText("ui.filesView.newFile", {}, "新建文件…"), disabled: mutating, execute: () => fileActions.create(path) },
      { icon: "folder-plus", label: uiText("ui.filesView.newFolder", {}, "新建文件夹…"), disabled: mutating, execute: () => fileActions.create(path, true) },
      ...manage(),
      { icon: "copy", label: uiText("ui.filesView.copyPath", {}, "复制路径"), execute: () => navigator.clipboard.writeText(path) },
    ], { signal, onError: failToast }));
    if (item.type === 2) line.oncontextmenu = event => { event.preventDefault(); selectedEntry = entry; actions.click(); };
    else bindFileMenu(line, () => { selectedEntry = entry; return ref; }, manage);
    button.onkeydown = event => { if (event.key === "F2" || event.key === "Delete") { event.preventDefault(); event.stopPropagation(); void (event.key === "F2" ? fileActions.rename(entry) : fileActions.remove(entry)).catch(failToast); } };
    if (item.type === 2) {
      children.hidden = !expanded.has(path); button.setAttribute("aria-expanded", String(!children.hidden)); if (!searching) row.append(children);
      button.onclick = () => {
        selectedEntry = entry;
        if (searching) { expanded.add(path); void refreshTree().catch(failToast); return; }
        children.hidden = !children.hidden; button.setAttribute("aria-expanded", String(!children.hidden));
        if (children.hidden) expanded.delete(path); else { expanded.add(path); void populate(children, path).catch(failToast); } remember();
      };
      if (!searching && !children.hidden) queueMicrotask(() => { if (row.isConnected) void populate(children, path).catch(failToast); });
    } else { button.onclick = () => { selectedEntry = entry; void loadFile(path).catch(failToast); }; button.ondblclick = () => void openFile(path).catch(failToast); }
    return row;
  };
  const populate = async (parent, path, reset = true) => {
    const request = Symbol(); parent.request = request;
    const old = reset ? { next: 0, revision: undefined } : parent.page;
    let page;
    try { page = await sdk.call("files.directory", { path, space: "native", offset: old.next, limit: 128, hidden, ...(old.revision ? { revision: old.revision } : {}) }, { signal }); }
    catch (error) { if (!signal.aborted && parent.request === request && parent.isConnected) throw error; return; }
    if (signal.aborted || parent.request !== request || !parent.isConnected) return;
    if (reset) {
      disposeRows(parent); for (const [key, value] of directories) if (value.node !== parent && (!value.node.isConnected || parent.contains(value.node))) directories.delete(key);
      parent.replaceChildren();
    } else parent.querySelector(":scope > .wb-tree-more")?.remove();
    parent.page = { next: page.next, revision: page.revision }; directories.set(path, { node: parent, revision: page.revision });
    for (const item of page.items.sort((a, b) => Number(b.type === 2) - Number(a.type === 2) || a.name.localeCompare(b.name))) parent.append(entryRow(item, join(path, item.name)));
    if (page.more) { const next = action("plus", uiMessage("ui.filesView.loadMoreFiles", {}, "加载更多文件"), () => populate(parent, path, false)); next.classList.add("wb-tree-more"); parent.append(next); }
  };
  const runSearch = async (query, request) => {
    try {
      const result = await sdk.call("files.search", { path: directory, space: "native", query, hidden, limit: 100 }, { signal });
      if (signal.aborted || request !== searchSequence) return;
      treeBody.request = Symbol(); disposeRows(treeBody); treeBody.replaceChildren();
      for (const item of result.items) treeBody.append(entryRow(item, join(directory, item.path), item.path, true));
      if (!result.items.length) treeBody.append(make("p", "", uiMessage("ui.filesView.noMatchingFiles", {}, "未找到匹配文件")));
      if (result.incomplete) treeBody.append(make("p", "wb-file-search-note", uiMessage("ui.filesView.searchDidNotCoverAllDirectoriesOrReachedIts", {}, "搜索尚未覆盖全部目录或达到结果上限，请缩小搜索范围。")));
      return true;
    } catch (error) { if (!signal.aborted && request === searchSequence) { disposeRows(treeBody); treeBody.replaceChildren(make("p", "wb-error", error.message)); } return false; }
  };
  const refreshTree = async ({ keepSearch = false } = {}) => {
    treeDirty = false; clearTimeout(treeTimer); clearTimeout(searchTimer); const request = ++searchSequence;
    writeUiText(treeHeading.querySelector("span"), name(directory) || directory);
    if (keepSearch && search.value.trim()) return runSearch(search.value.trim(), request);
    search.value = "";
    try { await populate(treeBody, directory); return true; } catch (error) { if (!signal.aborted) { disposeRows(treeBody); treeBody.replaceChildren(make("p", "wb-error", error.message), action("refresh", uiMessage("ui.filesView.readDirectoryAgain", {}, "重新读取目录"), () => refreshTree())); } return false; }
  };
  search.oninput = () => {
    clearTimeout(searchTimer); const query = search.value.trim(), request = ++searchSequence; treeBody.request = Symbol();
    searchTimer = setTimeout(() => { void (query ? runSearch(query, request) : refreshTree()); }, 250);
  };
  const watch = async () => {
    try {
      if (!root.hidden && !loading && !mutating) {
        const visible = [...directories].filter(([, value]) => value.node.isConnected && !value.node.closest("[hidden]"));
        const checking = visible.length ? Array.from({ length: Math.min(16, visible.length) }, (_, index) => visible[(watchAt + index) % visible.length]) : []; watchAt += 16;
        const before = file && { path: file.path, revision: file.revision }, paths = [...new Set([...(before ? [before.path] : []), ...checking.map(([path]) => path)])];
        if (!paths.length) return;
        const result = await sdk.call("files.inspect", { paths, space: "native" }, { signal }); if (signal.aborted || loading || mutating) return;
        const records = new Map(result.map(item => [item.path, item]));
        if (before && file?.path === before.path && file.revision === before.revision) {
          const metadata = records.get(before.path);
          if (!metadata) throw new Error(uiText("ui.filesView.incompleteFileStatusResponseOriginalContentIsRetained", {}, "文件状态回应不完整，已保留原有内容。"));
          if (metadata.status === 404) { missing = true; draft(); showInfo(); controls(); }
          else if (metadata.error) { writeUiText(info, uiMessage("ui.filesView.fileStatusUnavailableContentIsRetainedValue1", { value1: metadata.error }, "文件状态暂不可用，内容已保留：{value1}")); }
          else if (missing || metadata.revision !== file.revision) { missing = false; if (dirty) { conflict = true; showInfo(); controls(); } else await loadFile(file.path, { force: true }); }
        }
        for (const [path, value] of checking) {
          if (directories.get(path) !== value || !value.node.isConnected) continue;
          const metadata = records.get(path);
          if (!metadata) continue;
          if (metadata.error) { let note = value.node.querySelector(":scope > .wb-tree-unavailable"); if (!note) { note = make("p", "wb-tree-unavailable"); value.node.prepend(note); } writeUiText(note, uiMessage("ui.filesView.directoryStatusUnavailableValue1", { value1: metadata.error }, "目录状态暂不可用：{value1}")); value.failed = true; }
          else if (value.failed || metadata.revision !== value.revision) {
            if (value.node === treeBody) { value.failed = true; if (await refreshTree({ keepSearch: true })) { value.revision = metadata.revision; value.failed = false; } break; }
            else await populate(value.node, path);
          }
        }
      }
    } catch (error) { if (!signal.aborted) { writeUiText(info, uiMessage("ui.filesView.fileStatusUnavailableValue1", { value1: error.message }, "文件状态暂不可用：{value1}")); } }
    finally { if (!signal.aborted) watchTimer = setTimeout(watch, 2500); }
  };
  signal.addEventListener("abort", () => { clearTimeout(watchTimer); clearTimeout(searchTimer); clearTimeout(saveTimer); clearTimeout(treeTimer); draft(); clearImage(); source?.dispose(); sizing.disconnect(); menus.forEach(menu => menu.dispose()); disposeRows(treeBody); }, { once: true });
  controls(); renderContent(); await refreshTree();
  if (params.path || saved.selected) await loadFile(params.path || saved.selected, { force: true });
  if (params.edit && !editing && !signal.aborted) await editFile();
  if (params.line > 1 && !signal.aborted) await locate(params.line);
  if (!signal.aborted) void watch();
  return { locate, edit: editFile, visible(shown) { if (shown && treeDirty) void refreshTree({ keepSearch: true }); } };
}

import { t as uiErrorText, uiMessage, setUiText as writeUiText, setUiAttribute as writeUiAttribute, t as uiText, loadLocale, subscribeLocale, t } from "./i18n.js";

import { createDeliveryCenters } from "./features/shell/delivery-centers.js";
import { createSkillAuthoringDraft } from "./features/settings/skill-authoring.js";
import { liveConnection } from "./api/live.js";
import { uploadImageWithRecovery } from "./api/image-upload.js";
import { isTransientReadError, conversationContinuing, needsRecoveryCard } from "./api/read-recovery.js";
import { isRemoteTarget, targetState, subscribeTarget, setTargetSwitchGuard } from "./api/target.js";
import { createRemotePanel } from "./features/settings/remote-panel.js";
import { createResourcePanels } from "./features/settings/resource-panels.js";
import { createDeviceTransferPanel } from "./features/transfers/device-transfer-panel.js";
import { createAccount } from "./features/account/account.js";
import { mountIcons } from "./components/icons.js";
import { bootstrapStore, loadBootstrap } from "./state/bootstrap.js";
import {
  sessionsStore, sessionDetailStore, loadSessions, loadSession, readSession, createSession,
  patchSession, trashSession, purgeSession, restoreSession, loadSessionHistory, forkSession,
  truncateSession, clearSession, loadSessionTranscript,
} from "./state/sessions.js";
import { modelsStore, agentsStore, projectsStore, loadCatalogs, loadModels, loadAgents, loadProjects, recoverCatalogs } from "./state/catalogs.js";
import {
  settingsStore, loadSettings, recoverSettings, previewSettings, applySettings,
  resumeSettingsLocaleInitialization, applyAppearance,
} from "./state/settings.js";
import {
  tasksStore, taskDetailStore, artifactPreviewStore, loadTasks,
  refreshSelectedTask,
} from "./state/tasks.js";
import { runsStore, loadRuns, startRun, readRun, cancelRun } from "./state/runs.js";
import { approvalsStore, loadApprovals, selectApprovals, clearApprovals } from "./state/approvals.js";
import { asksStore, selectAsks, clearAsks, refreshSelectedAsks } from "./state/asks.js";
import { recoveryStore, selectRecovery, loadRecovery, readRecovery } from "./state/recovery.js";
import { navigation } from "./state/navigation.js";
import { createSessionList } from "./features/sessions/session-list.js";
import { createSessionSearch } from "./features/sessions/session-search.js";
import { createSidebarManagement, sidebarOwner, chooseHandoff } from "./features/sessions/sidebar-management.js";
import { prepareHandoff } from "./features/sessions/handoff.js";
import { createSessionActionMenu } from "./features/sessions/session-action-menu.js";
import { createSessionHistoryRead } from "./features/sessions/session-history-read.js";
import { rememberSessionActionFocus } from "./features/sessions/session-action-focus.js";
import { sessionActionDialogCopy, sessionActionToast, sessionForkTitle } from "./features/sessions/session-actions.js";
import { SESSION_TITLE_UTF8_LIMIT, sessionTitleUtf8Bytes } from "./features/sessions/session-title.js";
import { formatSessionMarkdown, sessionMarkdownFilename } from "./features/sessions/session-export.js";
import { loadSessionMarkdownImages } from "./features/sessions/session-export-images.js";
import { createSessionBackupExport, saveBackupFile } from "./features/sessions/session-backup-export.js";
import { createSessionBackupImport } from "./features/sessions/session-backup-import.js";
import { createProjectDialog } from "./features/sessions/project-dialog.js";
import { createDirectoryPicker } from "./features/sessions/directory-picker.js";
import { timelineStore, selectTimeline, clearTimeline, refreshSelectedTimeline, reloadSelectedTimeline, watchTimelineRun,
  loadOlderTimeline, loadOlderConversationIndex, revealConversationTurn, readConversation } from "./features/chat/timeline-store.js";
import { todoStore, selectTodo, clearTodo, refreshSelectedTodo } from "./state/todo.js";
import { createAgentThreads } from "./features/chat/agent-threads.js";
import { createTimelineView } from "./features/chat/timeline.js";
import { createQueueGate } from "./features/chat/queue-gate.js";
import { runAwaitingRelease, runStorageWaitKey } from "./features/chat/run-finishing.js";
import { modelWaitKey } from "./features/chat/model-retry.js";
import { createResourceRefresh } from "./features/shell/resource-refresh.js";
import { createRunStopController, resolvesRunStopError, createRunObservation, applySubmissionCancellation, composerStopTarget } from "./features/chat/run-stop-controller.js";
import { createRunPollRead } from "./features/chat/run-poll-read.js";
import { createSubmissionCoordinator } from "./features/chat/submission-coordinator.js";
import { submissionHistoryIds } from "./features/chat/submission-state.js";
import { createMessageEditDialog } from "./features/chat/message-edit-dialog.js";
import { runMessageReplacement } from "./features/chat/message-replacement.js";
import { createHistorySearch } from "./features/chat/history-search.js";
import { createConversationSearch } from "./features/chat/conversation-search.js";
import { createConversationDocks } from "./features/chat/conversation-docks.js";
import { createPromptQueue } from "./features/chat/prompt-queue.js";
import { createDraftStore } from "./features/chat/draft-store.js";
import { createCompositionTracker } from "./utils/composition.js";
import { createProjectDraftSelection } from "./features/chat/project-draft-selection.js";
import { createSubmissionTimeline } from "./features/chat/submission-timeline.js";
import { createSubmissionController } from "./features/chat/submission-controller.js";
import { createNewTaskController, taskTitle } from "./features/chat/new-task-controller.js";
import { createNewTaskComposerFocus } from "./features/chat/new-task-composer-focus.js";
import { imageNames } from "./features/chat/image-names.js";
import { createComposerImages, unsupportedModelError } from "./features/chat/composer-images.js";
import { composerContinuation, renderComposerAction } from "./features/chat/composer-action.js";
import { createComposerProject } from "./features/chat/composer-project.js";
import { createImagePreview } from "./features/chat/image-preview.js";
import { createSlashCommands } from "./features/chat/slash-commands.js";
import { createApplicationUi } from "./features/shell/application-sdk.js";
import { applyCommandActions } from "./features/chat/command-actions.js";
import { expandMcpCommand, expandMcpArguments } from "./features/chat/mcp-context.js";
import { openMcpAvailability } from "./features/chat/mcp-availability.js";
import { expandSkillSelection } from "./features/chat/skill-selection.js";
import { createFileMentions } from "./features/chat/file-mentions.js";
import { createComposerContext } from "./features/chat/composer-context.js";
import { newPromptContext } from "./features/chat/prompt-context.js";
import { createComposerAddMenu } from "./features/chat/composer-add-menu.js";
import { createSessionMentions } from "./features/chat/session-mentions.js";
import { createSelectionQuote } from "./features/chat/selection-quote.js";
import { createFileImporter, uploadLeaf } from "./features/chat/composer-files.js";
import { createRequestRecovery } from "./api/request-recovery.js";
import { createPromptHistory } from "./features/chat/prompt-history.js";
import { loadCommands, parseCommand, runCommand } from "./features/chat/extension-commands.js";
import { parseSkillSelection } from "./features/chat/skill-selection.js";
import { trackComposerMenuRoom } from "./features/chat/composer-menu-room.js";
import { createComposerProfile } from "./features/chat/composer-profile.js";
import { createComposerAgent, agentLabel } from "./features/chat/composer-agent.js";
import { createComposerControls, needsModelSetup } from "./features/chat/composer-controls.js";
import { createTokenMeter } from "./features/chat/token-meter.js";
import { createTaskPopover } from "./features/tasks/task-popover.js";
import { createTaskDialog } from "./features/tasks/task-dialog.js";
import { createRecoveryDock } from "./features/chat/recovery-dock.js";
import { createGoals } from "./features/chat/goals.js";
import { recoveryMatchesWorkspace } from "./features/approvals/recovery-decisions.js";
import { createServiceSettings } from "./features/settings/service-settings.js";
import { createWebSearchSettings } from "./features/settings/web-search-settings.js";
import { openAboutWindow } from "./features/settings/about-window.js";
import { createSchedulePanel } from "./features/schedules/schedule-panel.js";
import { createProjectManagement, openProjectDirectory } from "./features/projects/project-management.js";
import { createMemoryManagement } from "./features/settings/memory-management.js";
import { openMemoryPanel, openMemoryDirectory } from "./features/settings/memory-panel.js";
import { createProjectPurgeConfirmation } from "./features/settings/project-purge-confirmation.js";
import { createProjectPurgeRecovery } from "./features/settings/project-purge-recovery.js";
import { createProjectPurgeRecoveryPanel } from "./features/projects/project-purge-recovery-panel.js";
import { createKeyboardShortcuts } from "./features/shell/keyboard-shortcuts.js";
import { createThemeToggle } from "./features/shell/theme-toggle.js";
import { createRunNotifications } from "./features/shell/run-notifications.js";
import { startWorkspaceNavigation } from "./features/shell/workspace-startup.js";
import { createStartupIntent } from "./features/shell/startup-intent.js";
import { createAndroidShares } from "./features/sharing/android-shares.js";
import { focusSessionComposerAfterNavigation } from "./features/shell/session-composer-focus.js";
import { createProjectSwitcher } from "./features/shell/project-switcher.js";
import { createSessionMetadataSync } from "./features/shell/session-metadata-sync.js";
import { createSessionLoadNotice } from "./features/shell/session-load-notice.js";
import { waitForSelectedDetail } from "./features/shell/session-detail-wait.js";
import { createPaneLayout } from "./features/shell/pane-layout.js";
import { trackMobileViewport } from "./features/shell/mobile-viewport.js";
import { api, ApiError, setApiWriteGuard, currentPageWriteToken, setApiWriteConflictHandler, setApiNetworkErrorHandler, hasPendingApiWrites } from "./api/client.js";
import { clear, element, errorMessage, isImeKey, refreshRelativeTimes, toast } from "./utils/dom.js";

import { copyText } from "./utils/clipboard.js";
import { modelLoginBlock } from "./utils/models.js";
import { modelErrorMessage } from "./utils/model-errors.js";

const $ = (selector) => {
  const node = document.querySelector(selector);
  if (!node) throw new Error(`Missing UI element: ${selector}`);
  return node;
};

function terminalState(run) {
  return Boolean(run?.terminal);
}

const RUN_STATE_LABEL = Object.freeze({
  created: ["run.created", uiText("run.created", {}, "准备中")],
  running: ["run.running", uiText("timeline.running", {}, "运行中")],
  succeeded: ["run.succeeded", uiText("run.succeeded", {}, "已完成")],
  failed: ["run.failed", uiText("run.failed", {}, "运行失败")],
  cancelled: ["run.cancelled", uiText("timeline.stopped", {}, "已停止")],
  timed_out: ["run.timedOut", uiText("run.timedOut", {}, "已超时")],
  archived: ["run.archived", uiText("shell.status.archived", {}, "已归档")],
  trash: ["run.trash", uiText("shell.status.trash", {}, "回收站")],
  loading: ["run.loading", uiText("run.loading", {}, "载入中")],
  unavailable: ["sessionLoad.failedTitle", uiText("sessionLoad.failedTitle", {}, "任务暂时无法载入")],
});

function runStateText(state) {
  const [key, fallback] = RUN_STATE_LABEL[state] ?? ["run.ready", uiText("run.ready", {}, "就绪")];
  return t(key, {}, fallback);
}

export async function boot() {
  mountIcons();
  const entryHash = location.hash;
  const startupIntent = createStartupIntent({ root: $("#app-shell"), navigation });
  const purgeRecovery = createProjectPurgeRecovery({ transport: api,
    getWriteToken: currentPageWriteToken,
    onReload(projectId) {
      const saved = history.state?.mdoWorkspace;
      const route = navigation.get();
      // Leave only a known purged project. A host restart must keep the
      // selected conversation and its saved draft instead of opening Home.
      const url = projectId && route.view === "workspace" && route.projectId === projectId
        ? "#/" : location.href;
      history.replaceState({ ...history.state,
        ...(projectId && saved?.projectId === projectId ? { mdoWorkspace: null } : {}) }, "", url);
      window.location.reload();
    },
    async beforePrepare() {
      if (localPurgeBusy()) throw new ApiError(uiErrorText("error.detail.waitForLocalOperations", {}, "Wait for local operations"), { code: "purge_client_busy" });
      if (!await draftStore.flushAll()) throw new ApiError(uiErrorText("error.detail.saveOrCopyLocalDrafts", {}, "Save or copy local drafts"), { code: "purge_draft_unsaved" });
      if (localPurgeBusy()) throw new ApiError(uiErrorText("error.detail.waitForLocalOperations", {}, "Wait for local operations"), { code: "purge_client_busy" });
    },
    canComplete: () => !localPurgeBusy() && !draftStore.hasUnsaved(),
  });
  setApiWriteConflictHandler((error) => purgeRecovery.markWriteConflict(error));
  setApiNetworkErrorHandler(() => { if (!isRemoteTarget()) liveConnection.recheck(); });
  setApiWriteGuard((request) => /^\/update(?:\/(?:download|install|exit))?$/.test(request.path) ||
    purgeRecovery.allowsWrite(request));
  // Check portable recovery before restored drafts migrate or dispatch.
  // Keep writes gated, but let history and local input initialize while this
  // bounded continuity read recovers. It never executes a removal request.
  void purgeRecovery.refresh();

  const shell = $("#app-shell");
  const mobileLayout = window.matchMedia("(max-width: 760px)");
  trackMobileViewport(shell, mobileLayout);
  const prompt = $("#prompt");
  let composerContext = null;
  let inlineContext = null, inlineFiles = null, inlineSessions = null, inlineSlash = null;
  let messageEditingKey = "";
  const newTaskComposerFocus = createNewTaskComposerFocus({ prompt, navigation });
  const composer = $("#composer");
  trackComposerMenuRoom(composer);
  const send = $("#send");
  let recoveryDock;
  const modelSwitchDialog = $("#model-switch-dialog");
  let modelSwitchOffer = null;
  let modelHandoff = null;
  let sendBlockedByState = true;
  let submissionTimeline = null;
  let submissionCoordinator = null;
  let displayedRun = null;
  const observeRun = createRunObservation(() => JSON.stringify([targetState().selected, currentPageWriteToken()]));
  const composerError = $("#composer-error");
  let composerErrorState = null;
  const composerHint = $("#composer-hint");
  const composerProfileStatus = $("#composer-profile-status");
  const composerProfileReset = $("#composer-profile-reset");
  const draftStatus = $("#draft-status");
  let draftError = null;
  let draftErrorOperation = "save";
  let localServiceReconnecting = false;
  function renderDraftStatus() {
    draftStatus.hidden = !draftError || Boolean(bootstrapFailure()) ||
      (localServiceReconnecting && draftError.code === "network_error");
    const reason = draftError ? errorMessage(draftError) : "";
    writeUiText(draftStatus, draftErrorOperation === "confirm" && draftError
      ? uiMessage("draft.saveUnconfirmed", { reason: errorMessage(draftError.confirmationError ?? draftError) },
        "暂时无法确认草稿保存结果，输入已保留：{reason}")
      : draftError ? uiMessage(draftErrorOperation === "read"
      ? "draft.readFailed" : "draft.saveFailed", { error: reason },
      draftErrorOperation === "read" ? `无法读取草稿，输入已保留：${reason}`
        : `草稿未保存：${reason}`) : "");
  }
  const runStatus = $("#run-status");
  const runtimeState = $("#runtime-state");
  const runtimeLabel = $("#runtime-label");
  const sessionTitle = $("#session-title");
  const sessionSubtitle = $("#session-subtitle");
  const mobileTitle = $("#mobile-session-title");
  const mobileMeta = $("#mobile-session-meta");
  const exportButtons = [$("#export-session"), $("#export-session-mobile")];
  const mobileActivity = $("#mobile-activity-dot");
  const settingsWorkspace = $("#settings-workspace");
  const schedulesWorkspace = $("#schedules-workspace");
  const skipLink = $(".skip-link");
  skipLink.addEventListener("click", (event) => {
    // Content anchors share the hash with the router; move focus without
    // replacing the current conversation or utility page route.
    const target = document.getElementById(skipLink.getAttribute("href").slice(1));
    if (!target) return;
    event.preventDefault();
    target.focus({ preventScroll: true });
    target.scrollIntoView({ block: "nearest" });
  });
  const agentWorkspaceRegions = [$(".workspace-header"), $(".conversation"), $(".composer-region")];
  let settingsActive = false;
  let schedulesActive = false;
  let paneLayout = null;
  let sessionWritable = true;
  let selectedSessionStatus = "active";
  let activeRun = null;
  let stoppedRecoveryOwner = null;
  let stoppedRecoveryRequest = null;
  let continuationRequest = null;
  const runPollReads = createRunPollRead({ read: readRun });
  const missingRunReads = createRunPollRead({ read: readRun });
  let missingRunId = "";
  const readRunForMonitor = owner => runPollReads.read(owner);
  const canManageSessions = () => !purgeRecovery.isPaused() && !localServiceReconnecting &&
      (!isRemoteTarget() || (targetState().connected && !targetState().runtimeChanged &&
        targetState().selected.mode === "control"));
  const runStops = createRunStopController({ cancel: cancelRun, read: readRun,
    canWrite: canManageSessions,
    onChange: () => setRun(activeRun),
    onAccepted: onRunStopAccepted,
    onError(error, owner) {
      if (error?.code === "run_stop_invalid_response")
        error = localComposerError("error.invalidResponse", "", error.code);
      error.runStopOwner = owner;
      const route = navigation.get();
      if (route.projectId === owner.project_id && route.sessionId === owner.session_id)
        showComposerError(error);
      else toast(errorMessage(error), "error");
    },
  });
  let runMonitor = 0;
  let selectedKey = "";
  let selectedDraftKey = "";
  let lastWorkspaceProjectId = "";
  let creatingSessionKey = "";
  let migratedDraftTarget = "";
  let skipLegacyDraftCapture = false;
  let tasksTimer = 0;
  let tasksDelay = 0;
  let runsTimer = 0;
  let resourceRefresh = null;
  let sessionTimer = 0;
  let approvalsTimer = 0;
  let routeVersion = 0;
  let routeSignature = "";
  let messageActionBusy = false;
  let pendingForkComposerFocus = "";
  let themeToggleBusy = false;
  let composerAttachments = [];
  const promptComposition = createCompositionTracker(prompt);
  let composerImages = null;
  let composerFileImports = null;
  let newTaskController = null;
  let projectDraftSelection = null;
  let shortcuts;
  const queueBlocked = createQueueGate();
  // A cancelled run can remain nonterminal through several polls. Avoid
  // repeating DELETE while its persisted priority queue item is still waiting.
  const priorityCancelAttempts = new Set();

  function focusForkComposerWhenReady() {
    if (!pendingForkComposerFocus) return;
    const route = navigation.get();
    if (route.view !== "workspace" ||
        `${route.projectId}/${route.sessionId}` !== pendingForkComposerFocus) {
      pendingForkComposerFocus = "";
      return;
    }
    const session = sessionDetailStore.get().data;
    if (!session || `${session.project_id}/${session.id}` !== pendingForkComposerFocus ||
        prompt.disabled) return;
    // Navigation removes the original action. Keep a user's newer focus choice.
    if (document.activeElement === document.body ||
        !document.activeElement?.isConnected) prompt.focus();
    pendingForkComposerFocus = "";
  }

  function submittingCurrent() {
    return Boolean(!navigation.get().sessionId && newTaskController?.isBusy());
  }

  function localPurgeBusy() {
    return hasPendingApiWrites() || Boolean(modelHandoff) || messageActionBusy || Boolean(messageEditingKey) ||
      composerImages?.hasInFlight() || composerFileImports?.hasInFlight() || composerProfile.hasInFlight() || composerAgent?.isBusy() ||
      submissionController?.hasInFlight() || promptQueue.hasInFlight() ||
      newTaskController?.isBusy() || newTaskController?.isPreparing() || newTaskController?.isMigrating();
  }

  const directoryPicker = createDirectoryPicker();
  const projectDialog = createProjectDialog({
    dialog: $("#project-dialog"), form: $("#project-form"),
    error: $("#project-error"), submit: $("#create-project"), modelsStore,
    browse: $("#project-browse"), status: $("#project-status"),
    directoryPicker,
    folderUI: { zone: $("#project-folder-zone"), summary: $("#project-folder-summary"),
      empty: $("#project-folder-empty"), name: $("#project-folder-name"), path: $("#project-folder-path"),
      clear: $("#project-folder-clear"), browseLabel: $("#project-browse-label"), options: $("#project-options") },
    onManage(action, project, origin) {
      if (action === "unregister") projectManagement.openUnregister(project, origin);
      if (action === "purge") projectManagement.openPreview(project, origin);
    },
    onCreated(project) {
      navigation.newTask(project.id);
      sessionList.revealProject(project.id);
      closeDrawers();
      prompt.focus();
    },
  });
  $("#close-project-dialog").addEventListener("click", () => $("#project-dialog").close());
  $("#cancel-project").addEventListener("click", () => $("#project-dialog").close());

  let cancelSessionComposerFocus = () => {};
  const management = createSidebarManagement({ writable: canManageSessions,
    afterChange(kind, session, result) {
      if (kind === "purge") draftStore.forgetSession(`${session.project_id}/${session.id}`);
      const selected = navigation.workspace();
      if (selected.projectId !== session.project_id || selected.sessionId !== session.id) return;
      if (kind === "trash" || kind === "purge") navigation.newTask(session.project_id, { replace: true });
      else { sessionDetailStore.setData(result); void refreshSelectedQueue(); }
    },
  });
  const sessionList = createSessionList({
    writable: canManageSessions, onBatch: management.batch,
    container: $("#session-list"),
    count: $("#session-count"),
    searchButton: $("#open-session-search"),
    store: sessionsStore,
    projectsStore, runsStore,
    filter: $("#session-status-filter"),
    navigation,
    onSelect(session, event) {
      const mobileKeyboardSelection = mobileLayout.matches && event.detail === 0;
      cancelSessionComposerFocus();
      navigation.select(session.project_id, session.id);
      closeDrawers();
      // Desktop keyboard navigation stays in the list. A mobile keyboard
      // selection closes the drawer, so hand focus to the composer instead.
      if (mobileKeyboardSelection || (!mobileLayout.matches && event.detail > 0))
        cancelSessionComposerFocus = focusSessionComposerAfterNavigation({
          navigation, sessionDetailStore, prompt,
          projectId: session.project_id, sessionId: session.id,
          origin: mobileKeyboardSelection ? $("#open-sidebar") : event.currentTarget,
        });
    },
    onAction: handleSessionAction,
    onAddProject: (origin) => projectDialog.open(null, origin),
    onRefreshProjects: loadProjects,
    onRetrySessions: () => loadSessions({ retry: true }),
    onProjectAction(action, projectId, origin) {
      if (action === "open_directory") return openProjectDirectory(projectId);
      if (action === "send_device") return deviceTransfers.openProject({ id: projectId,
        name: projectsStore.get().data?.items?.find(item => item.id === projectId)?.name }, origin);
      if (action === "edit") return projectDialog.open({ id: projectId }, origin);
      if (action === "handoff") return chooseHandoff(projectId, row => handleSessionAction("handoff", row));
      if (action === "memory") {
        memoryManagement.selectScope(projectId);
        navigation.openSettings("memory");
      }
    },
    onNewInProject: switchToProject,
  });
  $("#reset-sidebar-layout").onclick = () => sessionList.resetLayout();
  const deviceTransfers = createDeviceTransferPanel({ beforeStart: async () =>
    await draftStore.flushAll() && !draftStore.hasUnsaved() && !hasPendingApiWrites() });
  document.querySelector("[data-device-transfer-tasks]")?.addEventListener("click", () => deviceTransfers.openTasks());
  const sessionSearch = createSessionSearch({
    dialog: $("#session-search-dialog"), button: $("#open-session-search"),
    store: sessionsStore, projectsStore,
    getStatus: () => $("#session-status-filter").value,
    fallbackFocus: () => prompt,
    onRetry: () => loadSessions({ retry: true }),
    onSelect(session) {
      cancelSessionComposerFocus();
      navigation.select(session.project_id, session.id);
      closeDrawers();
      cancelSessionComposerFocus = focusSessionComposerAfterNavigation({
        navigation, sessionDetailStore, prompt,
        projectId: session.project_id, sessionId: session.id,
        origin: document.activeElement,
      });
    },
  });
  const actionMenus = [
    ["#session-action-control", "#session-actions", "#session-header-menu"],
    ["#session-action-control-mobile", "#session-actions-mobile", "#session-header-menu-mobile"],
  ].map(([control, button, menu]) => createSessionActionMenu({
    control: $(control), button: $(button), menu: $(menu), navigation,
    store: sessionDetailStore, onAction: handleSessionAction, runsStore, writable: canManageSessions,
  }));
  const backupExport = createSessionBackupExport({ dialog: $("#session-backup-dialog"),
    fallbackFocus: () => prompt });
  const backupImport = createSessionBackupImport({ dialog: $("#session-backup-import-dialog"),
    projectsStore, preferredProject: () => navigation.preferredProject(), fallbackFocus: () => prompt,
    async openSession(result) {
      // Import has been confirmed. Opening its task must not depend on the
      // sidebar catalog being available at that same moment.
      void loadSessions({ retry: true });
      navigation.select(result.project_id, result.session_id); closeDrawers();
    },
  });
  function switchToProject(projectId) {
    showActiveSessions();
    navigation.newTask(projectId);
    closeDrawers();
    prompt.focus();
  }
  const headerProjectSwitcher = createProjectSwitcher({
    control: $("#header-project-control"), button: $("#header-project-switch"),
    name: $("#header-project-name"), separator: $("#session-title-separator"),
    menu: $("#header-project-menu"), navigation, projectsStore,
    onSelectProject: switchToProject,
    onManageProjects: manageSidebarProjects,
  });
  const mobileProjectSwitcher = createProjectSwitcher({
    control: $("#mobile-project-control"), button: $("#mobile-project-switch"),
    name: $("#mobile-project-name"), menu: $("#mobile-project-menu"),
    navigation, projectsStore, includeNewTask: true,
    onSelectProject: switchToProject,
    onManageProjects: manageSidebarProjects,
  });
  mobileLayout.addEventListener("change", () => {
    for (const menu of actionMenus) menu.close();
    headerProjectSwitcher.close();
    mobileProjectSwitcher.close();
  });
  function showActiveSessions() {
    sessionList.showActive();
  }
  function manageSidebarProjects(projectId) {
    if (navigation.get().view === "settings") navigation.backToWorkspace();
    setSidebar(true, { focus: false });
    sessionList.focusProjects(projectId);
  }
  createComposerProject({ select: $("#composer-project"), row: $("#composer-project-row"),
    prompt, navigation, projectsStore, sessionsStore });

  const messageEditDialog = createMessageEditDialog({
    dialog: $("#message-edit-dialog"), form: $("#message-edit-form"),
    input: $("#message-edit-input"), cancel: $("#cancel-message-edit"),
    getText: () => inlineContext?.text() ?? $("#message-edit-input").value,
    restoreText: text => { if (inlineContext) inlineContext.restore(text); else $("#message-edit-input").value = text; },
    onKeyDown: event => inlineFiles?.onKeyDown(event) || inlineSessions?.onKeyDown(event) || inlineSlash?.onKeyDown(event),
    prepareText: prepareInlineCommand,
    submit: $("#message-edit-form button[type=submit]"), error: $("#message-edit-error"),
  });
  createRunNotifications({ runsStore, navigation, settingsStore,
    onUnreadChange: (keys) => sessionList.setUnread(keys) });

  function assertReplacementProfile(attachments) {
    const loginBlock = composerProfile.loginBlock();
    if (loginBlock) throw localComposerError(`model.error.${loginBlock}`, "", `model_${loginBlock}`);
    if (composerProfile.isBusy() || composerAgent?.isBusy())
      throw new Error(t("composer.profileBusy", {}, "请等待会话配置更新完成"));
    if (attachments.length && !composerImages.supportsCurrentModel())
      throw unsupportedModelError();
  }

  function assertReplacementIdle(selected, stoppedInputId = "") {
    const key = `${selected.projectId}/${selected.sessionId}`;
    if (activeRun ||
        submittingCurrent() || composerImages?.isUploading() || composerFileImports?.isBusy())
      throw new Error(t("messageAction.waitForRun", {}, "请在当前运行结束后操作消息"));
    if (!draftStore.isLoaded(key))
      throw new Error(t("composer.hintLoadingDraft", {}, "正在读取草稿，请稍候"));
    if (draftStore.isRunUncertain(key)) throw uncertainRunError();
    const historyInputs = submissionHistoryIds(timelineStore.get().data?.events);
    if (draftStore.submissions(key).some(item => item.id !== stoppedInputId && !historyInputs.has(item.id)) ||
        promptQueue.snapshot(selected.projectId, selected.sessionId).items.some(item => item.id !== stoppedInputId && !historyInputs.has(item.id)) ||
        composerText().trim() || composerAttachments.length)
      throw new Error(t("messageAction.resolveDraft", {}, "请先处理草稿和待发送队列，再编辑历史消息"));
  }

  function assertMessageReplacementReady(sequence, text, attachments) {
    if (messageActionBusy) throw new Error(t("messageAction.busy", {}, "请等待当前消息操作完成"));
    if (!Number.isSafeInteger(sequence) || sequence < 1 ||
        (!text.trim() && !attachments.length))
      throw new Error(t("messageAction.invalidBoundary", {}, "这条消息没有可用的编辑边界或完整文本"));
    const session = sessionDetailStore.get().data;
    const selected = navigation.get();
    if (!session || session.project_id !== selected.projectId ||
        session.id !== selected.sessionId)
      throw new Error(t("messageAction.selectSession", {}, "请先选择会话"));
    if (session.status !== "active")
      throw new Error(t("composer.readOnly", {}, "该会话不可运行；请先恢复到进行中"));
    assertReplacementProfile(attachments);
    assertReplacementIdle(selected);
    return { session, selected };
  }

  async function replaceAndRunMessage(sequence, text, attachments, action, sourceEventId, editHistory) {
    const { session, selected } = assertMessageReplacementReady(sequence, text, attachments);
    const targetKey = `${selected.projectId}/${selected.sessionId}`;
    const originVersion = routeVersion;
    const editController = new AbortController(), profile = { ...composerProfile.selection() };
    let historyChanged = false;
    const stillSelected = () => routeVersion === originVersion &&
      selectedKey === targetKey &&
      navigation.get().projectId === selected.projectId &&
      navigation.get().sessionId === selected.sessionId;
    const editId = submissionTimeline.begin({ id: promptQueue.newId(),
      projectId: selected.projectId, sessionId: selected.sessionId, text, attachments: [...attachments],
      profile, edit: true, editSourceEventId: sourceEventId, phase: "waiting", cancelEdit: () => editController.abort() });
    if (!editId) throw new Error(t("messageAction.waitForRun", {}, "请在当前运行结束后操作消息"));
    messageActionBusy = true;
    if (action === "edit") messageEditDialog.showPending(true);
    setRun(activeRun);
    try {
      const result = await runMessageReplacement({ session, sequence, sourceEventId, text,
        editId,signal:editController.signal,
        onPhase:phase=>submissionTimeline.progress(editId,phase),
        waitForIdle: async ({signal})=>{
          const running=activeRun;
          if(!running||running.project_id!==session.project_id||running.session_id!==session.id)return;
           if(!running.cancel_requested&&!runStops.has(running.id)&&!submissionCoordinator?.hasSession(session.project_id,session.id))throw new Error(t("messageAction.waitForRun"));
          const current=await readRun(running.id,{signal});
          if(stillSelected()&&activeRun?.id===current.id)setRun(current);
          if(!current.terminal)throw new ApiError(t("messageEdit.waiting"),{code:"session_runtime_busy",status:409});
        },
        attachments, isCurrent: stillSelected,
        validateBeforeTruncate: async ({ signal }) => {
          if (!await draftStore.refreshSessionSubmissions(targetKey, { signal }))
            throw new Error(t("composer.hintLoadingDraft", {}, "正在读取草稿，请稍候"));
          await promptQueue.select(selected.projectId, selected.sessionId);
          if (!stillSelected()) return;
          assertReplacementProfile(attachments);
          assertReplacementIdle(selected);
        },
        loadHistory: editHistory ? () => editHistory : loadSessionHistory,
        truncate: async (original, through, source, options) => {
          try { return await truncateSession(original, through, source,
            { ...options, replacement: { text: text.trim(), attachments, profile } }); }
          catch (error) {
            // The single product operation already owns both the cut and the
            // queued replacement. Its exact ID can confirm a lost HTTP ACK.
            await promptQueue.select(selected.projectId, selected.sessionId);
            const item = promptQueue.find(selected.projectId, selected.sessionId, editId);
            const receipt = item ? null : await promptQueue.receipt(selected.projectId, selected.sessionId, editId);
            if (item && !item.hold_for_edit && ["pending", "sending"].includes(item.state) || receipt?.state === "accepted")
              return (await api.get(`/projects/${selected.projectId}/sessions/${selected.sessionId}`)).data;
            throw error;
          }
        },
        startRun: async (projectId,sessionId,content,images)=>{
          await promptQueue.select(projectId, sessionId);
          const item = promptQueue.find(projectId, sessionId, editId);
          const receipt = item ? null : await promptQueue.receipt(projectId, sessionId, editId);
          if (!(item && !item.hold_for_edit && ["pending", "sending"].includes(item.state)) && receipt?.state !== "accepted")
            throw new ApiError(t("error.sessionEditUnconfirmed"), { code: "session_edit_unconfirmed" });
          return { queued: true, accepted: true };
        },
        async preserveInput() {
          draftStore.edit(targetKey, text, attachments, true);
          return draftStore.flush(targetKey);
        },
        async confirmInput({ signal }) {
          if (!await draftStore.refreshSessionSubmissions(targetKey, { signal }))
            return false;
          return draftStore.isDraftDurable(targetKey, text, attachments);
        },
        onPreserveFailure(_error, current) {
          if (!current || (composerText().trim() && composerText() !== text)) return;
          restoreComposerText(text);
          composerAttachments = [...attachments];
          composerImages.set(attachments);
          resizePrompt();
          tokenMeter.refresh();
        },
        onTruncated(updated) {
          historyChanged=true;
          // A committed edit/retry starts a new turn. An old history filter
          // must not hide its messages; cancelled or rejected edits keep it.
          conversationSearch.close();
          timelineView.follow();
          sessionDetailStore.setData(updated);
          void Promise.allSettled([reloadSelectedTimeline(),
            selectTodo(updated.project_id, updated.id)]);
        },
        onStartFailure(updated, error, current) {
          const key = `${updated.project_id}/${updated.id}`;
          draftStore.edit(key, text, attachments, true);
          if (error.runAdmissionUncertain) {
            draftStore.setRunUncertain(key, true);
            void loadRuns();
          }
          if (!current) return;
          restoreComposerText(text);
          composerAttachments = [...attachments];
          composerImages.set(attachments);
          prompt.dispatchEvent(new Event("input", { bubbles: true }));
          showComposerError(error, error.runAdmissionUncertain
            ? () => t("composer.runAdmissionUncertain") : "");
          setRun(activeRun);
          prompt.focus();
        },
        onAccepted(run) { if(run.accepted)clearSubmittedComposer(targetKey, { text, attachments }); },
        onStarted() { void loadRuns(); },
      });
      void Promise.allSettled([...(stillSelected() ? [refreshSelectedTimeline()] : []),
        loadTasks(), loadRuns(), loadRecovery()]);
      if (stillSelected() && (!result.run?.queued || result.run.accepted)) {
        toast(action === "retry"
          ? t("messageAction.retried", {}, "已在当前会话重试")
          : t("messageAction.edited", {}, "已在当前会话发送编辑后的消息"));
      } else if (!result.current)
        toast(t("messageAction.backgroundRun", {}, "原会话已在后台重新运行"));
    } catch(error) {
      if(!historyChanged)submissionTimeline.forget(editId);
      else submissionTimeline.fail(editId,error);
      throw error;
    } finally {
      if(action==="edit")messageEditDialog.showPending(false);
      messageActionBusy = false;
      setRun(activeRun);
      // setRun releases the editor's disabled state. Restore focus only
      // after that release, and respect any later control/route selection.
      if (stillSelected() && (document.activeElement === document.body ||
          !document.activeElement?.isConnected)) prompt.focus({ preventScroll: true });
    }
  }

  const sessionHistoryRead = createSessionHistoryRead({ navigation, readHistory: loadSessionHistory });
  let pendingForkController = null;
  async function forkWithNavigation(session, input, isCurrent = () => true) {
    pendingForkController?.abort();
    const controller = new AbortController(), original = JSON.stringify(navigation.get());
    pendingForkController = controller;
    const unsubscribe = navigation.subscribe(() => {
      if (JSON.stringify(navigation.get()) !== original || !isCurrent()) controller.abort();
    });
    try {
      const result = await forkSession(session, input, { signal: controller.signal });
      if (controller.signal.aborted || JSON.stringify(navigation.get()) !== original || !isCurrent())
        throw new DOMException("Fork cancelled", "AbortError");
      return result;
    } finally {
      unsubscribe();
      if (pendingForkController === controller) pendingForkController = null;
    }
  }
  let conversationSearch;
  function isCurrentMessageOwner(owner, version = routeVersion) {
    const route = navigation.get();
    return routeVersion === version && route.projectId === owner.projectId &&
      route.sessionId === owner.sessionId &&
      selectedKey === `${owner.projectId}/${owner.sessionId}`;
  }
  async function editStoppedMessage(row, opener) {
    const version = routeVersion, owner = { projectId: row.projectId, sessionId: row.sessionId };
    const key = `${row.projectId}/${row.sessionId}`, origin = promptQueue.stamp();
    const attachments = [...(row.attachments || [])];
    const current = () => promptQueue.stamp() === origin && isCurrentMessageOwner(owner, version);
    const assertReady = () => {
      if (!current()) throw new DOMException("Message owner changed", "AbortError");
      if (!row.receipt?.terminal || row.receipt.executed || row.displayPhase !== "cancelled")
        throw new Error(t("messageAction.waitForRun"));
      assertReplacementProfile(attachments); assertReplacementIdle(navigation.get(), row.id);
    };
    assertReady();
    if (messageEditingKey || messageActionBusy) throw new Error(t("messageAction.busy"));
    let detached = false, attempted = false;
    messageEditingKey = key; syncSendDisabled(); editCommandResults.clear();
    try {
      const result = await messageEditDialog.open(row.text, attachments, opener, {
        host: row.user,
        onDraft: text => { if (promptQueue.stamp() === origin) draftStore.edit(key, text, attachments); },
        onDetach: text => {
          detached = true;
          if (promptQueue.stamp() === origin) { draftStore.edit(key, text, attachments, true); void draftStore.flush(key); }
        },
        onCommit: async text => {
          assertReady(); attempted = true;
          const status = await promptQueue.status(row.projectId, row.sessionId, row.id);
          if (!status?.terminal || status.executed || status.phase !== "cancelled")
            throw new Error(t("messageAction.waitForRun"));
          if (!current()) throw new DOMException("Message owner changed", "AbortError");
          // Save the replacement before retiring the nonexecuted input. A
          // failed acknowledgement still leaves the edit in its owned draft.
          draftStore.edit(key, text, attachments, true);
          if (!await draftStore.flush(key)) throw new Error(t("composer.newTaskSaveFailed"));
          await promptQueue.remove(row.projectId, row.sessionId, row.id);
          submissionTimeline.forget(row.id);
          if (!current()) throw new DOMException("Message owner changed", "AbortError");
          await submitPrompt({ text, attachments, fromComposer: false });
        },
        fallbackFocus: () => current() ? prompt : null,
      });
      if (result === null && !detached && !attempted && promptQueue.stamp() === origin)
        draftStore.clearIfMatches(key, messageEditDialog.text(), attachments);
    } finally {
      messageEditingKey = ""; syncSendDisabled(); inlineFiles.hide(); inlineSessions.hide(); inlineSlash.hide();
      if (selectedKey === key && promptQueue.stamp() === origin) {
        const saved = draftStore.snapshot(key); restoreComposerText(saved.text);
        composerAttachments = saved.attachments; composerImages.set(saved.attachments); resizePrompt(); tokenMeter.refresh();
      }
    }
  }
  const timelineView = createTimelineView({
    onAgent: (key, node) => agentThreads.open(key, node),
    onDelegations: (tree, snapshot) => agentThreads.update(tree, snapshot),
    getSubmissions: () => submissionTimeline?.projection() ?? [],
    canEditMessages: () => !activeRun && !submissionTimeline?.busy(),
    container: $("#timeline"), welcome: $("#welcome"),
    toBottom: $("#to-bottom"), store: timelineStore,
    sessionStore: sessionDetailStore,
    onOpenChanges: options => applicationUi.sdk.ui.openChanges(options),
    onUseDraft: async (owner, resolveText) => {
      const version = routeVersion, origin = contextOwner();
      const content = await resolveText();
      if (!isCurrentMessageOwner(owner, version) || contextOwner() !== origin)
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      if (composerContext.contexts().some(item => item.kind === "quote" && item.content === content)) {
        prompt.focus();
        return;
      }
      const item = newPromptContext("quote", t("timeline.draftLabel", {}, "中断的回复草稿"),
        { content, project: owner.projectId, session: owner.sessionId });
      if (composerContext.add(item)) prompt.focus();
    },
    // The session-load notice owns history failures and their retry action.
    showReadError: false,
    onLoadOlder: loadOlderTimeline, onLoadIndex: loadOlderConversationIndex,
    onRevealTurn: revealConversationTurn,
    onReload: reloadSelectedTimeline,
    onSearchCount: (count, historyLost) => conversationSearch?.setCount(count, historyLost),
    onTruncate: async (throughSequence, owner) => {
      if (!isCurrentMessageOwner(owner, routeVersion) || activeRun || !canManageSessions())
        throw new Error(t("side.stale"));
      const session = sessionDetailStore.get().data;
      if (session?.status !== "active" || session.project_id !== owner.projectId || session.id !== owner.sessionId)
        throw new Error(t("side.stale"));
      await handleSessionAction("truncate", session, throughSequence);
    },
    onFork: async (throughSequence, owner) => {
      const version = routeVersion;
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      const session = sessionDetailStore.get().data;
      if (!session || `${session.project_id}/${session.id}` !== selectedKey)
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      if (session.status !== "active")
        throw new Error(t("composer.readOnly", {}, "该会话不可运行；请先恢复到进行中"));
      const history = await sessionHistoryRead.read(session, { fork: true,
        isCurrent: () => isCurrentMessageOwner(owner, version) });
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      if (sessionDetailStore.get().data?.status !== "active")
        throw new Error(t("composer.readOnly", {}, "该会话不可运行；请先恢复到进行中"));
      const boundary = throughSequence ?? history.last_sequence;
      if (!Number.isSafeInteger(boundary) || boundary < 0 ||
          boundary > history.last_sequence)
        throw new Error(t("sessionAction.forkHistoryChanged", {}, "此回复已不在当前会话历史中，请刷新会话"));
      const fork = await forkWithNavigation({ ...session, etag: history.etag, revision: history.revision }, {
        title: sessionForkTitle(session),
        through_sequence: boundary,
      }, () => isCurrentMessageOwner(owner, version));
      if (isCurrentMessageOwner(owner, version)) {
        pendingForkComposerFocus = `${fork.project_id}/${fork.id}`;
        navigation.select(fork.project_id, fork.id);
        focusForkComposerWhenReady();
        toast(t("sessionAction.forked", {}, "已创建会话分支"));
      } else toast(t("sessionAction.backgroundFork", {}, "原会话的分支已在后台创建"));
    },
    onEdit: async (sequence, text, attachments, owner, opener,
      resolveText = () => text, sourceEventId) => {
      const version = routeVersion;
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      assertMessageReplacementReady(sequence, text, attachments);
      const completeText = await resolveText();
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      assertMessageReplacementReady(sequence, completeText, attachments);
      const key = `${owner.projectId}/${owner.sessionId}`, origin = promptQueue.stamp();
      let detached = false, attempted = false;
      messageEditingKey = key; syncSendDisabled();
      const historyRecovery=createRequestRecovery(),editingSession=sessionDetailStore.get().data;
      const editHistory=historyRecovery.request(signal=>loadSessionHistory(editingSession,{signal}));
      void editHistory.catch(()=>{});
      editCommandResults.clear();
      try {
        const result = await messageEditDialog.open(completeText, attachments, opener, {
          host: opener.closest(".timeline-item"),
          onDraft: edited => { if (promptQueue.stamp() === origin) draftStore.edit(key, edited, attachments); },
          onDetach: edited => {
            detached = true;
            if (promptQueue.stamp() === origin) { draftStore.edit(key, edited, attachments, true); void draftStore.flush(key); }
          },
          onCommit: async (edited) => {
            if (!isCurrentMessageOwner(owner, version))
              throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
            attempted = true;
            await replaceAndRunMessage(sequence, edited, attachments, "edit", sourceEventId,editHistory);
          },
          fallbackFocus: () => isCurrentMessageOwner(owner, version) ? prompt : null,
        });
        if (result === null && !detached && !attempted && promptQueue.stamp() === origin)
          draftStore.clearIfMatches(key, messageEditDialog.text(), attachments);
      } finally {
        historyRecovery.dispose();
        messageEditingKey = ""; syncSendDisabled(); inlineFiles.hide(); inlineSessions.hide(); inlineSlash.hide();
        if (selectedKey === key && promptQueue.stamp() === origin) {
          const saved = draftStore.snapshot(key); restoreComposerText(saved.text);
          composerAttachments = saved.attachments; composerImages.set(saved.attachments); resizePrompt(); tokenMeter.refresh();
        }
      }
      if (isCurrentMessageOwner(owner, version) &&
          (document.activeElement === document.body || !document.activeElement?.isConnected))
        prompt.focus({ preventScroll: true });
    },
    onRetry: async (sequence, text, attachments, owner,
      resolveText = () => text, sourceEventId) => {
      const version = routeVersion;
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      assertMessageReplacementReady(sequence, text, attachments);
      const completeText = await resolveText();
      if (!isCurrentMessageOwner(owner, version))
        throw new Error(t("messageAction.ownerChanged", {}, "会话已切换，请重新选择消息"));
      return replaceAndRunMessage(sequence, completeText, attachments, "retry", sourceEventId);
    },
  });
  conversationSearch = createConversationSearch({
    bar: $("#conversation-find"), input: $("#conversation-find-input"),
    count: $("#conversation-find-count"), closeButton: $("#close-find"),
    openButtons: [$("#open-find"), $("#open-find-mobile")],
    navigation, prompt, onQuery: (query) => timelineView.search(query),
    onOpen() {
      agentThreads.close(false);
      closeDrawers();
      conversationDocks.setSearchActive(true);
    },
    onClose: () => conversationDocks.setSearchActive(false),
  });
  createImagePreview({
    dialog: $("#image-preview"), image: $("#image-preview-content"),
    caption: $("#image-preview-name"),
    status: $("#image-preview-status"), retryButton: $("#retry-image-preview"),
    closeButton: $("#close-image-preview"), navigation,
  });
  createHistorySearch({ read: readConversation, navigation, sessionsStore, projectsStore, conversationSearch,
    sessionSearch, targetState, subscribeTarget, closeDrawers });
  const taskDialog = createTaskDialog({
    dialog: $("#tasks-dialog"), closeButton: $("#close-tasks"), navigation,
    fallbackFocus: () => prompt,
    container: $("#task-list"),
    detailContainer: $("#task-detail"),
    store: tasksStore,
    canControl: () => !isRemoteTarget() || (targetState().selected.mode === "control" &&
      targetState().connected && !targetState().runtimeChanged),
    subscribeTarget,
    detailStore: taskDetailStore,
    previewStore: artifactPreviewStore,
    onChanged: () => void loadRuns(),
  });
  const taskPopover = createTaskPopover({ navigation, tasksStore,
    anchors: [$("#open-find"), $("#open-find-mobile")], onOpen: id => taskDialog.open(id),
    onAgent: key => agentThreads.open(key) });
  const agentThreads = createAgentThreads({
    workspace: $(".workspace"), navigation, createView: createTimelineView, subscribeTarget,
    beforeOpen: () => conversationSearch.close(), loadOlder: loadOlderTimeline,
    onJobs: rows => taskPopover.setAgents(rows),
    taskIdFor: taskPopover.taskId, onTask: id => taskDialog.open(id),
    canStopRoot: agent => Boolean(activeRun && activeRun.agent_run_id === agent.parentRun &&
      agent.start >= (activeRun.started_at || activeRun.created_at) &&
      activeRun.session_id === navigation.get().sessionId && activeRun.project_id === navigation.get().projectId &&
      (!isRemoteTarget() || targetState().connected) && !activeRun.cancel_requested &&
      !composerStopDisabled() && !runStops.phase(activeRun.id)),
    stopRoot: () => stopComposer(),
  });
  tasksStore.subscribe(agentThreads.refreshAction);
  let promptQueue;
  function sessionContinuing(projectId, sessionId) {
    return conversationContinuing(promptQueue?.snapshot(projectId, sessionId),
      [activeRun, ...(runsStore.get().data?.items ?? [])], projectId, sessionId);
  }
  let applicationUi;
  function actionFeedback(error) {
    if (error?.name === "AbortError") return;
    const status = $("#conversation-action-status");
    const host = $(".conversation");
    const follow = host.scrollHeight - host.scrollTop - host.clientHeight < 96;
    status.hidden = !error;
    status.textContent = error ? errorMessage(error) : "";
    if (follow && error) host.scrollTop = host.scrollHeight;
  }
  const conversationDocks = createConversationDocks({
    feedback: $("#conversation-feedback"),
    container: $("#conversation-docks"), navigation, approvalsStore,
    asksStore, recoveryStore,
    todoStore,
    runsStore,
    isContinuing: sessionContinuing,
    onChanged: () => Promise.all([loadTasks(), loadRuns(), refreshSelectedAsks()]),
    onDecisionArrived: (card) => {
      const revealed = applicationUi?.revealConversation();
      if (!mobileLayout.matches) {
        if (revealed) {
          const heading = card.querySelector("h3") ?? card;
          heading.tabIndex = -1; heading.focus({ preventScroll: true });
        }
        return;
      }
      const sidebarOpen = shell.dataset.sidebar === "open";
      if (document.querySelector("dialog[open]")) return;
      if (!sidebarOpen &&
          (promptComposition.isComposing(prompt) || composerText().length || composerAttachments.length ||
           (document.activeElement !== prompt &&
            document.activeElement !== document.body))) return;
      if (sidebarOpen) setSidebar(false, { persist: false });
      const heading = card.querySelector("h3") ?? card;
      heading.tabIndex = -1;
      heading.focus({ preventScroll: true });
    },
  });
  let draftStore;
  let submissionController;
  let composerProfile;
  let composerAgent;
  let queueEditKey = "";
  promptQueue = createPromptQueue({
    container: $("#prompt-queue"), navigation, modelsStore,
    onFeedback: actionFeedback,
    isMessagePresented: (id, route) => submissionTimeline?.isPresented(id, route) ?? false,
    isRunFinishing: () => runAwaitingRelease(activeRun, timelineStore.get().data),
    storageWaitKey: () => runStorageWaitKey(activeRun),
    onUpdated: () => {
      submissionTimeline?.render(); conversationDocks.refresh(); scheduleRunsRefresh();
      if (recoveryDock) syncRecoveryAction();
    },
    isRunActive: () => Boolean(activeRun),
    isProfileBusy: () => Boolean(composerProfile?.isBusy() || composerAgent?.isBusy()),
    isSessionRunActive: (key) => {
      const [projectId, sessionId] = key.split("/");
      return Boolean(activeRun && activeRun.project_id === projectId &&
        activeRun.session_id === sessionId) ||
        (runsStore.get().data?.items ?? []).some((run) =>
          run.project_id === projectId && run.session_id === sessionId &&
          !terminalState(run));
    },
    isSessionWritable: () => sessionWritable,
    isRunReviewPending: (key) => draftStore?.isRunUncertain(key) ?? false,
    stagedEntries: () => {
      const current = navigation.get();
      const key = current.sessionId ? selectedKey : "";
      return [...(draftStore?.submissions(key) ?? []), ...(submissionController?.buffered(key) ?? [])]
        .map((item, index) => ({ ...item, staged: true, waitingPredecessor: index > 0 }))
        .filter(item => !current.sessionId ||
          !promptQueue.find(current.projectId, current.sessionId, item.id));
    },
    onRetry: async () => {
      if (!sessionWritable) return;
      const selected = navigation.get();
      const key = `${selected.projectId}/${selected.sessionId}`;
      if (!await draftStore.ensureLoaded(key)) return;
      if (`${navigation.get().projectId}/${navigation.get().sessionId}` !== key) return;
      if (draftStore.isRunUncertain(key)) {
        showComposerError(uncertainRunError());
        return;
      }
      await promptQueue.select(selected.projectId, selected.sessionId);
      if (!sessionWritable ||
          `${navigation.get().projectId}/${navigation.get().sessionId}` !== key) return;
      if (promptQueue.snapshot(selected.projectId, selected.sessionId)?.error === "queue_previous_run_unknown") {
        const recovery = await loadRecovery({ retry: true });
        if (recovery.status !== "ready" || recovery.data?.unavailable ||
            `${navigation.get().projectId}/${navigation.get().sessionId}` !== key) return;
        if (recovery.data?.resume_required) {
          if (send.dataset.action === "resume") send.focus({ preventScroll: true });
          else prompt.focus({ preventScroll: true });
          return;
        }
      }
      const first = promptQueue.peek(selected.projectId, selected.sessionId);
      if (draftStore.submission(key) &&
          !await submissionController.reconcile(key)) return;
      if (!sessionWritable) return;
      if (promptQueue.usesNativeDispatch(selected.projectId, selected.sessionId)) {
        if (first?.state === "staged") await promptQueue.promote(selected.projectId, selected.sessionId, first.id);
        await promptQueue.resume(selected.projectId, selected.sessionId);
        void submissionController.pump(key);
        return;
      }
      if (!promptQueue.allowsLegacyDispatch(selected.projectId, selected.sessionId)) return;
      if (first?.state === "sending")
        await promptQueue.retry(selected.projectId, selected.sessionId, first.id);
      if (first?.state === "staged")
        await promptQueue.promote(selected.projectId, selected.sessionId, first.id);
      queueBlocked.unblock(`${selected.projectId}/${selected.sessionId}`);
      await maybeCancelPriorityRun();
      await dispatchQueued();
      void submissionController.pump(key);
    },
    onRemoved: async (key, removed) => {
      if (removed) submissionTimeline?.forget(removed.id);
      // Removing an accepted item is an explicit decision after review.
      // The persisted uncertainty guard still blocks until acknowledged.
      if (removed?.run_id) queueBlocked.unblock(key);
      await maybeCancelPriorityRun();
      await dispatchQueued();
    },
    async onChanged() { await loadRuns(); },
    async onWithdraw(key, item, withdraw) {
      const origin = promptQueue.stamp();
      const conflict = () => new Error(t("queue.draftConflict", {}, "请先发送或清空输入框中的草稿，再撤回消息。"));
      if (queueEditKey || selectedKey !== key || composerImages.isUploading() ||
          composerProfile.isBusy() || composerText() || composerAttachments.length ||
          submissionController.isBusy(key)) throw conflict();
      queueEditKey = key;
      syncSendDisabled();
      try {
        if (!await draftStore.ensureLoaded(key) || !await draftStore.flush(key)) throw conflict();
        const draft = draftStore.snapshot(key);
        if (draft.text || draft.attachments.length || draftStore.submissions(key).length ||
            draftStore.isRunUncertain(key)) throw conflict();
        if (promptQueue.stamp() !== origin || selectedKey !== key) throw conflict();
        await withdraw(draftStore.revision(key));
        submissionTimeline?.forget(item.id);
      } finally {
        // The authoritative draft survives even if the ACK was lost or the
        // user switched session/remote target. The store binds reads to owner.
        try { if (promptQueue.stamp() === origin) await draftStore.refreshSessionSubmissions(key); }
        finally {
          queueEditKey = "";
          syncSendDisabled();
          if (selectedKey === key) {
            composerProfile.sync();
            prompt.focus({ preventScroll: true });
          }
        }
      }
    },
  });
  const goals = createGoals({
    onFeedback: actionFeedback,
    ensureSession: async text => {
      const owner = await ensureSession(text, composerProfile.selection(), { stageDraft: false });
      const current = navigation.get();
      if (current.view !== "workspace" || current.sessionId !== owner.sessionId ||
          current.projectId !== owner.projectId) throw new Error(t("goal.changed"));
      return owner;
    },
    canWrite: () => !purgeRecovery.isPaused() && !localServiceReconnecting &&
      (!isRemoteTarget() || (targetState().connected && targetState().selected.mode === "control")),
    onChanged: () => void loadRuns(),
    onStateChange: () => {
      if (recoveryDock) syncRecoveryAction();
      if (resourceRefresh) scheduleRunsRefresh();
    },
  });
  const executeApplicationActions = async (receipt, scope) => {
      const version = routeVersion;
      const isCurrent = () => version === routeVersion;
      const handlers = {
        "ui.new": () => openNewTask(),
        "ui.model": args => {
        const modelSelect = $("#composer-model");
        if (modelSelect.disabled)
          throw new Error(t("slash.modelBusy", {}, "当前无法切换模型"));
        const choices = [...modelSelect.options].filter((option) =>
          option.value && !option.disabled);
        if (args.length > 1 || (args.length && typeof args[0] !== "string")) throw new Error(uiText("ui.app.usageModelModelId", {}, "用法：/model [模型 ID]"));
        if (!args.length && choices.length < 2)
          throw new Error(t("slash.noOtherModel", {}, "没有其他可切换的模型"));
        const index = choices.findIndex((option) =>
          option.value === modelSelect.value);
        const value = args[0] || choices[(index + 1) % choices.length]?.value;
        if (!choices.some(option => option.value === value)) throw new Error(uiText("ui.app.modelUnavailable", {}, "模型不可用"));
        modelSelect.value = value;
        modelSelect.dispatchEvent(new Event("change", { bubbles: true }));
        },
        "ui.settings": () => navigation.openSettings("general"),
        "ui.theme": () => toggleTheme(),
        "ui.help": () => shortcuts.openHelp(),
        "ui.goal": () => goals.command(receipt.raw_arguments ?? "", scope),
        "ui.refresh": async () => {
          const selected=navigation.get();
          if(selected.projectId===scope.projectId&&selected.sessionId===scope.sessionId)
            await Promise.all([loadSession(scope.projectId,scope.sessionId),reloadSelectedTimeline()]);
        },
        "ui.stop": async () => {
        const cancelled = await slashCommands.cancel(receipt.id);
        const capturedRun = activeRun && activeRun.id === scope.runId;
        if (!capturedRun && !cancelled)
          throw new Error(t("slash.noActiveRun", {}, "当前没有运行中的任务"));
        if (capturedRun) stopComposer();
        },
        "ui.session": async params => {
        const session = sessionDetailStore.get().data;
        if (!session)
          throw new Error(t("slash.selectSession", {}, "请先选择会话"));
        if (session.id !== scope.sessionId || session.project_id !== scope.projectId) throw new Error(uiText("ui.app.theConversationChangedRunTheCommandAgain", {}, "会话已切换，请重新执行命令"));
        if (!["export", "fork", "clear"].includes(params?.action)) throw new Error(uiText("ui.app.unsupportedConversationAction", {}, "不支持的会话操作"));
        if (params.action !== "export" && activeRun)
            throw new Error(t("slash.waitForHistory", {}, "请在当前运行结束后修改会话历史"));
        await handleSessionAction(params.action, session);
        },
        "ui.mcp": async args => {
          if (!receipt.raw_arguments.trim()) {
            if (isCurrent()) await openMcpAvailability({ agent: composerAgent.selection(), project: scope.projectId, navigation });
            return;
          }
          const text = receipt.raw_arguments.trim().startsWith("[")
            ? await expandMcpArguments(args, scope.projectId, { isCurrent })
            : await expandMcpCommand(`/mcp ${receipt.raw_arguments}`, scope.projectId, { isCurrent });
          if (isCurrent() && !composerText()) { restoreComposerText(text);prompt.dispatchEvent(new Event("input", { bubbles: true }));prompt.focus(); }
        },
        "skill.invoke": async params => {
          if (!params?.id) throw new Error(uiErrorText("error.detail.skillIdIsRequired", {}, "Skill ID is required"));
          const text = await expandSkillSelection({ id: params.id, arguments: params.arguments ?? receipt.raw_arguments }, scope.projectId);
          if (isCurrent() && !composerText()) { restoreComposerText(text);prompt.dispatchEvent(new Event("input", { bubbles: true }));prompt.focus(); }
        },
      };
      await applyCommandActions(receipt, handlers, isCurrent);
  };
  const slashCommands = createSlashCommands({
    composer, input: prompt, contextKey: () => String(routeVersion),
    skillProject: () => navigation.get().projectId || "default",
    commandScope: () => ({ projectId: navigation.get().projectId || "default", sessionId: navigation.get().sessionId || "", runId: activeRun?.id || "" }),
    onPendingChange: () => syncSendDisabled(),
    onExecute: executeApplicationActions,
  });
  applicationUi = createApplicationUi({ navigation, executeActions: executeApplicationActions,
    refreshSession: async context => {
      const selected = navigation.workspace(), project = context.project || context.projectId || "default", session = context.session || context.sessionId;
      if (session && project === selected.projectId && session === selected.sessionId) await loadSession(project, session);
    },
    addContext: item => composerContext?.add(newPromptContext("quote", item.title, { content: item.content, path: item.source, project: item.context?.project || "default", session: item.context?.session || "" })),
    canCall: () => !purgeRecovery.isPaused() && !localServiceReconnecting });
  Object.defineProperty(globalThis, "mdo", { value: applicationUi.sdk, configurable: true });
  window.addEventListener("pagehide", () => applicationUi.destroy(), { once: true });
  const contextOwner = () => JSON.stringify([selectedDraftKey, promptQueue.stamp()]);
  composerContext = createComposerContext({ input: prompt, strip: $("#composer-contexts"), owner: contextOwner,
    onChange: () => prompt.dispatchEvent(new Event("input", { bubbles: true })) });
  async function storeComposerFile(file, job) {
    if (!job.current()) throw new DOMException("Editor changed", "AbortError");
    const runtime = promptQueue.stamp();
    const owner = await ensureSession(composerText(), composerProfile.selection());
    const current = () => runtime === promptQueue.stamp() && navigation.get().view === "workspace" &&
      navigation.get().projectId === owner.projectId && navigation.get().sessionId === owner.sessionId;
    if (!current()) throw new DOMException("Editor changed", "AbortError");
    const key = `${owner.projectId}/${owner.sessionId}`;
    if (!await draftStore.ensureLoaded(key)) throw new Error(t("composer.newTaskSaveFailed"));
    await loadSession(owner.projectId, owner.sessionId);
    if (!current()) throw new DOMException("Editor changed", "AbortError");
    job.rebind(contextOwner());
    const leaf = uploadLeaf(file, promptQueue.newId());
    const recovery = createRequestRecovery();
    try {
      // A raw keyed PUT is immutable: a lost ACK can safely replay only the
      // same URI and File. The native handler proves equal bytes or rejects.
      return await recovery.request(signal => {
        if (!current()) throw new DOMException("Editor changed", "AbortError");
        return api.uploadFile(owner.projectId, owner.sessionId, file, leaf, { signal });
      });
    } finally { recovery.dispose(); }
  }
  composerFileImports = createFileImporter({ input: prompt, owner: contextOwner,
    add: item => composerContext.add(item), canAdd: item => composerContext.canAdd(item),
    store: storeComposerFile, onBusy: () => {
      const status = $("#composer-files-status"); status.hidden = !composerFileImports?.isBusy();
      writeUiText(status, uiMessage("file.saving")); setRun(activeRun);
    }, onError: showComposerError });
  function composerText() { return composerContext?.text() ?? prompt.value; }
  function restoreComposerText(text) { if (composerContext) composerContext.restore(text); else prompt.value = text; }
  const fileMentions = createFileMentions({ composer, input: prompt, navigation,
    onReference: (path, token) => composerContext.add(newPromptContext(path.endsWith("/") ? "directory" : "file", path,
      { path, project: navigation.get().projectId || "default" }), token) });
  const sessionMentions = createSessionMentions({ composer, input: prompt, navigation, sessionsStore,
    add: (item, range) => composerContext.add(item, range) });
  const promptHistory = createPromptHistory({ input: prompt, navigation, restore: restoreComposerText,
    hasContexts: () => composerContext.hasContexts() });
  const editInput = $("#message-edit-input"), editForm = $("#message-edit-form");
  inlineContext = createComposerContext({ input: editInput, strip: $("#message-edit-contexts"), owner: contextOwner,
    onChange: () => editInput.dispatchEvent(new Event("input", { bubbles: true })) });
  inlineFiles = createFileMentions({ composer: editForm, input: editInput, navigation,
    onReference: (path, token) => inlineContext.add(newPromptContext(path.endsWith("/") ? "directory" : "file", path,
      { path, project: navigation.get().projectId || "default" }), token) });
  inlineSessions = createSessionMentions({ composer: editForm, input: editInput, navigation, sessionsStore,
    add: (item, range) => inlineContext.add(item, range) });
  inlineSlash = createSlashCommands({ composer: editForm, input: editInput, insertOnly: true,
    skillProject: () => navigation.get().projectId || "default", contextKey: contextOwner });
  createComposerAddMenu({ button: $("#message-edit-add"), input: editInput,
    textInput: $("#message-edit-text-file"), owner: contextOwner, add: item => inlineContext.add(item) });
  const editCommandResults = new Map();
  async function prepareInlineCommand() {
    const value = editInput.value.trim(), origin = contextOwner(), scope = navigation.get();
    const project = scope.projectId || "default";
    let expanded;
    const skill = parseSkillSelection(value);
    if (skill) expanded = await expandSkillSelection(skill, project);
    else {
      const selection = parseCommand(value);
      if (!selection) return false;
      const cacheKey = JSON.stringify([origin, value]);
      if (!editCommandResults.has(cacheKey)) editCommandResults.set(cacheKey, (async () => {
        const command = (await loadCommands(project, { refresh: true })).find(item => item.id === selection.id);
        if (origin !== contextOwner()) throw new DOMException("Editor owner changed", "AbortError");
        if (!command) throw new Error(t("context.editCommand"));
        const result = await runCommand(command, selection.raw, { projectId: project, sessionId: scope.sessionId });
        if (result.actions?.length || typeof result.result?.draft !== "string") throw new Error(t("context.editCommand"));
        return result.result.draft;
      })().catch(error => { editCommandResults.delete(cacheKey); throw error; }));
      expanded = await editCommandResults.get(cacheKey);
      while (editCommandResults.size > 16) editCommandResults.delete(editCommandResults.keys().next().value);
    }
    if (origin !== contextOwner()) throw new DOMException("Editor owner changed", "AbortError");
    editInput.value = expanded; toast(t("context.editExpanded")); return true;
  }
  const addMenu = createComposerAddMenu({ button: $("#composer-attach"), input: prompt,
    imageInput: $("#composer-file"), textInput: $("#composer-text-file"), owner: contextOwner,
    add: item => composerContext.add(item), importFiles: composerFileImports.importFiles });
  const selectionQuote = createSelectionQuote({ container: $("#timeline"), owner: () => ({
    ...navigation.get(), origin: promptQueue.stamp() }),
    writable: () => navigation.get().view === "workspace" && !prompt.disabled && !prompt.readOnly,
    add: item => { const added = composerContext.add(item); if (added) prompt.focus(); return added; } });
  window.addEventListener("pagehide", () => selectionQuote.destroy(), { once: true });
  let editNavigationOwner = "";
  navigation.subscribe(route => {
    const owner = JSON.stringify([route.view, route.projectId, route.sessionId]);
    if (owner !== editNavigationOwner) {
      addMenu.close(); sessionMentions.hide(); selectionQuote.hide(); messageEditDialog.cancel();
    }
    editNavigationOwner = owner;
  });
  const tokenMeter = createTokenMeter({
    root: $("#context-meter"), trigger: $("#context-meter-trigger"),
    ring: $("#context-meter-ring"), panel: $("#context-meter-panel"),
    estimate: $("#composer-input-estimate"), prompt,
    modelSelect: $("#composer-model"),
    attachments: () => composerAttachments, text: composerText,
    attachmentSize(id) {
      const owner = navigation.get();
      if (!owner.sessionId || !owner.projectId || !/^[0-9a-f]{32}$/.test(id)) return;
      return imageNames.size(owner, id);
    },
    sessionStore: sessionDetailStore, timelineStore, modelsStore, runsStore,
  });
  draftStore = createDraftStore({
    isWritePaused: () => purgeRecovery.isPaused() || localServiceReconnecting,
    onRestore(text, attachments, uncertainRun, submission) {
      if (messageEditingKey && selectedKey === messageEditingKey) return;
      restoreComposerText(text);
      composerAttachments = attachments;
      composerImages?.set(attachments);
      resizePrompt();
      tokenMeter.refresh();
      if (uncertainRun && selectedKey) {
        showComposerError(uncertainRunError());
        setRun(activeRun);
      } else if (["posting", "rejected"].includes(submission?.state) && selectedKey &&
          !submissionController?.isBusy(selectedKey)) {
        showComposerError(submission.state === "rejected"
          ? submissionRejectedError() : submissionUncertainError());
        setRun(activeRun);
      }
      promptQueue.render();
      const pendingProject = draftStore.newTask()?.project_id;
      if (!selectedKey && pendingProject &&
          navigation.get().view === "workspace" &&
          !navigation.get().sessionId &&
          navigation.get().projectId !== pendingProject)
        navigation.revalidate();
    },
    onError(error, operation = "save") {
      draftError = error;
      draftErrorOperation = operation;
      renderDraftStatus();
    },
    onSaved() {
      draftError = null;
      renderDraftStatus();
    },
    onLoaded() { setRun(activeRun); promptQueue.render(); },
  });
  projectDraftSelection = createProjectDraftSelection({ draftStore, navigation,
    onFailure: (error) => showComposerError(error),
    onChange: () => setRun(activeRun),
    onMigrated: () => { skipLegacyDraftCapture = selectedDraftKey === ""; },
  });
  navigation.setNewTaskGuard(
    () => projectDraftSelection.owner(),
    () => toast(t("composer.newTaskOtherProject"), "error"));
  submissionController = createSubmissionController({
    isWritePaused: () => purgeRecovery.isPaused() || localServiceReconnecting ||
      (isRemoteTarget() && (!targetState().connected || targetState().runtimeChanged ||
        targetState().selected.mode !== "control")),
    draftStore, promptQueue,
    onBuffered(key, submission) { releaseSubmittedInput(key, submission); },
    onBufferChange(key) { if (selectedOwnsDraft(key)) promptQueue.render(); },
    onPersisted(key, submission) {
      submissionTimeline?.accepted(submission.id);
      if (submission.rapid) void promptHistory.record(key.split("/")[0], submission);
      else clearSubmittedComposer(key, submission);
      if (selectedOwnsDraft(key)) setRun(activeRun);
    },
    onPromoted(key, submission) {
      submissionTimeline?.accepted(submission.id);
      queueBlocked.unblock(key);
      if (selectedOwnsDraft(key)) {
        if (submission.interrupt) void maybeCancelPriorityRun();
        void dispatchQueued();
      }
    },
    onConsumed(key) {
      if (selectedOwnsDraft(key)) void refreshSelectedTimeline();
      void loadRuns();
    },
    onReview(key, submission, error) {
      if (selectedOwnsDraft(key))
        showSendError(submission.state === "rejected"
          ? submissionRejectedError() : submissionUncertainError(),
          error || "", submission.id);
      else toast(t("composer.backgroundQueueFailed", {
        title: key, error: error ? errorMessage(error) :
          t("composer.submissionUncertain"),
      }), "error");
    },
    onRestored(key, restored) {
      if (!selectedOwnsDraft(key)) return;
      restoreComposerText(restored.text);
      composerAttachments = restored.attachments;
      composerImages.set(restored.attachments);
      resizePrompt();
      tokenMeter.refresh();
      hideComposerError();
      prompt.focus();
    },
    onChange(key) {
      if (selectedOwnsDraft(key)) {
        if (["submission_unconfirmed", "submission_rejected"].includes(
              composerError.dataset.code) &&
            !submissionController.needsReview(key) && !draftStore.submissions(key).some((item) =>
              ["posting", "rejected"].includes(item.state))) hideComposerError();
        setRun(activeRun);
      }
      promptQueue.render();
      scheduleRunsRefresh();
    },
  });
  draftStore.select("");
  if (!purgeRecovery.isPaused()) void projectDraftSelection.restoreLegacy();
  const composerControls = createComposerControls({ root: $("#composer-profile-controls"),
    agentSelect: $("#composer-agent"),
    modelSelect: $("#composer-model"), reasoningSelect: $("#composer-reasoning"),
    permissionSelect: $("#composer-permission"), status: composerProfileStatus,
    modelsStore, navigation });
  composerProfile = createComposerProfile({
    selectedAgent: () => composerAgent?.selection() || "mdo.default",
    modelSelect: $("#composer-model"), reasoningSelect: $("#composer-reasoning"),
    permissionSelect: $("#composer-permission"), navigation,
    sessionStore: sessionDetailStore, modelsStore, agentsStore, projectsStore, settingsStore,
    draftStore, status: composerProfileStatus, resetButton: composerProfileReset,
    isRunActive: () => Boolean(activeRun),
    activeRunForModelChange: () => activeRun,
    onRunningModelChange: offerModelSwitch,
    hasPendingSubmission(session) {
      const key = `${session.project_id}/${session.id}`;
      const recovery = recoveryStore.get().data;
      const paused = recovery?.resume_required &&
        recovery.project_id === session.project_id && recovery.session_id === session.id;
      return Boolean((!paused && (draftStore.submissions(key).length ||
        promptQueue.hasUnsettled(session.project_id, session.id))) ||
        (runsStore.get().data?.items ?? []).some(run =>
          run.project_id === session.project_id && run.session_id === session.id &&
          !terminalState(run)));
    },
    onBusyChange(busy) {
      setRun(activeRun);
      promptQueue.render();
      if (!busy) void dispatchQueued();
    },
    onSelectionChange() {
      composerControls.sync();
      tokenMeter.refresh();
      composerImages?.refresh();
      if (composerError.dataset.code === "image_model_unsupported" &&
          !composerErrorState?.error?.runAdmissionRejected &&
          composerImages?.supportsCurrentModel()) hideComposerError();
    },
    onProfileUpdated() {
      // A new model can unblock an interrupted session. Reinspect immediately
      // so a rejected old profile does not leave a stale recovery error card.
      void loadRecovery({ retry: true });
    },
  });
  $("#composer-model").addEventListener("change", () => setRun(activeRun));
  composerAgent = createComposerAgent({ select: $("#composer-agent"), navigation,
    sessionStore: sessionDetailStore, agentsStore, profile: () => composerProfile.selection(),
    blocked: () => Boolean(activeRun || messageActionBusy || purgeRecovery.isPaused() || composerProfile.isBusy() ||
      newTaskController?.isPreparing() || (newTaskController?.isBlocked() && !newTaskController?.canChangeProfile()) ||
      (draftStore.submissions(selectedDraftKey).length && !newTaskController?.canChangeProfile()) ||
      sessionDetailStore.get().data?.execution?.target ||
      (runsStore.get().data?.items ?? []).some(run => run.project_id === navigation.get().projectId &&
        run.session_id === navigation.get().sessionId && !terminalState(run)) ||
      targetState().runtimeChanged || (isRemoteTarget() && targetState().selected.mode !== "control")),
    onBusy: () => { setRun(activeRun); promptQueue.render(); },
    onSync: () => composerControls.sync(),
    onSelected: context => { applicationUi.selectAgent(context); if (context) { composerProfile.sync(); syncPromptPlaceholder(context.agent); } },
    beforeSelect: (id, signal) => applicationUi.beforeSelectAgent(id, signal),
  });
  window.addEventListener("pagehide", () => composerAgent.destroy(), { once: true });
  newTaskController = createNewTaskController({
    agentId: () => composerAgent.selection(),
    isWritePaused: purgeRecovery.isPaused,
    draftStore, newId: () => promptQueue.newId(), createSession,
    async cancelInput(task, input) {
      try { await promptQueue.stage(task.project_id, task.session_id, input); }
      catch (error) { if (error.code !== "queue_item_consumed") throw error; }
      await promptQueue.cancel(task.project_id, task.session_id, input.id);
    },
    async findSession(projectId, sessionId) {
      return (await api.get(`/projects/${projectId}/sessions/${sessionId}`)).data;
    },
    onPersisted(item, projectId) {
      submissionTimeline?.bindProject(projectId, draftStore.newTask()?.session_id);
      submissionTimeline?.accepted(item.id);
      const before = navigation.get();
      if (before.view === "workspace" && !before.sessionId &&
          (before.projectId || "default") !== projectId)
        navigation.revalidate();
      const route = navigation.get();
      if (route.view !== "workspace" || route.sessionId ||
          (route.projectId || "default") !== projectId) return;
      clearSubmittedComposer("", item);
      if (selectedDraftKey !== "") {
        selectedDraftKey = "";
        draftStore.select("");
      }
      setRun(activeRun);
    },
    onMigrated(key) {
      if (composerError.dataset.code === "new_task_unconfirmed") hideComposerError();
      showActiveSessions();
      const [projectId, sessionId] = key.split("/");
      const current = navigation.get();
      if (current.view === "workspace" && !current.sessionId &&
          current.projectId === projectId) {
        const returnFocus = composerError.contains(document.activeElement) ||
          document.activeElement === $("#composer-project");
        newTaskComposerFocus.migrate(projectId, sessionId);
        creatingSessionKey = key;
        migratedDraftTarget = key;
        navigation.select(projectId, sessionId);
        selectTimeline(projectId, sessionId);
        if (returnFocus && !prompt.disabled) prompt.focus({ preventScroll: true });
      }
    },
    onReview(error) {
      newTaskComposerFocus.cancel();
      const current = navigation.get();
      if (current.view === "workspace" && !current.sessionId) {
        showSendError(newTaskReviewError(), error, draftStore.submissions("")[0]?.id);
      } else toast(errorMessage(error), "error");
    },
    onChange() {
      if (!navigation.get().sessionId && draftStore.newTask() &&
          selectedDraftKey !== "") {
        selectedDraftKey = "";
        draftStore.select("");
      }
      if (!navigation.get().sessionId) setRun(activeRun);
      promptQueue.render();
    },
  });
  composerImages = createComposerImages({
    uploadImage: uploadImageWithRecovery, bindButton: false,
    onFiles: composerFileImports.importFiles,
    composer, prompt, button: $("#composer-attach"), input: $("#composer-file"),
    strip: $("#composer-images"), modelSelect: $("#composer-model"),
    navigation, modelsStore,
    sessionStore: sessionDetailStore,
    ensureSession: (text) => ensureSession(text, composerProfile.selection()),
    onChange(attachments) {
      composerAttachments = attachments;
      draftStore.edit(selectedDraftKey, composerText(), attachments);
      tokenMeter.refresh();
      syncSendDisabled();
    },
    async onBeforeRemove(owner, id) {
      const key = `${owner.projectId}/${owner.sessionId}`;
      // A queue poll may see the durable marker immediately. Persist the
      // current reference first, so it cannot delete an unsaved image before
      // the removal either commits or rolls back.
      if (!await draftStore.flush(key))
        throw new Error(t("image.removeRollback", {},
          "草稿未保存，图片已恢复"));
      try { await api.markImageDiscard(owner.projectId, owner.sessionId, id); }
      catch (error) {
        // The image still belongs to the saved draft. Report that state,
        // rather than showing an untranslated queue/storage error.
        const retained = new Error(error?.message ?? "");
        retained.code = error?.code === "queue_cleanup_full"
          ? "image_cleanup_full" : "image_cleanup_unavailable";
        retained.cause = error;
        throw retained;
      }
    },
    async onRemove(owner, id, previous) {
      const key = `${owner.projectId}/${owner.sessionId}`;
      let saved = false;
      try { saved = await draftStore.flush(key); }
      finally {
        if (!saved) draftStore.editAttachments(key, previous, true);
      }
      if (!saved) return false;
      try { await api.deleteImage(owner.projectId, owner.sessionId, id); }
      catch (error) {
        // The draft no longer references this image. A transient DELETE
        // failure must use the same retry path as discarded uploads and
        // removed queue items, even if the user has left this session.
        if (error?.code !== "attachment_not_found")
          promptQueue.rememberUnusedImages(owner.projectId, owner.sessionId, [id]);
      }
      if (selectedOwnsDraft(key) && ["image_cleanup_unavailable",
        "image_cleanup_full"].includes(composerError.dataset.code))
        hideComposerError();
      return true;
    },
    onUploading(uploading) {
      if (uploading && ["image_model_unsupported", "image_selection_invalid"]
        .includes(composerError.dataset.code)) hideComposerError();
      setRun(activeRun);
    },
    onDiscardedUpload(owner, id) {
      promptQueue.rememberUnusedImages(owner.projectId, owner.sessionId, [id]);
    },
    onError: showComposerError,
  });
  composerImages.set(composerAttachments);
  recoveryDock = createRecoveryDock({
    ...conversationDocks.recovery,
    store: recoveryStore,
    onStateChange: syncRecoveryAction,
    onError: showResumeError,
    isContinuing: data => {
      if (!data?.session_id || activeRun) return true;
      const { managed, paused, items } = promptQueue.snapshot(data.project_id, data.session_id);
      const head = items.find(item => item.state !== "cancelled");
      // A queued follow-up is not itself a running turn. Only an actual
      // dispatch or steering handoff should suppress a manual continuation.
      return managed && !paused && (head?.state === "sending" ||
        head?.priority && head.state === "pending" && !data.user_stopped);
    },
    onResume: (run, owner) => {
      const ownsView = recoveryMatchesWorkspace(owner, navigation.get());
      if (ownsView) {
        monitorRun(run);
        if (composerError.dataset.code === "recovery_required") hideComposerError();
      }
      void Promise.all([loadRuns(), loadTasks(), ...(ownsView ? [refreshSelectedTimeline()] : [])]);
    },
  });

  const account = createAccount({ navigation, onModelsChange: loadModels });
  window.addEventListener("pagehide", () => account.dispose(), { once: true });
  const remotePanel = createRemotePanel();
  const serviceSettings = createServiceSettings($("#service-panel"), { api, modelsStore, loadModels, agentsStore, loadAgents, projectsStore, sessionsStore, loadSessions,
    isRemoteTarget, subscribeTarget, copyText,
    openSession(projectId, sessionId) {
      if (isRemoteTarget()) return;
      showActiveSessions();
      navigation.select(projectId, sessionId);
      closeDrawers();
    } });
  const webSearchSettings = createWebSearchSettings($('[data-settings-panel="web-search"]'), {
    onApplied: () => Promise.allSettled([loadSettings(), loadBootstrap(), loadCatalogs()]),
  });
  settingsStore.subscribe(({ status, data }) => {
    if (status === "ready" && data?.etag) webSearchSettings.refreshRevision(data.etag);
  });
  setTargetSwitchGuard(async ({ copyDrafts = false } = {}) => {
    if (!applicationUi.canLeave()) throw new ApiError(uiText("ui.app.saveWorkspaceEditsOrWaitForBrowserOperationsTo", {}, "请先保存工具工作区的编辑内容，或等待浏览器操作完成后再切换设备"), { code: "target_workbench_pending" });
    if (settingsView?.hasPendingChanges() || remotePanel.hasPendingChanges() ||
        webSearchSettings.hasPendingChanges() || resourcePanels.hasPendingChanges())
      throw new ApiError(uiErrorText("error.detail.saveOrDiscardSettingsBeforeChangingDevices", {}, "Save or discard settings before changing devices"), { code: "target_settings_pending" });
    if (modelHandoff || hasPendingApiWrites()) return false;
    if (copyDrafts) {
      await copyText(JSON.stringify({ target: targetState().selected, drafts: draftStore.unsentSnapshots() }, null, 2));
      return true;
    }
    return await draftStore.flushAll() && !draftStore.hasUnsaved() && !hasPendingApiWrites();
  });
  const resourcePanels = createResourcePanels();
  let settingsView, settingsImport;
  function loadSettingsView() {
    settingsImport ??= import("./features/settings/settings-view.js").then(view => {
      settingsView = view.createSettingsView({
        form: $("#settings-form"), store: settingsStore, navigation,
        onApplied: () => Promise.all([loadBootstrap(), loadCatalogs()]),
      });
    }).catch(error => {
      settingsImport = null;
      throw error;
    });
    return settingsImport;
  }
  const deliveries = createDeliveryCenters({ updateRoot: $("#update-settings"), navigation,
    openDevices: () => document.querySelector("#open-devices")?.click(), openAccount: () => account.open() });
  const purgeConfirmation = createProjectPurgeConfirmation({
    dialog: $("#project-purge-confirm-dialog"), recovery: purgeRecovery,
    onResolved: () => {
      void loadProjects();
      // Native dialog close restores its previous focus after this callback.
      // Focus the result panel only after that restoration has settled.
      window.requestAnimationFrame(() => purgeRecoveryPanel.focus());
    },
  });
  const projectManagement = createProjectManagement({
    projectsStore, purgeRecovery, purgeConfirmation, focusProject: manageSidebarProjects,
  });
  const memoryManagement = createMemoryManagement({
    panel: $('[data-settings-panel="memory"]'), projectsStore,
    openEditor: openMemoryPanel, openDirectory: openMemoryDirectory,
  });
  const purgeRecoveryPanel = createProjectPurgeRecoveryPanel({
    dialog: $("#project-purge-recovery-dialog"),
    panel: $("#project-purge-recovery"), notice: $("#project-purge-notice"),
    recovery: purgeRecovery, navigation,
    unsentSnapshots: draftStore.unsentSnapshots,
    onReview: (intent, origin) => projectManagement.openPurgeReview(intent, origin),
  });
  const schedulePanel = createSchedulePanel({
    panel: schedulesWorkspace,
    projectsStore, agentsStore, modelsStore,
  });
  const submissionRows = element("ol", { className: "timeline submission-timeline", attrs: { "aria-label": uiMessage("submission.pending", {}, "正在提交的消息") } });
  submissionTimeline = createSubmissionTimeline({ container: submissionRows, host: $(".conversation"),
    isWritable: () => sessionWritable && !composerStopDisabled() && !activeRun && !submissionTimeline?.busy(),
    scope: () => promptQueue.stamp(),
    onPresentationChange: () => promptQueue.render(),
    onProjectionChange: () => { timelineView.refresh(); submissionCoordinator?.schedule(); syncSendDisabled(); renderRunStatus(); },
    onEdit: (row, opener) => { void editStoppedMessage(row, opener).catch(error => {
      if (selectedKey === `${row.projectId}/${row.sessionId}`) actionFeedback(error);
    }); },
    snapshot() {
      const route = navigation.get(), projectId = route.projectId || "default";
      const task = draftStore.newTask();
      const sessionId = route.sessionId || (task?.project_id === projectId ? task.session_id : "");
      const queue = route.sessionId ? promptQueue.snapshot(projectId, sessionId) : {};
      const ids = new Set((queue.items ?? []).map(item => item.id));
      const entries = [...(queue.items ?? []), ...draftStore.submissions(route.sessionId ? `${projectId}/${sessionId}` : "")
        .filter(item => !ids.has(item.id))];
      const history = timelineStore.get().data;
      return { projectId, sessionId, entries, active: activeRun, paused: queue.paused, error: queue.error,
        awaitingPredecessor: Boolean(queue.managed && queue.last_run_id),
        storageWaitKey: activeRun?.project_id === projectId && activeRun?.session_id === sessionId
          ? runStorageWaitKey(activeRun) : "",
        events: history?.projectId === projectId && history?.sessionId === sessionId ? history.events : [] };
    },
  });
  submissionCoordinator = createSubmissionCoordinator({
    scope: () => promptQueue.stamp(), rows: () => submissionTimeline.receiptRows(),
    status: (id, value) => { submissionTimeline.status(id, value); syncSendDisabled(); },
    read: row => promptQueue.status(row.projectId, row.sessionId, row.id),
    cancel: row => promptQueue.cancel(row.projectId, row.sessionId, row.id),
    async prepareCancel(row, assert) {
      newTaskController.cancelIntent(row.id);
      const recovery = createRequestRecovery();
      try {
        await recovery.request(async () => {
          assert();
          if (!row.sessionId) throw new ApiError("Waiting for session admission", { code: "session_runtime_busy", status: 409 });
          return (await api.get(`/projects/${row.projectId}/sessions/${row.sessionId}`)).data;
        }, { retryable: error => error?.code === "session_runtime_busy" || error?.status === 404 || isTransientReadError(error) });
        assert();
        await promptQueue.select(row.projectId, row.sessionId); assert();
        if (!promptQueue.find(row.projectId, row.sessionId, row.id) &&
            !await promptQueue.status(row.projectId, row.sessionId, row.id)) {
          assert();
          try { await promptQueue.stage(row.projectId, row.sessionId,
            { id: row.id, text: row.text, attachments: row.attachments || [], interrupt: Boolean(row.interrupt || row.priority), profile: row.profile }); }
          catch (error) { if (error.code !== "queue_item_consumed") throw error; }
        }
      } finally { recovery.dispose(); }
    },
    changed(row, value) {
      if (value.cancel_requested && value.terminal && composerErrorState?.submissionId === row.id &&
          selectedOwnsDraft(`${row.projectId}/${row.sessionId}`)) hideComposerError();
      const stopped = applySubmissionCancellation(activeRun, row, value);
      if (stopped !== activeRun) setRun(stopped);
      if (value.executed && selectedOwnsDraft(`${row.projectId}/${row.sessionId}`)) void refreshSelectedTimeline();
      void loadRuns();
    },
    failure(row, error) {
      // The row already shows an unconfirmed stop and continues polling.
      if (!isTransientReadError(error) && selectedKey === `${row.projectId}/${row.sessionId}`)
        actionFeedback(error);
    },
  });
  timelineStore.subscribe(() => submissionTimeline.render());
  navigation.subscribe(() => submissionTimeline.render());
  window.addEventListener("pagehide", () => { submissionCoordinator.destroy(); submissionTimeline.destroy(); }, { once: true });

  function composerRecovery() {
    const route = navigation.get();
    if (!sessionWritable || !route.sessionId || route.view !== "workspace" || !recoveryDock) return null;
    const { projectId, sessionId } = route;
    const matches = record => recoveryMatchesWorkspace(record, route);
    const data = recoveryStore.get().data;
    const released = matches(stoppedRecoveryOwner) ? stoppedRecoveryOwner : null;
    return composerContinuation({
      run: activeRun, released, data: matches(data) ? data : null,
      turn: matches(data) ? recoveryDock.action() : null,
      goal: goals.current(projectId, sessionId),
      queue: promptQueue.snapshot(projectId, sessionId),
      submitting: matches(continuationRequest),
      inspecting: matches(stoppedRecoveryRequest),
    });
  }

  function selectedModelHandoff() {
    return modelHandoff?.current() ? modelHandoff : null;
  }

  function syncRecoveryAction() {
    syncSendDisabled();
    renderRunStatus();
  }

  function syncSendDisabled() {
    const localCommand = slashCommands.isExact(prompt.value.trim());
    const extractingQueue = Boolean((queueEditKey && queueEditKey === selectedKey) ||
      (messageEditingKey && messageEditingKey === selectedKey));
    prompt.readOnly = extractingQueue;
    composerContext?.render();
    $("#composer-attach").disabled = extractingQueue;
    const phase = runStops.phase(activeRun?.id);
    const recovery = composerRecovery();
    const handoff = selectedModelHandoff();
    const submissionStopping = !activeRun && submissionTimeline?.pending().some(row => row.displayPhase === "stopping");
    const stopLabel = submissionStopping ? uiMessage("submission.stopping") : phase === "waiting"
      ? uiMessage("shell.stopWaiting", {}, "连接恢复后停止任务")
      : phase || activeRun?.cancel_requested
        ? uiMessage("task.stopping", {}, "正在停止…") : uiMessage("shell.stop");
    renderComposerAction(send, {
      running: Boolean(activeRun && !recovery?.schedule ||
        !recovery && (slashCommands.pendingCount() || submissionTimeline?.busy())),
      hasDraft: Boolean(prompt.value.trim() || composerContext?.hasContexts() ||
        composerAttachments.length || composerImages?.isUploading() || composerFileImports?.isBusy()),
      sendDisabled: sendBlockedByState || composerProfile?.loginBlock() ||
        extractingQueue || composerAgent?.isBusy() || recovery?.busy || handoff ||
        ((composerImages?.isUploading() || composerFileImports?.isBusy() ||
          composerImages?.hasUnsupportedDraft()) && !localCommand),
      stopDisabled: composerStopDisabled() || handoff || activeRun?.finishing,
      stopBusy: Boolean(submissionStopping || activeRun &&
        (activeRun.cancel_requested || runStops.has(activeRun.id))),
      resume: Boolean(recovery || handoff),
      resumeDisabled: sendBlockedByState || extractingQueue || composerAgent?.isBusy() ||
        composerProfile?.isBusy() || (!handoff && !recovery?.ready && !recovery?.busy),
      resumeBusy: recovery?.busy || handoff,
      queue: Boolean(activeRun || (!navigation.get().sessionId && newTaskController?.isBusy())),
      stopLabel,
    });
  }

  function composerStopDisabled() {
    return submissionTimeline?.pending().some(row => row.edit && ["updating", "sending"].includes(row.phase)) ||
      purgeRecovery.isPaused() || (isRemoteTarget() &&
      (targetState().runtimeChanged || targetState().selected.mode === "view"));
  }

  function renderRunStatus() {
    agentThreads.refreshAction();
    const shown = displayedRun ?? { state: sessionWritable ? "idle" : selectedSessionStatus };
    const stopPhase = runStops.phase(activeRun?.id);
    const recovery = composerRecovery();
    const pending = !activeRun && !recovery && submissionTimeline?.pending().find(row =>
      !["failed", "cancelled", "completed"].includes(row.displayPhase) && !row.error);
    const handoff = selectedModelHandoff();
    const wait = !recovery && (runStorageWaitKey(activeRun) || modelWaitKey(activeRun?.execution_state));
    runStatus.dataset.state = handoff || pending || recovery?.busy || recovery?.checking || wait ? "preparing" : recovery ? "cancelled" : shown.state;
    writeUiText(runStatus.lastElementChild, handoff ? uiMessage("profile.switching") : pending
      ? uiMessage(pending.displayPhase === "stopping" ? "submission.stopping" :
          pending.displayPhase === "unconfirmed" ? "submission.confirming" :
          pending.displayPhase === "saving" ? "submission.saving" :
          pending.displayPhase === "edit_saved" ? "submission.editSaved" : "submission.preparing")
      : stopPhase === "waiting" ? uiMessage("shell.stopWaiting", {}, "连接恢复后停止任务")
      : recovery?.busy ? uiMessage("recovery.continuing")
      : stopPhase || activeRun?.cancel_requested ? uiMessage("task.stopping", {}, "正在停止…")
      : wait ? uiMessage(wait)
      : activeRun?.finishing || runAwaitingRelease(activeRun, timelineStore.get().data)
        ? uiMessage("task.finishing", {}, "正在结束上一轮…") : recovery?.checking
          ? uiMessage("recovery.checking") : recovery
          ? uiMessage(recovery.busy ? "recovery.continuing" : "recovery.title") : runStateText(shown.state));
  }

  function setRun(run) {
    if (observeRun.isRetired(run)) run = null;
    run = observeRun(run);
    if (!run || terminalState(run) || activeRun?.id !== run.id) { runPollReads.cancel(); missingRunReads.cancel(); }
    if (resolvesRunStopError(composerErrorState?.error, run)) hideComposerError();
    if (run?.id && composerErrorState?.error?.invalidPollFor === run.id) hideComposerError();
    const previousRun = activeRun;
    const wasActive = Boolean(previousRun);
    const previousStorageWait = runStorageWaitKey(activeRun);
    activeRun = run && !terminalState(run) ? run : null;
    if (resourceRefresh && wasActive !== Boolean(activeRun)) {
      scheduleRunsRefresh();
      scheduleApprovalRefresh();
      if (!activeRun) resourceRefresh.request(["asks", "approvals"]);
    }
    watchTimelineRun(activeRun);
    const released = previousRun && (run?.id === previousRun.id && terminalState(run) ||
      !run && observeRun.isRetired(previousRun));
    if (activeRun) stoppedRecoveryOwner = null;
    else if (released && recoveryMatchesWorkspace(previousRun, navigation.get())) {
      const mayContinue = run?.resume_required ?? (run?.state !== "succeeded");
      stoppedRecoveryOwner = { ...previousRun, ...run, resume: mayContinue,
        inspection: recoveryStore.get().data?.inspection_id ?? 0 };
      // Live resource reads can finish before the run releases the session.
      // Inspect again using the now-authoritative terminal run state.
      void loadRecovery({ retry: true });
      void goals.refresh();
    }
    timelineView.refresh();
    if (wasActive !== Boolean(activeRun) || previousStorageWait !== runStorageWaitKey(activeRun)) promptQueue.render();
    const guide = settingsStore.get().data?.composer?.submit_mode === "guide";
    displayedRun = run;
    renderRunStatus();
    const route = navigation.get();
    const creatingNewTask = !route.sessionId &&
      Boolean(newTaskController?.isBusy());
    const pendingNewTask = !route.sessionId && Boolean(draftStore.newTask());
    const migratingNewTask = !route.sessionId &&
      Boolean(newTaskController?.isMigrating());
    const selectingProjectDraft = !route.sessionId && selectedDraftKey === "" &&
      !pendingNewTask && !projectDraftSelection?.owner();
    const firstSubmission = draftStore.submission(selectedDraftKey);
    const creatingSession = Boolean(creatingSessionKey) &&
      creatingSessionKey === `${route.projectId}/${route.sessionId}`;
    const serviceFailed = Boolean(bootstrapFailure());
    const pendingCatalog = [modelsStore, agentsStore].map(store => store.get())
      .find(state => state.updatedAt === 0 && state.status !== "ready");
    const pendingSettings = settingsStore.get().data === null ? settingsStore.get() : null;
    const loginBlock = composerProfile.loginBlock();
    const targetBlocked = isRemoteTarget() && (!targetState().connected || targetState().runtimeChanged || targetState().selected.mode === "view");
    if (newTaskController?.isPreparing() || migratingNewTask)
      newTaskComposerFocus.capture();
    // Keep keyboard focus while a newly created session loads its detail.
    prompt.disabled = serviceFailed || targetBlocked || messageActionBusy || purgeRecovery.requiresReview() ||
      selectingProjectDraft ||
      projectDraftSelection?.isMigrating() ||
      newTaskController?.isPreparing() ||
      (!sessionWritable && !creatingSession) || migratingNewTask;
    newTaskComposerFocus.restore();
    sendBlockedByState = Boolean(pendingCatalog || pendingSettings) || serviceFailed || targetBlocked || localServiceReconnecting || purgeRecovery.isPaused() || !(sessionWritable || creatingSession) ||
      messageActionBusy ||
      !draftStore.isLoaded(selectedDraftKey) ||
      selectingProjectDraft ||
      draftStore.isRunUncertain(selectedDraftKey) ||
      draftStore.submissions(selectedDraftKey).length >= 20 ||
      projectDraftSelection?.isMigrating() ||
      newTaskController?.isPreparing() ||
      (!route.sessionId && Boolean(newTaskController?.isBlocked())) ||
      migratingNewTask ||
      Boolean(submissionController?.isReleasing(selectedKey));
    syncSendDisabled();
    composerImages?.setWritable(!serviceFailed && !targetBlocked && !localServiceReconnecting && !messageActionBusy && !purgeRecovery.isPaused() &&
      sessionWritable && !creatingSession && !pendingNewTask);
    composerProfile.setRunActive(Boolean(activeRun),
      creatingNewTask || messageActionBusy || purgeRecovery.isPaused() || selectedModelHandoff());
    composerAgent?.sync();
    writeUiText(composerHint, purgeRecovery.isPaused()
      ? !purgeRecovery.requiresReview()
        ? purgeRecovery.get().error && !purgeRecovery.get().busy ? errorMessage(purgeRecovery.get().error)
          : uiMessage("purgeRecovery.checkingService")
        : uiMessage(purgeRecovery.get().writeConflictReason === "restart" ? "shell.serviceRestartedTitle" : "error.purgeReviewRequired")
      : localServiceReconnecting ? uiMessage("shell.connecting", {}, "正在连接本地服务…") : messageActionBusy
      ? uiMessage("messageAction.busy", {}, "请等待当前消息操作完成")
      : loginBlock ? modelErrorMessage(loginBlock, "")
      : pendingCatalog ? pendingCatalog.status === "error"
        ? errorMessage(pendingCatalog.error)
        : uiMessage("resource.loading", {}, "正在载入资源…")
      : pendingSettings ? pendingSettings.status === "error"
        ? errorMessage(pendingSettings.error)
        : uiMessage("settings.loading", {}, "正在读取当前配置…")
      : draftStore.isRunUncertain(selectedDraftKey)
      ? uiMessage("composer.hintReviewRun") : (selectingProjectDraft ||
          !draftStore.isLoaded(selectedDraftKey))
      ? uiMessage("composer.hintLoadingDraft") : !route.sessionId && newTaskController?.isBlocked()
      ? uiMessage(draftStore.newTask()?.phase === "rejected"
        ? "composer.hintRejectedSubmission" : "composer.hintReviewSubmission") : firstSubmission?.state === "rejected"
      ? uiMessage("composer.hintRejectedSubmission") : firstSubmission?.state === "waiting_capacity"
      ? uiMessage("queue.waitingCapacity") : firstSubmission?.state === "posting" &&
          !submissionController?.isBusy(selectedKey)
      ? uiMessage("composer.hintReviewSubmission") : draftStore.submissions(selectedDraftKey).length
      ? uiMessage("composer.hintSavingSubmission") : activeRun
      ? (guide
        ? uiMessage("composer.hintGuide", {}, "Enter 中断并发送 · Ctrl Enter 排队")
        : uiMessage("composer.hintQueue", {}, "Enter 排队 · Ctrl Enter 中断并发送"))
      : route.sessionId && runsStore.get().status === "error"
      ? uiMessage("composer.hintRunListUnavailable")
      : uiMessage("composer.hintIdle", {}, "Enter 发送 · Shift Enter 换行"));
    writeUiText($("#shortcut-enter-description"), guide
      ? uiMessage("composer.shortcutEnterGuide", {}, "发送；运行中中断并优先发送")
      : uiMessage("composer.shortcutEnterQueue", {}, "发送；运行中加入待发送队列"));
    writeUiText($("#shortcut-control-enter-description"), guide
      ? uiMessage("composer.shortcutControlGuide", {}, "运行中加入待发送队列")
      : uiMessage("composer.shortcutControlQueue", {}, "中断当前运行，优先发送输入"));
    mobileActivity.hidden = !activeRun && !creatingNewTask;
    submissionTimeline?.render();
  }
  settingsStore.subscribe(state => {
    setRun(activeRun);
    if (state.status === "ready") void resumeSettingsLocaleInitialization();
  });
  let readyModelCatalog = "";
  modelsStore.subscribe(state => {
    setRun(activeRun);
    if (state.status !== "ready") return;
    if (state.data?.login_state !== "ready") { readyModelCatalog = ""; return; }
    const generation = String(state.data.generation);
    if (readyModelCatalog === generation) return;
    readyModelCatalog = generation;
    const { projectId, sessionId } = navigation.get();
    if (!sessionId) return;
    // Recovery can precede account restoration. Reinspect after publication;
    // never replay a user submission or change its saved model here.
    void Promise.all([loadSession(projectId, sessionId), loadRecovery({ retry: true })])
      .then(() => { setRun(activeRun); void dispatchQueued(); });
  });
  agentsStore.subscribe(() => setRun(activeRun));
  let purgeWasPaused = purgeRecovery.isPaused();
  purgeRecovery.subscribe(() => {
    const paused = purgeRecovery.isPaused();
    setRun(activeRun);
    if (purgeWasPaused && !paused) {
      if (!isRemoteTarget()) liveConnection.start(currentPageWriteToken());
      void resumeSettingsLocaleInitialization();
      draftStore.resumeSaves();
      void projectDraftSelection.restoreLegacy();
      void newTaskController.reconcile();
      if (selectedKey) void submissionController.reconcile(selectedKey);
      // An early recovery inspection can finish before startup's write gate.
      // Admit it only now; waiting for permission must not consume its attempt.
      void loadRecovery();
    }
    purgeWasPaused = paused;
  });

  function currentExportSession() {
    const route = navigation.get();
    const session = sessionDetailStore.get().data;
    return route.view === "workspace" && session?.project_id === route.projectId &&
      session?.id === route.sessionId ? session : null;
  }

  function updateExportButtons() {
    const available = Boolean(currentExportSession());
    for (const button of exportButtons) button.disabled = !available;
  }

  function syncPromptPlaceholder(agent = composerAgent?.selection() || "mdo.default") {
    const name = agentLabel((agentsStore.get().data?.items || []).find(item => item.id === agent) || { id: agent });
    writeUiAttribute(prompt, "placeholder", sessionWritable ? uiMessage("composer.agentPrompt", { agent: name }, "向{agent}描述任务…")
      : selectedSessionStatus === "loading" ? uiMessage("sessionLoad.loadingTitle")
      : selectedSessionStatus === "unavailable" ? uiMessage("sessionLoad.failedTitle")
      : uiMessage("composer.readOnly", {}, "该会话不可运行；请先恢复到进行中"));
  }

  function sessionStatusSuffix(status) {
    if (status === "archived") return ` · ${t("run.archived")}`;
    if (status === "trash") return ` · ${t("run.trash")}`;
    return "";
  }

  sessionDetailStore.subscribe((state) => {
    const session = state.data;
    updateExportButtons();
    sessionWritable = session ? session.status === "active" : !navigation.get().sessionId;
    selectedSessionStatus = session?.status ?? (navigation.get().sessionId
      ? state.status === "error" ? "unavailable" : "loading" : "active");
    promptQueue.render();
    syncPromptPlaceholder();
    setRun(activeRun);
    focusForkComposerWhenReady();
    if (session) {
      const title = session.title || t("nav.untitled");
      writeUiText(sessionTitle, title);
      const statusText = sessionStatusSuffix(session.status);
      writeUiText(sessionSubtitle, `${session.agent_id} · ${session.model_id}${statusText}`);
      writeUiText(mobileTitle, title);
      writeUiText(mobileMeta, statusText);
    }
  });
  createSessionLoadNotice({ navigation, store: sessionDetailStore,
    timeline: timelineStore, onRetryHistory: reloadSelectedTimeline,
    conversation: $(".conversation"), notice: $("#conversation-load"),
    heading: $("#conversation-load-title"),
    description: $("#conversation-load-description"),
    retry: $("#conversation-load-retry"), sessionTitle, sessionSubtitle,
    mobileTitle, mobileMeta, prompt });
  subscribeLocale(() => {
    renderDraftStatus();
    setRun(activeRun);
    syncPromptPlaceholder();
    syncRuntimeLabel();
    const focusedAction = composerError.contains(document.activeElement)
      ? [...composerError.querySelectorAll(".composer-error-action")]
        .indexOf(document.activeElement) : -1;
    const currentError = composerErrorState;
    if (composerError.dataset.code === "recovery_required")
      showComposerError(recoveryRequiredError(), currentError?.note);
    else if (composerError.dataset.code === "run_admission_uncertain")
      showComposerError(uncertainRunError(), currentError?.note);
    else if (composerError.dataset.code === "submission_unconfirmed")
      showComposerError(submissionUncertainError(), currentError?.note);
    else if (composerError.dataset.code === "submission_rejected")
      showComposerError(submissionRejectedError(), currentError?.note);
    else if (composerError.dataset.code === "new_task_unconfirmed")
      showComposerError(newTaskReviewError(), currentError?.note);
    else if (!composerError.hidden && currentError)
      showComposerError(currentError.error, currentError.note);
    if (currentError?.submissionId && !composerError.hidden) {
      composerErrorState.submissionId = currentError.submissionId;
      submissionTimeline?.attachError(composerError, currentError.submissionId);
    }
    if (focusedAction >= 0)
      (composerError.querySelectorAll(".composer-error-action")[focusedAction] ?? prompt)
        .focus({ preventScroll: true });
    writeUiText(skipLink, uiMessage(settingsActive ? "shell.skipSettings" :
      schedulesActive ? "shell.skipSchedules" : "shell.skip"));
    const session = sessionDetailStore.get().data;
    if (session && selectedKey === `${session.project_id}/${session.id}`) {
      const statusText = sessionStatusSuffix(session.status);
      writeUiText(sessionSubtitle, `${session.agent_id} · ${session.model_id}${statusText}`);
      writeUiText(mobileMeta, statusText);
      if (!session.title) {
        writeUiText(sessionTitle, uiMessage("nav.untitled"));
        writeUiText(mobileTitle, uiMessage("nav.untitled"));
      }
    } else if (!selectedKey) {
      writeUiText(sessionTitle, uiMessage("shell.newTask"));
      writeUiText(sessionSubtitle, uiMessage("shell.newTaskSubtitle", {
        project: $("#composer-project").value || "default" }));
      writeUiText(mobileTitle, uiMessage("shell.newTask"));
      writeUiText(mobileMeta, "");
    }
  });

  function bootstrapFailure() {
    const state = bootstrapStore.get();
    if (state.status !== "ready" || state.data?.stage !== "failed") return "";
    const message = state.data.message || "";
    if (message.includes("external Home is already in use"))
      return t("shell.homeInUse", {},
        "便携数据目录正由另一个 mdo 进程使用。请关闭那个实例后重启当前程序。");
    return t("shell.bootstrapFailed", { message },
      `本地服务初始化失败：${message}`);
  }

  function syncRuntimeLabel() {
    const state = bootstrapStore.get();
    if (isRemoteTarget() && (!targetState().connected || targetState().runtimeChanged)) {
      runtimeState.dataset.state = "error";
      writeUiText(runtimeLabel, `${targetState().selected.name} · ${t("devices.offlineShort", {}, "离线")}`);
      return;
    }
    const failure = bootstrapFailure();
    if (!failure && !isRemoteTarget() && localServiceReconnecting) {
      runtimeState.dataset.state = "loading";
      writeUiText(runtimeLabel, uiMessage("shell.connecting", {}, "正在连接本地服务…"));
      return;
    }
    runtimeState.dataset.state = state.status === "error" || failure ? "error"
      : state.data?.ready ? "ready" : "loading";
    writeUiText(runtimeLabel, failure || (state.status === "error"
      ? errorMessage(state.error)
      : state.data?.ready
        ? isRemoteTarget() ? `${targetState().selected.name} · ${state.data.version}`
          : uiMessage("shell.localService", { version: state.data.version }, `本地服务 ${state.data.version}`)
        : state.data?.message || uiMessage("shell.connecting", {}, "正在连接本地服务…")));
    if (failure || composerError.dataset.code === "bootstrap_failed") {
      hideComposerError();
      renderDraftStatus();
      setRun(activeRun);
    }
  }
  bootstrapStore.subscribe(syncRuntimeLabel);
  let targetConnected = targetState().connected;
  let targetRoute = targetState().route;
  subscribeTarget(state => {
    const route = navigation.get();
    goals.select(route.projectId, route.view === "workspace" ? route.sessionId : "",
      state.selected ? `${state.selected.owner}/${state.selected.id}` : "local");
    setRun(activeRun); syncRuntimeLabel();
    if (!isRemoteTarget()) return;
    if (state.connected && targetConnected && targetRoute && state.route !== targetRoute)
      liveConnection.recheck();
    targetRoute = state.route;
    if (state.runtimeChanged) runStops.clear();
    if (state.connected && !targetConnected && !state.runtimeChanged) {
      if (composerError.dataset.code === "remote_offline") hideComposerError();
      void purgeRecovery.refresh().then(() => {
        liveConnection.start(currentPageWriteToken());
        runStops.resume();
        if (!purgeRecovery.isPaused()) {
          draftStore.resumeSaves({ retryReads: true });
          void projectDraftSelection.restoreLegacy();
        }
        return Promise.allSettled([loadBootstrap(), loadSettings(), loadCatalogs(), loadSessions(), loadRuns(), loadApprovals()]);
      });
    }
    targetConnected = state.connected;
  });

  function confirmMissingRun(owner) {
    if (missingRunId === owner.id) return;
    const version = routeVersion, key = selectedKey, origin = promptQueue.stamp();
    const current = () => routeVersion === version && selectedKey === key &&
      promptQueue.stamp() === origin && activeRun?.id === owner.id;
    missingRunId = owner.id;
    // A list alone may be stale. Confirm this exact native identity before
    // retiring an in-memory reservation; transport errors prove nothing.
    void missingRunReads.read(owner).then(run => { if (current()) setRun(run); }).catch(error => {
      if (!current() || error?.name === "AbortError") return;
      if (error?.status === 404 && error?.code === "run_not_found") {
        observeRun.retire(owner);
        runStops.forget(owner.id); setRun(null);
        void Promise.allSettled([refreshSelectedTimeline(), refreshSelectedQueue(), loadRecovery()]);
      }
    }).finally(() => { if (missingRunId === owner.id) missingRunId = ""; });
  }

  function findActiveRun() {
    const items = (runsStore.get().data?.items ?? []).map(observeRun);
    for (const run of items) runStops.observe(run);
    if (stoppedRecoveryOwner) {
      const ended = items.find(item => item.id === stoppedRecoveryOwner.id);
      if (ended?.continue_revision > stoppedRecoveryOwner.continue_revision) {
        stoppedRecoveryOwner = { ...stoppedRecoveryOwner, continue_revision: ended.continue_revision,
          continue_pending: ended.continue_pending };
        if (ended.continue_blocked) {
          showComposerError(localComposerError("", t("recovery.unavailable", {}, "恢复状态不可用"), "recovery_required"));
        }
        void loadRecovery({ retry: true });
      }
    }
    const selected = navigation.get();
    const run = [...items].reverse().find((item) =>
      item.project_id === selected.projectId && item.session_id === selected.sessionId &&
      !observeRun.isRetired(item) && !terminalState(item));
    if (run) {
      monitorRun(run);
      void maybeCancelPriorityRun();
    }
    else if (!activeRun || (runsStore.get().status === "ready" &&
        runsStore.get().data?.items?.some((item) => item.id === activeRun.id && terminalState(item)))) {
      const finished = items.find((item) => item.id === activeRun?.id);
      setRun(finished ?? null);
      void dispatchQueued();
    } else if (runsStore.get().status === "ready") confirmMissingRun(activeRun);
  }
  runsStore.subscribe(findActiveRun);
  runsStore.subscribe(() => { void promptQueue.flushUnusedImages(); });
  let shownFinishing = false;
  timelineStore.subscribe(() => {
    const finishing = runAwaitingRelease(activeRun, timelineStore.get().data);
    if (shownFinishing === finishing) return;
    shownFinishing = finishing;
    setRun(activeRun); promptQueue.render();
    if (finishing) { void loadRuns(); void refreshSelectedQueue(); }
  });

  function scheduleRunPoll(delay = 2500) {
    runPollReads.cancel();
    window.clearTimeout(runMonitor);
    runMonitor = 0;
    if (document.hidden || settingsActive || schedulesActive || liveConnection.isConnected()) return;
    runMonitor = window.setTimeout(async () => {
      if (!activeRun || document.hidden || settingsActive || schedulesActive || liveConnection.isConnected()) return;
      const runId = activeRun.id;
      const version = routeVersion;
      const key = selectedKey;
      const stillSelected = () => routeVersion === version && selectedKey === key;
      const stillPollingRun = () => stillSelected() && activeRun?.id === runId;
      const resumeCurrentRun = () => {
        if (activeRun?.id === runId && selectedKey === key && !document.hidden)
          scheduleRunPoll();
      };
      let responseApplied = false;
      try {
        const run = await readRunForMonitor(activeRun);
        // Cancellation releases the read; selection guards also fence later
        // timeline and queue refreshes after its authoritative result.
        if (!stillPollingRun()) { resumeCurrentRun(); return; }
        const returnFocus = document.activeElement === send;
        setRun(run);
        responseApplied = true;
        await Promise.all([refreshSelectedTimeline(), refreshSelectedAsks()]);
        if (!stillSelected() || (activeRun && activeRun.id !== runId)) {
          resumeCurrentRun();
          return;
        }
        if (terminalState(run)) {
          await Promise.all([loadSessions(), loadRuns(), loadTasks(), loadRecovery()]);
          if (!stillSelected() || (activeRun && activeRun.id !== runId)) {
            resumeCurrentRun();
            return;
          }
          await refreshSelectedQueue();
          if (!stillSelected() || (activeRun && activeRun.id !== runId)) {
            resumeCurrentRun();
            return;
          }
          if (returnFocus &&
              (document.activeElement === send ||
                document.activeElement === document.body) &&
              !prompt.disabled &&
              shell.dataset.sidebar !== "open" &&
              !document.querySelector("dialog[open]"))
            prompt.focus({ preventScroll: true });
          return;
        }
        if (stillPollingRun()) scheduleRunPoll();
      } catch (error) {
        if (error?.name === "AbortError") return;
        if (!stillSelected() || (!responseApplied && !stillPollingRun()) ||
            (activeRun && activeRun.id !== runId)) {
          resumeCurrentRun();
          return;
        }
        if (isTransientReadError(error)) {
          if (stillPollingRun()) scheduleRunPoll(Math.min(delay * 2, 15_000));
        } else if (!responseApplied && error?.code === "invalid_response") {
          // A malformed read cannot release this run or admit a second submission.
          error.invalidPollFor = runId;
          showComposerError(error);
          scheduleRunPoll(Math.min(delay * 2, 15_000));
        } else {
          setRun(null);
          showComposerError(error);
        }
      }
    }, delay);
  }

  function monitorRun(run) {
    if (!run || terminalState(run)) { setRun(run); return; }
    if (activeRun?.id === run.id && runMonitor) {
      // An outstanding detail poll owns the timer, not the displayed state.
      if (run.state !== activeRun.state || run.execution_state !== activeRun.execution_state ||
          run.storage_wait !== activeRun.storage_wait || run.cancel_requested !== activeRun.cancel_requested ||
          run.finishing !== activeRun.finishing || run.user_stopped !== activeRun.user_stopped ||
          run.continue_revision !== activeRun.continue_revision || run.agent_run_id !== activeRun.agent_run_id)
        setRun(run);
      return;
    }
    setRun(run);
    scheduleRunPoll(300);
  }

  async function maybeCancelPriorityRun() {
    if (purgeRecovery.isPaused()) return;
    const selected = navigation.get();
    if (!promptQueue.allowsLegacyDispatch(selected.projectId, selected.sessionId)) return;
    const run = activeRun;
    const key = `${selected.projectId}/${selected.sessionId}`;
    const entry = promptQueue.peek(selected.projectId, selected.sessionId);
    if (!run || terminalState(run) || run.project_id !== selected.projectId ||
        run.session_id !== selected.sessionId || queueBlocked.has(key) ||
        entry?.state !== "pending" || !entry.priority ||
        priorityCancelAttempts.has(run.id)) return;
    priorityCancelAttempts.add(run.id);
    runStops.request(run);
  }

  async function ensurePromptReady(projectId, sessionId, priority = false) {
    for (let attempt = 0; attempt < 4; attempt += 1) {
      try {
        await readRecovery(projectId, sessionId);
        // The server admits new input atomically with closing the unfinished
        // response. This read only waits for the cancelled worker to release
        // its runtime; it does not turn a normal Send into a recovery workflow.
        return;
      } catch (error) {
        if (!priority || attempt === 3 ||
            !["recovery_state_conflict", "session_busy"].includes(error?.code))
          throw error;
        // Cancellation can become terminal just before agent_done reaches the
        // ledger. Re-read its revision and sequence; never reuse a stale one.
        await new Promise((resolve) => window.setTimeout(resolve, 150));
      }
    }
  }

  async function dispatchQueued() {
    if (purgeRecovery.isPaused() || localServiceReconnecting ||
        selectedModelHandoff()) return;
    const selected = navigation.get();
    const origin = promptQueue.stamp();
    const ownsDispatch = () => origin === promptQueue.stamp() &&
      promptQueue.allowsLegacyDispatch(selected.projectId, selected.sessionId);
    if (!ownsDispatch()) return;
    const key = `${selected.projectId}/${selected.sessionId}`;
    if (runStops.hasSession(selected.projectId, selected.sessionId)) return;
    const session = sessionDetailStore.get().data;
    if (!selected.sessionId || !session || session.project_id !== selected.projectId ||
        session.id !== selected.sessionId || session.status !== "active" ||
        activeRun || messageActionBusy || composerProfile.isBusy() ||
        queueBlocked.has(key) ||
        promptQueue.peek(selected.projectId, selected.sessionId)?.state !== "pending") return;
    if (!await draftStore.ensureLoaded(key) || draftStore.isRunUncertain(key)) return;
    if (runsStore.get().status !== "ready") return;
    if ((runsStore.get().data?.items ?? []).some((run) =>
      run.project_id === selected.projectId && run.session_id === selected.sessionId && !terminalState(run))) return;
    await promptQueue.exclusive(selected.projectId, selected.sessionId,
      async () => {
        const stillSelected = () => navigation.get().projectId === selected.projectId &&
          navigation.get().sessionId === selected.sessionId;
        const entry = promptQueue.peek(selected.projectId, selected.sessionId);
        if (!ownsDispatch() || messageActionBusy || !entry || entry.state !== "pending") return;
        if (modelLoginBlock(modelsStore.get().data, entry.profile?.model_id)) return;
        try {
          await ensurePromptReady(selected.projectId, selected.sessionId,
            Boolean(entry.priority));
          if (!ownsDispatch() || !stillSelected() || messageActionBusy || composerProfile.isBusy() || selectedModelHandoff() ||
              draftStore.isRunUncertain(key)) return;
          await promptQueue.markSending(selected.projectId, selected.sessionId, entry.id);
          if (!ownsDispatch()) return;
          const run = await startRun(selected.projectId, selected.sessionId,
            entry.text, entry.attachments ?? [], entry.id);
          if (!ownsDispatch()) return;
          if (stillSelected()) monitorRun(run);
          await promptQueue.remove(selected.projectId, selected.sessionId, entry.id);
          if (stillSelected()) hideComposerError();
          await Promise.all([...(stillSelected() ? [refreshSelectedTimeline()] : []),
            loadTasks(), loadRuns(), loadRecovery()]);
        } catch (error) {
          if (!ownsDispatch()) return;
          if (error?.code === "session_busy" || error?.runAdmissionRejected) {
            try {
              await promptQueue.select(selected.projectId, selected.sessionId);
              if (!ownsDispatch()) return;
              const current = promptQueue.find(selected.projectId,
                selected.sessionId, entry.id);
              let deferred = current?.state === "pending";
              if (current?.state === "sending" && !current.run_id &&
                  !current.start_claimed) {
                await promptQueue.retry(selected.projectId,
                  selected.sessionId, entry.id);
                deferred = true;
              }
              // A known validation rejection leaves the message queued and
              // keeps its precise error. Only a busy runtime defers silently.
              if (deferred && error?.code === "session_busy") {
                queueBlocked.unblock(key);
                if (stillSelected()) hideComposerError();
                void loadRuns();
                return;
              }
            } catch { /* A competing claim needs the normal review path. */ }
          }
          if (error?.code !== "recovery_required") queueBlocked.block(key);
          if (error.runAdmissionUncertain) {
            draftStore.setRunUncertain(key, true);
            void loadRuns();
            if (stillSelected()) setRun(activeRun);
          }
          try { await promptQueue.select(selected.projectId, selected.sessionId); }
          catch { /* Preserve the original dispatch error. */ }
          const accepted = Boolean(promptQueue.find(selected.projectId,
            selected.sessionId, entry.id)?.run_id);
          if (stillSelected()) showComposerError(accepted
            ? uncertainRunError() : error, accepted ? "" :
            (error.runAdmissionUncertain
              ? () => t("composer.runAdmissionUncertain") : ""));
          else toast(`${t("composer.backgroundQueueFailed",
            { title: session.title, error: errorMessage(error) },
            `后台会话“${session.title}”的待发送消息未发出：${errorMessage(error)}`)}` +
            (error.runAdmissionUncertain
              ? ` ${t("composer.runAdmissionUncertain")}` : ""), "error");
        }
      });
  }

  async function refreshSelectedQueue() {
    const selected = navigation.get();
    if (selected.view !== "workspace" || !selected.sessionId) return;
    try {
      await promptQueue.select(selected.projectId, selected.sessionId);
      await submissionController.reconcile(`${selected.projectId}/${selected.sessionId}`);
      if (draftStore.isRunUncertain(`${selected.projectId}/${selected.sessionId}`))
        showComposerError(uncertainRunError());
      const current = navigation.get();
      if (current.projectId !== selected.projectId ||
          current.sessionId !== selected.sessionId) return;
      await maybeCancelPriorityRun();
      await dispatchQueued();
    } catch (error) {
      const current = navigation.get();
      if (current.projectId !== selected.projectId ||
          current.sessionId !== selected.sessionId) return;
      const first = draftStore.submissions(
        `${selected.projectId}/${selected.sessionId}`)[0];
      if (first && ["posting", "rejected"].includes(first.state)) {
        const reviewError = first.state === "rejected"
          ? submissionRejectedError() : submissionUncertainError();
        if (composerError.dataset.code !== reviewError.code)
          showComposerError(reviewError, error);
      } else showComposerError(error);
    }
  }

  navigation.subscribe(async ({ view, projectId, sessionId, settingsSection }) => {
    actionFeedback(null);
    goals.select(projectId, view === "workspace" ? sessionId : "");
    shell.toggleAttribute("data-settings-open", view === "settings");
    $("#sidebar").inert = view === "settings" || shell.dataset.sidebar !== "open";
    const focusWasInSchedules = schedulesWorkspace.contains(document.activeElement);
    const enteringSchedules = view === "schedules" && !schedulesActive;
    schedulesActive = view === "schedules";
    schedulesWorkspace.hidden = !schedulesActive;
    schedulePanel.setActive(schedulesActive);
    $("#new-session").setAttribute("aria-pressed", String(view === "workspace" && !sessionId));
    $("#open-schedules").setAttribute("aria-pressed", String(schedulesActive));
    $("#mobile-schedules-title").hidden = !schedulesActive;
    for (const control of [$(".mobile-title"), $("#open-find-mobile"),
      $("#export-session-mobile"), $("#session-action-control-mobile")])
      control.hidden = schedulesActive;
    updateExportButtons();
    if (pendingForkComposerFocus &&
        (view !== "workspace" || `${projectId}/${sessionId}` !== pendingForkComposerFocus))
      pendingForkComposerFocus = "";
    const nextSignature = `${view}/${projectId}/${sessionId}/${settingsSection}`;
    if (nextSignature !== routeSignature) {
      routeSignature = nextSignature;
      routeVersion += 1;
      runPollReads.cancel();
      window.clearTimeout(runMonitor); runMonitor = 0;
    }
    if (schedulesActive) {
      resourcePanels.selectSection("");
      settingsWorkspace.hidden = true;
      for (const region of agentWorkspaceRegions) region.hidden = true;
      settingsView?.setActive(false);
      webSearchSettings.setActive(false);
      serviceSettings.setActive(false);
      memoryManagement.setActive(false);
      settingsActive = false;
      skipLink.href = "#schedules-content";
      writeUiText(skipLink, uiMessage("shell.skipSchedules"));
      closeDrawers();
      if (enteringSchedules) $("#schedules-title").focus({ preventScroll: true });
      return;
    }
    if (view === "settings") {
      const settingsVersion = routeVersion;
      try { await loadSettingsView(); }
      catch (error) {
        if (routeVersion === settingsVersion) {
          toast(errorMessage(error), "error");
          navigation.backToWorkspace();
        }
        return;
      }
      if (routeVersion !== settingsVersion) return;
      const enteringSettings = !settingsActive;
      settingsActive = true;
      settingsWorkspace.hidden = false;
      for (const region of agentWorkspaceRegions) region.hidden = true;
      skipLink.href = "#settings-content";
      writeUiText(skipLink, uiMessage("shell.skipSettings"));
      closeDrawers();
      if (enteringSettings) $("#settings-title").focus({ preventScroll: true });
      settingsView.setActive(true);
      const selectedSection = settingsView.selectSection(settingsSection);
      webSearchSettings.setActive(selectedSection === "web-search");
      serviceSettings.setActive(selectedSection === "service");
      if (selectedSection === "account") void account.refresh();
      memoryManagement.setActive(selectedSection === "memory");
      resourcePanels.selectSection(selectedSection);
      if (!settingsStore.get().data) await loadSettings();
      return;
    }
    const focusWasInSettings = settingsActive &&
      settingsWorkspace.contains(document.activeElement);
    memoryManagement.setActive(false);
    webSearchSettings.setActive(false);
    serviceSettings.setActive(false);
    resourcePanels.selectSection("");
    settingsWorkspace.hidden = true;
    for (const region of agentWorkspaceRegions) region.hidden = false;
    if (settingsActive) settingsView?.setActive(false);
    if (focusWasInSettings || focusWasInSchedules) prompt.focus();
    timelineView.restorePreviewScroll();
    skipLink.href = "#timeline";
    writeUiText(skipLink, uiMessage("shell.skip"));
    settingsActive = false;
    composer.toggleAttribute("data-new-task", !sessionId);
    const key = projectId && sessionId ? `${projectId}/${sessionId}` : "";
    const nextDraftKey = projectDraftSelection.key({ projectId, sessionId });
    const currentProjectId = projectId || "default";
    // New tasks share an empty draft key, but a transient composer error still
    // belongs to the project where it occurred.
    if (!key && !selectedKey && lastWorkspaceProjectId &&
        lastWorkspaceProjectId !== currentProjectId)
      hideComposerError();
    lastWorkspaceProjectId = currentProjectId;
    const version = routeVersion;
    const stillSelected = () => {
      const route = navigation.get();
      return routeVersion === version && route.view === "workspace" &&
        route.projectId === projectId && route.sessionId === sessionId &&
        selectedKey === key;
    };
    if (!key) {
      const project = projectId || "default";
      writeUiText(sessionTitle, uiMessage("shell.newTask"));
      writeUiText(sessionSubtitle, uiMessage("shell.newTaskSubtitle", { project }));
      writeUiText(mobileTitle, uiMessage("shell.newTask"));
      writeUiText(mobileMeta, "");
    }
    // Returning from Settings may keep the same selected session, so refresh
    // the context before the same-session fast path below.
    if (key === selectedKey && nextDraftKey === selectedDraftKey) {
      if (key) {
        const finishLoad = queueBlocked.beginLoad(key);
        try {
          // load() settles its first attempt. Wait for the selected resource
          // to finish recovery before releasing the queue's context gate.
          void loadSession(projectId, sessionId);
          const detail = await waitForSelectedDetail({ navigation,
            store: sessionDetailStore, isSelected: stillSelected });
          if (!stillSelected()) return;
          if (detail.status !== "ready" || detail.data?.project_id !== projectId ||
              detail.data.id !== sessionId) {
            if (detail.status === "ready")
              sessionDetailStore.setError(new Error(uiErrorText("error.detail.sessionDetailDoesNotMatchTheSelectedTask", {}, "Session detail does not match the selected task")));
            return;
          }
          // Returning from Settings may refresh the sidebar, but that catalog
          // must not hold the queue gate for this already selected session.
          void loadSessions();
          if (!stillSelected()) return;
          await promptQueue.select(projectId, sessionId);
          if (!stillSelected()) return;
          await submissionController.reconcile(key);
        } catch (error) {
          if (stillSelected()) showComposerError(error);
          return;
        }
        finally { finishLoad(); }
        if (!stillSelected()) return;
        void maybeCancelPriorityRun();
        void dispatchQueued();
      }
      return;
    }
    // The new-session controller already copied the editor into the target
    // draft. Capturing it again would resurrect a sent prompt in the source.
    if (migratedDraftTarget !== key &&
        !(skipLegacyDraftCapture && selectedDraftKey === ""))
      if (!messageEditingKey) draftStore.capture(selectedDraftKey, composerText(), composerAttachments);
    migratedDraftTarget = "";
    skipLegacyDraftCapture = false;
    selectedKey = key;
    selectedDraftKey = nextDraftKey;
    hideComposerError();
    draftStore.select(nextDraftKey);
    window.clearTimeout(runMonitor);
    runMonitor = 0;
    activeRun = null;
    stoppedRecoveryOwner = null;
    setRun(null);
    if (!key) {
      selectRecovery("", "");
      clearTimeline();
      clearTodo();
      clearAsks();
      clearApprovals();
      sessionDetailStore.reset();
      void newTaskController?.reconcile();
      return;
    }
    selectRecovery(projectId, sessionId);
    sessionDetailStore.reset();
    selectTimeline(projectId, sessionId);
    void selectTodo(projectId, sessionId);
    void selectAsks(projectId, sessionId);
    void selectApprovals(projectId, sessionId);
    const finishLoad = queueBlocked.beginLoad(key, "runtime");
    try {
      const detailReady = waitForSelectedDetail({ navigation,
        store: sessionDetailStore, isSelected: stillSelected });
      void loadSession(projectId, sessionId);
      const [detail] = await Promise.all([detailReady, loadRuns(), loadRecovery(),
        promptQueue.select(projectId, sessionId)]);
      if (!stillSelected()) return;
      if (detail?.status !== "ready") return;
      if (detail.data?.project_id !== projectId || detail.data?.id !== sessionId) {
        sessionDetailStore.setError(new Error(uiErrorText("error.detail.sessionDetailDoesNotMatchTheSelectedTask", {}, "Session detail does not match the selected task")));
        return;
      }
      await submissionController.reconcile(key);
    } catch (error) {
      if (stillSelected()) showComposerError(error);
      return;
    }
    finally {
      finishLoad();
      if (creatingSessionKey === key) {
        creatingSessionKey = "";
        if (stillSelected()) setRun(activeRun);
      }
    }
    if (!stillSelected()) return;
    findActiveRun();
    void maybeCancelPriorityRun();
    void dispatchQueued();
  }, { refresh: true });

  function hideComposerError() {
    submissionTimeline?.detachError();
    composerErrorState = null;
    const failure = bootstrapFailure();
    if (failure) {
      composerError.hidden = false;
      writeUiText(composerError, failure);
      composerError.dataset.code = "bootstrap_failed";
      delete composerError.dataset.queueItemId;
      return;
    }
    composerError.hidden = true;
    writeUiText(composerError, "");
    delete composerError.dataset.code;
    delete composerError.dataset.queueItemId;
  }
  function recoveryRequiredError() {
    const error = new Error(t("composer.recoveryRequired", {},
      "上次回复仍在收尾，草稿已保留。请稍后重试发送。"));
    error.code = "recovery_required";
    return error;
  }
  function uncertainRunError() {
    const selected = navigation.get();
    const accepted = Boolean(promptQueue.peek(selected.projectId,
      selected.sessionId)?.run_id);
    const error = new Error(t(accepted ? "composer.runAcceptedReview" :
      "composer.runAdmissionUncertain"));
    error.code = "run_admission_uncertain";
    return error;
  }
  function submissionUncertainError() {
    const error = new Error(t("composer.submissionUncertain"));
    error.code = "submission_unconfirmed";
    return error;
  }
  function submissionRejectedError() {
    const error = new Error(t("composer.submissionRejected"));
    error.code = "submission_rejected";
    return error;
  }
  function syncRecoveryNotice(state) {
    const selected = navigation.get();
    const recovery = state.data;
    if (stoppedRecoveryOwner && state.status === "ready" &&
        recoveryMatchesWorkspace(recovery, selected) && !recovery.unavailable &&
        recovery.inspection_id > stoppedRecoveryOwner.inspection && !recovery.resume_required && !recovery.continue_pending)
      stoppedRecoveryOwner = null;
    const required = !activeRun && recovery?.resume_required === true &&
      !recovery.unavailable && recovery.project_id === selected.projectId &&
      recovery.session_id === selected.sessionId;
    if (!required && state.status === "ready" &&
               composerError.dataset.code === "recovery_required") {
      hideComposerError();
    }
    syncRecoveryAction();
  }
  recoveryStore.subscribe(syncRecoveryNotice);
  function bindComposerReview(review, ownsContext, runReview,
    presentFailure = (failure) => [failure, ""]) {
    let reviewing = false;
    review.addEventListener("click", async () => {
      if (reviewing || !ownsContext()) return;
      reviewing = true;
      review.setAttribute("aria-disabled", "true");
      try {
        if (await runReview() && ownsContext()) {
          const hadFocus = document.activeElement === review;
          hideComposerError();
          if (hadFocus) prompt.focus();
        }
      } catch (failure) {
        if (ownsContext()) {
          const hadFocus = document.activeElement === review;
          const [error, note] = presentFailure(failure);
          showComposerError(error, note);
          if (hadFocus)
            (composerError.querySelector(".composer-error-action") ?? prompt)
              .focus();
        }
      } finally {
        reviewing = false;
        review.removeAttribute("aria-disabled");
      }
    });
  }
  function localComposerError(key, fallback = "", code = "") {
    const error = new Error(t(key, {}, fallback));
    error.code = code;
    error.localizedMessageKey = key;
    error.localizedMessageFallback = fallback;
    return error;
  }
  function newTaskReviewError() {
    const key = newTaskController.canChangeProfile()
      ? "composer.newTaskRejected" : "composer.newTaskReview";
    return localComposerError(key, "", "new_task_unconfirmed");
  }
  function showComposerError(error, note = "") {
    submissionTimeline?.detachError();
    if (bootstrapFailure()) { hideComposerError(); return; }
    if (localServiceReconnecting && error?.code === "network_error" &&
        !error.runAdmissionUncertain) return;
    composerErrorState = { error, note };
    writeUiText(composerError, error?.localizedMessageKey
      ? uiMessage(error.localizedMessageKey, {}, error.localizedMessageFallback || error.message)
      : errorMessage(error));
    const detail = typeof note === "function" ? note()
      : typeof note === "object" && note ? errorMessage(note) : note;
    if (detail) composerError.append(" ", detail);
    composerError.dataset.code = error?.code || "";
    if (error?.queueItemId) composerError.dataset.queueItemId = error.queueItemId;
    else delete composerError.dataset.queueItemId;
    if (error?.runAdmissionUncertain || error?.code === "run_admission_uncertain") {
      const acknowledge = element("button", {
        className: "composer-error-action",
        text: uiMessage("composer.reviewedRun"),
        attrs: { type: "button" },
      });
      acknowledge.addEventListener("click", () => {
        if (!selectedKey || !draftStore.isRunUncertain(selectedKey)) return;
        draftStore.setRunUncertain(selectedKey, false);
        hideComposerError();
        setRun(activeRun);
        promptQueue.render();
        void dispatchQueued();
        prompt.focus();
      });
      composerError.append(acknowledge);
    }
    if (["submission_unconfirmed", "submission_rejected"].includes(error?.code)) {
      const multiple = draftStore.submissions(selectedKey).length > 1;
      const review = element("button", {
        className: "composer-error-action",
        text: uiMessage(error.code === "submission_rejected"
          ? (multiple ? "composer.retryRejectedSubmission" :
            "composer.restoreRejectedSubmission")
          : (multiple ? "composer.retryReviewedSubmission" :
            "composer.reviewSubmission")),
        attrs: { type: "button" },
      });
      const key = selectedKey;
      bindComposerReview(review, () => selectedOwnsDraft(key),
        () => submissionController.review(key), (failure) => {
          const first = draftStore.submissions(key)[0];
          if (!first || !["posting", "rejected"].includes(first.state))
            return [failure, ""];
          return [first.state === "rejected"
            ? submissionRejectedError() : submissionUncertainError(),
          failure];
        });
      composerError.append(review);
    }
    if (error?.code === "agent_unavailable" || note?.code === "agent_unavailable") {
      const settings = element("button", {
        className: "composer-error-action", text: uiMessage("composer.openAgentSettings"),
        attrs: { type: "button" },
      });
      settings.addEventListener("click", () => navigation.openSettings("agents"));
      composerError.append(settings);
    }
    if (error?.code === "new_task_unconfirmed") {
      const review = element("button", {
        className: "composer-error-action",
        text: uiMessage(newTaskController.canChangeProfile()
          ? "composer.retryNewTaskProfile" : "composer.retryNewTask"),
        attrs: { type: "button" },
      });
      const routeVersionAtReview = routeVersion;
      bindComposerReview(review,
        () => routeVersion === routeVersionAtReview &&
          !navigation.get().sessionId,
        () => newTaskController.review(composerProfile.selection()));
      composerError.append(review);
    }
    const selected = navigation.get();
    if (error?.code === "recovery_required" && needsRecoveryCard(recoveryStore.get(),
        selected.projectId, selected.sessionId, sessionContinuing(selected.projectId, selected.sessionId))) {
      const openRecovery = element("button", {
        className: "composer-error-action",
        text: uiMessage("composer.openRecovery", {}, "查看恢复状态"),
        attrs: { type: "button" },
      });
      openRecovery.addEventListener("click", () => {
        conversationSearch.close();
        closeDrawers();
        conversationDocks.revealRecovery();
      });
      composerError.append(openRecovery);
    }
    composerError.hidden = false;
  }

  function showSendError(error, note, id) {
    showComposerError(error, note);
    if (id) {
      if (composerErrorState) composerErrorState.submissionId = id;
      submissionTimeline?.fail(id, error); submissionTimeline?.attachError(composerError, id);
    }
  }

  async function ensureSession(text, profile, { stageDraft = true } = {}) {
    const origin = navigation.get();
    const originVersion = routeVersion;
    if (origin.sessionId) return origin;
    const title = taskTitle(text, t("file.taskTitle"));
    const owner = await newTaskController.createForAttachment({
      projectId: origin.projectId || "default", title,
      profile });
    if (stageDraft && routeVersion === originVersion && composerText())
      draftStore.edit(`${owner.projectId}/${owner.sessionId}`,
        composerText(), composerAttachments, true);
    return owner;
  }

  function selectedOwnsDraft(key) {
    const route = navigation.get();
    return route.view === "workspace" && selectedKey === key &&
      (key ? `${route.projectId}/${route.sessionId}` === key : !route.sessionId);
  }

  function clearSubmittedComposer(key, submission) {
    if (key) void promptHistory.record(key.split("/")[0], submission);
    releaseSubmittedInput(key, submission);
  }

  function releaseSubmittedInput(key, submission) {
    draftStore.clearIfMatches(key, submission.text,
      submission.attachments);
    if (!selectedOwnsDraft(key) || composerText() !== submission.text ||
        JSON.stringify(composerAttachments) !==
          JSON.stringify(submission.attachments)) return;
    composerContext.clear();
    composerAttachments = [];
    composerImages.clear();
    resizePrompt();
    tokenMeter.refresh();
    prompt.focus();
  }

  async function submitExistingSession(origin, rawInput, attachments, interrupt,
    profile, submissionId, rapid) {
    const key = `${origin.projectId}/${origin.sessionId}`;
    hideComposerError();
    try {
      await submissionController.submit(key, rawInput, attachments, interrupt,
        profile, submissionId, rapid);
    } catch (error) {
      if (error.notQueued || !selectedOwnsDraft(key)) submissionTimeline.fail(submissionId, error);
      else {
        if (rapid && !error.deliveryUnknown && !composerText() && !composerAttachments.length &&
            !composerImages.isUploading() && !composerFileImports.isBusy()) {
          restoreComposerText(rawInput);
          prompt.dispatchEvent(new Event("input", { bubbles: true }));
        }
        showSendError(error, "", submissionId);
      }
    }
  }

  async function submitPrompt({ text, attachments = [], interrupt = false,
    fromComposer = true }) {
    if (composerRecovery()?.busy || selectedModelHandoff()) return;
    if (composerAgent?.isBusy()) { showComposerError(localComposerError("composer.profileBusy", "请等待会话配置更新完成")); return; }
    if (messageActionBusy) {
      showComposerError(localComposerError("messageAction.busy",
        uiText("messageAction.busy", {}, "请等待当前消息操作完成")));
      return;
    }
    fileMentions.hide();
    sessionMentions.hide(); addMenu.close();
    // Commands act on the UI and keep an unsent image draft. They must stay
    // usable while an attachment is still being stored.
    if (fromComposer && slashCommands.consumeExact(text)) return;
    if (needsModelSetup(modelsStore.get())) { composerControls.openModel(); return; }
    const loginBlock = composerProfile.loginBlock();
    if (loginBlock) { setRun(activeRun); return; }
    if (fromComposer && (text.startsWith("/") || text.startsWith("$"))) {
      try { if (await slashCommands.expandIntoComposer(text)) return; }
      catch (error) { showComposerError(error); return; }
    }
    if ((!text && !attachments.length && !(fromComposer && composerContext.hasContexts())) || composerImages.isUploading() || composerFileImports.isBusy()) return;
    const rawInput = fromComposer ? composerText() : text;
    const origin = navigation.get();
    const originVersion = routeVersion;
    // An explicit new composer turn replaces the interrupted turn. Existing
    // queued follow-ups retain their relative order behind this new input.
    interrupt ||= Boolean(fromComposer && origin.sessionId && composerRecovery());
    // Freeze the choice at Send. A preference write can finish after queue
    // admission; dispatch waits for it without dropping this input action.
    const profile = composerProfile.selection();
    const unsupportedAttachments = fromComposer && attachments.length &&
      !composerImages.supportsCurrentModel();
    const rapid = Boolean(fromComposer && origin.sessionId && !interrupt && !attachments.length &&
      !draftStore.submissions(selectedKey).length);
    if (origin.sessionId && submissionController.needsReview(selectedKey)) {
      showComposerError(submissionUncertainError());
      return;
    }
    const submissionId = submissionTimeline.begin({ id: promptQueue.newId(), projectId: origin.projectId || "default",
      sessionId: origin.sessionId || "", text: rawInput, attachments: [...attachments], profile, interrupt, rapid });
    if (!submissionId) return;
    actionFeedback(null);
    hideComposerError();
    const showFailure = error => {
      const current = navigation.get();
      if (current.projectId === origin.projectId && current.sessionId === origin.sessionId)
        showSendError(error, "", submissionId);
      else submissionTimeline.fail(submissionId, error);
    };
    try {
      if (!origin.sessionId && !draftStore.isLoaded(selectedDraftKey) &&
          !await draftStore.ensureLoaded(selectedDraftKey)) throw localComposerError("composer.newTaskSaveFailed");
      if (draftStore.isRunUncertain(selectedDraftKey)) { showFailure(uncertainRunError()); return; }
      if (routeVersion !== originVersion) { submissionTimeline.forget(submissionId); return; }
      if (unsupportedAttachments) { showFailure(unsupportedModelError()); return; }
      if (!origin.sessionId && !attachments.length) {
        hideComposerError();
        await newTaskController.submit({ projectId: origin.projectId || "default",
          text: rawInput, profile, fromComposer, submissionId });
        return;
      }
      const owner = origin.sessionId ? origin :
        await ensureSession(rawInput, profile, { stageDraft: fromComposer });
      if (!origin.sessionId) submissionTimeline.bindProject(owner.projectId, owner.sessionId);
      await submitExistingSession(owner, rawInput, attachments, interrupt, profile, submissionId, rapid);
    } catch (error) { showFailure(error); }
  }

  composer.addEventListener("submit", (event) => {
    event.preventDefault();
    if (send.dataset.action !== "send") return;
    void submitPrompt({ text: prompt.value.trim(),
      attachments: [...composerAttachments] });
  });

  function onRunStopAccepted(run, owner) {
    const runId = owner.id;
    const stillSelected = () => {
      const route = navigation.get();
      return route.projectId === owner.project_id && route.sessionId === owner.session_id &&
        (!activeRun || activeRun.id === runId);
    };
    if (stillSelected()) {
      if (activeRun?.id === runId) setRun(run);
      if (owner.returnFocus && document.activeElement === send && !prompt.disabled)
        prompt.focus({ preventScroll: true });
    }
    // The stop is already acknowledged. Failed background refreshes must not
    // convert it back into a failed stop or replay the cancellation.
    void Promise.allSettled([loadTasks(), loadRuns(),
      ...(stillSelected() ? [goals.refresh(), refreshSelectedTimeline(),
        ...(terminalState(run) ? [loadRecovery()] : [])] : [])])
      .then(() => { if (stillSelected() && terminalState(run)) void dispatchQueued(); });
  }
  function stopComposer() {
    if (composerStopDisabled()) return;
    void slashCommands.cancel().catch(error => toast(errorMessage(error), "error"));
    const { run, submission: preparing } = composerStopTarget(activeRun, activeRun ? null : submissionTimeline?.pending());
    if (run) {
      queueBlocked.block(`${run.project_id}/${run.session_id}`);
      runStops.request(run, document.activeElement === send);
    } else if (preparing) {
      if (preparing.cancelEdit && !preparing.durable) preparing.cancelEdit();
      else void submissionCoordinator.stop(preparing);
    }
  }

  function offerModelSwitch(run, profile, model) {
    if (modelSwitchDialog.open || modelHandoff || activeRun?.id !== run.id ||
        !recoveryMatchesWorkspace(run, navigation.get())) return;
    modelSwitchOffer = { run, profile, origin: promptQueue.stamp(), version: routeVersion };
    writeUiText($("#model-switch-title"), uiMessage("profile.switchTitle",
      { model: model?.name || profile.model_id }));
    modelSwitchDialog.returnValue = "";
    modelSwitchDialog.showModal();
  }

  modelSwitchDialog.addEventListener("close", () => {
    const offer = modelSwitchOffer;
    modelSwitchOffer = null;
    if (modelSwitchDialog.returnValue === "now" && offer &&
        offer.version === routeVersion && offer.origin === promptQueue.stamp())
      void switchRunningModel(offer);
  });

  async function switchRunningModel({ run, profile, origin, version }) {
    if (activeRun?.id !== run.id || selectedModelHandoff()) return;
    const current = () => version === routeVersion && origin === promptQueue.stamp();
    const request = createRequestRecovery();
    modelHandoff = { current };
    setRun(activeRun);
    try {
      await request.request(signal => api.put(`/runs/${encodeURIComponent(run.id)}/model`,
        profile, { signal }), { retry: false });
      if (!current()) return;
      const key = `${run.project_id}/${run.session_id}`;
      const deferred = draftStore.composerProfile(key);
      if (deferred?.model_id === profile.model_id && deferred.reasoning_effort === profile.reasoning_effort) {
        draftStore.setComposerProfile(key, null);
        void draftStore.flush(key);
      }
      void loadSession(run.project_id, run.session_id);
      toast(t("profile.switchScheduled"));
    } catch (error) {
      if (current() && error?.name !== "AbortError") showComposerError(error);
    } finally {
      request.dispose();
      modelHandoff = null;
      setRun(activeRun);
    }
  }

  function continuationProfile() {
    const { projectId, sessionId } = navigation.get();
    const session = sessionDetailStore.get().data;
    if (!session ||
        session.project_id !== projectId || session.id !== sessionId) return;
    // A selection postponed during a run belongs to the next user message.
    // Model choices made while paused already update the session profile.
    const key = `${projectId}/${sessionId}`;
    return !session.execution?.target && draftStore.composerProfile(key) ? {
      model_id: session.model_id, reasoning_effort: session.reasoning_effort,
      permission_profile: session.permission_profile,
    } : composerProfile.selection();
  }

  function showResumeError(error) {
    showComposerError(error);
    if (composerErrorState?.error === error) composerErrorState.resumeFailure = true;
  }

  async function resumeWithSelectedModel() {
    if (modelHandoff || navigation.get().view !== "workspace") return;
    const action = composerRecovery();
    if (!action?.ready) return;
    if (composerErrorState?.resumeFailure) hideComposerError();
    if (action.goal || action.queue) {
      const { projectId, sessionId } = navigation.get();
      const owner = { project_id: projectId, session_id: sessionId };
      const origin = promptQueue.stamp();
      continuationRequest = owner;
      syncRecoveryAction();
      try {
        if (action.goal) await goals.resume(projectId, sessionId);
        else await promptQueue.resume(projectId, sessionId);
        if (origin === promptQueue.stamp()) queueBlocked.unblock(projectId + "/" + sessionId);
      } catch (error) {
        if (origin === promptQueue.stamp() && recoveryMatchesWorkspace(owner, navigation.get()) &&
            error?.name !== "AbortError") showResumeError(error);
      } finally {
        if (continuationRequest === owner) continuationRequest = null;
        syncRecoveryAction();
        void loadRuns();
      }
      return;
    }
    if (activeRun && action.schedule) {
      const owner = activeRun;
      const origin = promptQueue.stamp();
      const ownsView = () => origin === promptQueue.stamp() && recoveryMatchesWorkspace(owner, navigation.get()) &&
        (activeRun?.id === owner.id || !activeRun && stoppedRecoveryOwner?.id === owner.id);
      continuationRequest = owner;
      syncRecoveryAction();
      try {
        const result = (await api.post(`/runs/${encodeURIComponent(owner.id)}/continue`)).data;
        if (ownsView() && result?.id === owner.id && result.continue_pending === true) {
          const updated = observeRun(result);
          if (activeRun) setRun(updated);
          else stoppedRecoveryOwner = { ...stoppedRecoveryOwner, continue_pending: updated.continue_pending,
            continue_revision: updated.continue_revision };
        }
      } catch (error) {
        if (ownsView()) showResumeError(error);
      } finally {
        if (continuationRequest === owner) continuationRequest = null;
        syncRecoveryAction();
        void loadRuns();
      }
      return;
    }
    if (action.inspect) {
      const released = stoppedRecoveryOwner;
      const owner = released ?? recoveryStore.get().data;
      const origin = promptQueue.stamp();
      const stillStopped = () => origin === promptQueue.stamp() && stoppedRecoveryOwner === released && !activeRun &&
        recoveryMatchesWorkspace(owner, navigation.get());
      stoppedRecoveryRequest = owner;
      syncRecoveryAction();
      try {
        const data = await readRecovery(owner.project_id, owner.session_id);
        if (!stillStopped()) return;
        recoveryStore.setData(data);
      } catch (error) {
        if (stillStopped() && error?.name !== "AbortError") showResumeError(error);
        return;
      } finally {
        if (stoppedRecoveryRequest === owner) stoppedRecoveryRequest = null;
        syncRecoveryAction();
      }
      const checked = composerRecovery();
      if (!stillStopped() || !checked?.ready || checked.inspect) return;
      if (checked.goal || checked.queue) return resumeWithSelectedModel();
    }
    const expected = continuationProfile();
    if (!expected) return;
    const session = sessionDetailStore.get().data;
    const loginBlock = modelLoginBlock(modelsStore.get().data, expected.model_id);
    if (loginBlock) {
      showResumeError(localComposerError("", modelErrorMessage(loginBlock), "model_" + loginBlock));
      return;
    }
    await recoveryDock.resume(session.execution?.target ? undefined : expected);
  }

  send.addEventListener("click", event => {
    const action = send.dataset.action;
    if (action === "send") return;
    event.preventDefault();
    if (action === "stop") stopComposer();
    if (action === "resume" && !send.disabled && composerRecovery()?.ready)
      void resumeWithSelectedModel();
  });

  function resizePrompt() {
    prompt.style.height = "auto";
    prompt.style.height = `${Math.min(prompt.scrollHeight, 336)}px`;
    syncSendDisabled();
  }
  window.addEventListener("resize", resizePrompt);
  prompt.addEventListener("input", () => {
    resizePrompt();
    draftStore.edit(selectedDraftKey, composerText(), composerAttachments);
    tokenMeter.refresh();
  });
  prompt.addEventListener("keydown", (event) => {
    if (slashCommands.onKeyDown(event)) return;
    if (fileMentions.onKeyDown(event)) return;
    if (sessionMentions.onKeyDown(event)) return;
    if (promptHistory.onKeyDown(event)) return;
    if (event.key === "Enter" && !event.shiftKey &&
        !isImeKey(event, promptComposition.isComposing(prompt))) {
      event.preventDefault();
      const modified = event.ctrlKey || event.metaKey;
      const guide = settingsStore.get().data?.composer?.submit_mode === "guide";
      if (send.dataset.action !== "send" || send.disabled || event.repeat) return;
      const interrupt = Boolean(activeRun && (guide ? !modified : modified));
      void submitPrompt({ text: prompt.value.trim(),
        attachments: [...composerAttachments], interrupt });
    }
  });

  for (const starter of document.querySelectorAll("[data-prompt-key]")) {
    starter.addEventListener("click", () => {
      if (submittingCurrent() || composerImages.isUploading()) return;
      void submitPrompt({ text: t(starter.dataset.promptKey, {}, starter.dataset.prompt),
        fromComposer: false });
    });
  }
  document.querySelector("[data-starter-schedules]")?.addEventListener("click", () =>
    navigation.openSchedules());

  const actionDialog = $("#session-action-dialog");
  const actionForm = $("#session-action-form");
  const actionFields = $("#session-action-fields");
  const actionTitleField = $("#session-title-field");
  const actionSequenceField = $("#session-sequence-field");
  const actionTitle = $("#session-action-title");
  const actionDescription = $("#session-action-description");
  const actionError = $("#session-action-error");
  const actionConfirm = $("#confirm-session-action");
  let pendingSessionAction = null;
  let restoreSessionActionFocus = null;

  actionDialog.addEventListener("close", () => {
    if (actionDialog.open) return;
    pendingForkController?.abort();
    const restore = restoreSessionActionFocus;
    restoreSessionActionFocus = null;
    restore?.();
  });

  function validateSessionTitle(field, error) {
    const bytes = sessionTitleUtf8Bytes(field.value.trim());
    if (bytes <= SESSION_TITLE_UTF8_LIMIT) return true;
    writeUiText(error, uiMessage("sessionAction.titleTooLong",
      { bytes, max: SESSION_TITLE_UTF8_LIMIT },
      `标题占 ${bytes} 字节，最多 ${SESSION_TITLE_UTF8_LIMIT} 字节`));
    error.hidden = false;
    field.focus();
    return false;
  }

  function syncSessionActionCopy() {
    if (!pendingSessionAction) return;
    const [title, description, confirm] = sessionActionDialogCopy(
      pendingSessionAction.action, pendingSessionAction.session);
    writeUiText(actionTitle, title);
    writeUiText(actionDescription, pendingSessionAction.forkOnly ? t("side.forkTip") : description);
    writeUiText(actionConfirm, confirm);
  }
  subscribeLocale(() => { if (actionDialog.open) syncSessionActionCopy(); });

  async function refreshSelectedSession(session) {
    const selected = navigation.get();
    if (selected.projectId === session.project_id && selected.sessionId === session.id) {
      await loadSession(session.project_id, session.id);
    }
  }

  function stopSidebarRun(session, run) {
    const current = runsStore.get().data?.items?.find(item => item.id === run?.id &&
      item.project_id === session.project_id && item.session_id === session.id && item.terminal === false);
    if (!canManageSessions() || !current || current.finishing || current.cancel_requested)
      throw new Error(t("side.stale"));
    queueBlocked.block(`${session.project_id}/${session.id}`);
    if (!runStops.has(current.id)) runStops.request(current);
  }

  async function waitForStop(session, pending) {
    const { run, owner } = pending;
    stopSidebarRun(session, run);
    const check = () => {
      if (owner !== sidebarOwner() || !canManageSessions() || !actionDialog.open || pending !== pendingSessionAction)
        throw new Error(t("side.stale"));
    };
    for (let i = 0; i < 40; i++) {
      await new Promise(resolve => setTimeout(resolve, 500));
      check();
      const current = await readRun(run.id);
      check();
      if (current.id !== run.id || current.session_id !== session.id || current.project_id !== session.project_id)
        throw new Error(t("side.stale"));
      if (!current.terminal) continue;
      const latest = await readSession(session.project_id, session.id);
      check();
      // Session activity is saved after the run ends, so comparing its
      // timestamp with ended_at would reject a normal cancellation.
      await loadRuns({ retry: true });
      check();
      const snapshot = runsStore.get();
      if (latest.status !== "active" || snapshot.status !== "ready" || !snapshot.data?.items ||
          snapshot.data.items.some(item => item.project_id === session.project_id &&
            item.session_id === session.id && item.id !== run.id &&
            (!item.terminal || item.created_at >= current.created_at)))
        throw new Error(t("side.stale"));
      return latest;
    }
    throw new Error(t("side.stopPending"));
  }

  async function applySessionAction(action, session, title = "", pending = null) {
    if (!canManageSessions() || (pending && pending.owner !== sidebarOwner())) throw new Error(t("side.stale"));
    if (action === "stopTrash") {
      session = await waitForStop(session, pending);
      action = "trash";
    }
    let updated;
    if (action === "rename") updated = await patchSession(session, { title });
    else if (action === "pin") updated = await patchSession(session, { pinned: !session.pinned });
    else if (action === "unarchive") updated = await patchSession(session, { archived: false });
    else if (action === "trash") {
      updated = await trashSession(session);
      management.notifyUndo([updated]);
      const selected = navigation.workspace();
      if (selected.projectId === session.project_id && selected.sessionId === session.id)
        navigation.newTask(session.project_id, { replace: true });
    }
    else if (action === "purge") {
      updated = await purgeSession(session);
      draftStore.forgetSession(`${session.project_id}/${session.id}`);
      const selected = navigation.workspace();
      if (selected.projectId === session.project_id && selected.sessionId === session.id)
        navigation.newTask(session.project_id, { replace: true });
      toast(updated.restart_required ? t("sessionAction.purgedRestart") : sessionActionToast(action, updated));
      return updated;
    }
    else if (action === "restore") updated = await restoreSession(session);
    else if (action === "fork") {
      updated = await forkWithNavigation(session, { title, through_sequence: actionForm.elements.through_sequence.value });
      navigation.select(updated.project_id, updated.id);
    } else if (action === "truncate") updated = await truncateSession(session, pending.boundary);
    else if (action === "clear") updated = await clearSession(session);
    else throw new TypeError(uiErrorText("error.detail.unknownSessionAction", {}, "unknown session action"));
    await refreshSelectedSession(updated);
    if (["unarchive", "restore"].includes(action) && updated.status === "active")
      await refreshSelectedQueue();
    if (["truncate", "clear"].includes(action)) {
      const selected = navigation.get();
      if (selected.projectId === updated.project_id && selected.sessionId === updated.id)
        await Promise.all([reloadSelectedTimeline(),
          selectTodo(updated.project_id, updated.id)]);
    }
    if (action !== "trash") toast(sessionActionToast(action, updated));
    return updated;
  }

  let handoffRead;
  async function handleSessionAction(action, session, detail) {
    if (action === "stop") return stopSidebarRun(session, detail);
    if (action === "renameInline") return applySessionAction("rename", session, detail);
    // The server pins the pre-run fork boundary. Keep the active conversation
    // selected while the user reviews that boundary in the existing dialog.
    if (action === "historyFork") action = "fork";
    if (action === "handoff") {
      handoffRead?.abort();
      const reader = handoffRead = new AbortController();
      const device = targetState().selected;
      const cancel = subscribeTarget(state => { if (state.selected !== device) reader.abort(); });
      try {
        const content = await prepareHandoff(session, { read: readConversation, api, signal: reader.signal });
        if (!content || reader.signal.aborted) return;
        const project = projectsStore.get().data?.items?.find(row => row.id === session.project_id) ||
          { id: session.project_id, name: session.project_id === "default" ? t("nav.defaultProject") : session.project_id };
        openMemoryPanel(project, { draft: { id: "handoff-" + Date.now(), content } });
      } finally { cancel(); if (reader === handoffRead) handoffRead = null; }
      return;
    }
    if (action === "send_device") { deviceTransfers.openSession(session); return; }
    if (action === "tasks") { taskDialog.open(); return; }
    if (action === "import_json") { backupImport.open(); return; }
    if (action === "export_json") { backupExport.open(session); return; }
    if (action === "export") {
      toast(t("sessionAction.preparingMarkdown", {}, "正在整理 Markdown 会话记录…"));
      const file = {
        blob: new Blob([formatSessionMarkdown(session, await loadSessionMarkdownImages(
          session, await loadSessionTranscript(session)))],
          { type: "text/markdown;charset=utf-8" }),
        filename: sessionMarkdownFilename(session),
      };
      saveBackupFile(file);
      toast(t("sessionAction.markdownDownloading", {}, "Markdown 已开始下载"));
      return;
    }
    if (!["rename", "trash", "stopTrash", "purge", "fork", "truncate", "clear"].includes(action)) return applySessionAction(action, session);
    const owner = sidebarOwner();
    let history = null;
    if (action === "fork" || action === "truncate")
      history = await sessionHistoryRead.read(session, { fork: action === "fork" });
    if (owner !== sidebarOwner()) return;
    if (action === "truncate" && (session.revision !== history.revision || !Number.isSafeInteger(detail) || detail <= 0 || detail >= history.last_sequence))
      throw new Error(t("side.stale"));
    pendingSessionAction = { action, owner, forkOnly: history?.fork_only, boundary: detail, run: action === "stopTrash" ? detail : null, session: history ? { ...session, etag: history.etag, revision: history.revision } : session };
    const hasTitle = action === "rename" || action === "fork";
    const hasSequence = action === "fork";
    syncSessionActionCopy();
    actionFields.hidden = !hasTitle && !hasSequence;
    actionTitleField.hidden = !hasTitle;
    actionSequenceField.hidden = !hasSequence;
    actionForm.elements.title.required = hasTitle;
    actionForm.elements.title.value = action === "rename" ? session.title || "" :
      action === "fork" ? sessionForkTitle(session) : "";
    actionForm.elements.through_sequence.required = hasSequence;
    actionForm.elements.through_sequence.value = hasSequence ? String(history.last_sequence) : "";
    actionForm.elements.through_sequence.max = hasSequence ? String(history.last_sequence) : "";
    actionConfirm.className = ["trash", "stopTrash", "purge", "truncate", "clear"].includes(action) ? "danger-button" : "primary-button";
    actionError.hidden = true;
    if (!actionDialog.open) {
      restoreSessionActionFocus = rememberSessionActionFocus({
        container: $("#session-list"), fallback: $("#session-status-filter"), navigation,
      });
      actionDialog.showModal();
    }
    if (action === "rename" || action === "fork")
      window.setTimeout(() => actionForm.elements.title.select(), 0);
  }

  $("#close-session-action").addEventListener("click", () => actionDialog.close());
  $("#cancel-session-action").addEventListener("click", () => actionDialog.close());
  actionForm.elements.title.addEventListener("input", () => { actionError.hidden = true; });
  actionForm.addEventListener("submit", async (event) => {
    event.preventDefault();
    if (!pendingSessionAction || actionConfirm.disabled || !actionForm.reportValidity()) return;
    if (actionTitleField.hidden === false &&
        !validateSessionTitle(actionForm.elements.title, actionError)) return;
    actionError.hidden = true;
    actionConfirm.disabled = true;
    try {
      const action = pendingSessionAction.action;
      const updated = await applySessionAction(action, pendingSessionAction.session,
        actionForm.elements.title.value.trim(), pendingSessionAction);
      // Forking deliberately moves to the new conversation's composer.
      if (action === "fork") restoreSessionActionFocus = null;
      actionDialog.close();
      pendingSessionAction = null;
      if (action === "fork") {
        closeDrawers();
        pendingForkComposerFocus = `${updated.project_id}/${updated.id}`;
        focusForkComposerWhenReady();
      }
    } catch (error) {
      if (error?.name === "AbortError") return;
      writeUiText(actionError, errorMessage(error));
      actionError.hidden = false;
      actionError.focus();
    } finally {
      actionConfirm.disabled = false;
    }
  });

  function openNewTask() {
    newTaskComposerFocus.cancel();
    showActiveSessions();
    navigation.newTask(navigation.get().projectId || navigation.preferredProject());
    closeDrawers();
    prompt.focus();
  }
  $("#new-session").addEventListener("click", openNewTask);
  let creatingSkill = false;
  window.addEventListener("mdo-create-skill", event => {
    const detail = event.detail;
    if (creatingSkill || !detail || detail.target !== (targetState().selected?.id || "local") ||
        !/^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$/.test(detail.projectId) ||
        typeof detail.text !== "string" || detail.text.length > 32000) return;
    creatingSkill = true;
    const token = currentPageWriteToken(), owner = detail.target;
    const check = () => {
      if (currentPageWriteToken() !== token || (targetState().selected?.id || "local") !== owner)
        throw new Error(uiText("ui.app.theDeviceOrWorkspaceChangedCreateTheSkillAgain", {}, "设备或工作区状态已改变，请重新创建 Skill"));
    };
    const title = ["创建 Skill", "改进 Skill", "检查 Skill"].includes(detail.title) ? detail.title : uiText("ui.skillWorkbench.createSkill", {}, "创建 Skill");
    void createSkillAuthoringDraft({ createSession, draftStore, projectId: detail.projectId, text: detail.text, title, check })
      .then(session => { check(); navigation.select(session.project_id, session.id); closeDrawers(); prompt.focus(); })
      .catch(error => { if ((targetState().selected?.id || "local") === owner) toast(errorMessage(error), "error"); })
      .finally(() => { creatingSkill = false; });
  });

  let drawerReturnFocus = null;
  function setSidebar(open, options = {}) {
    shell.dataset.sidebar = open ? "open" : "closed";
    const button = mobileLayout.matches ? $("#open-sidebar") : $("#desktop-sidebar-toggle");
    const panel = $("#sidebar");
    if (open && panel.inert) {
      const opener = options.returnFocus ?? document.activeElement;
      drawerReturnFocus = opener instanceof HTMLElement &&
        opener !== document.body && opener.tabIndex >= 0 &&
        !panel.contains(opener) ? opener : button;
    }
    if (!open && panel.contains(document.activeElement)) {
      const reachable = drawerReturnFocus?.isConnected && drawerReturnFocus.getClientRects().length &&
        !drawerReturnFocus.matches(":disabled") && !drawerReturnFocus.closest("[hidden], [inert]");
      (reachable ? drawerReturnFocus : button).focus();
    }
    panel.inert = !open || shell.hasAttribute("data-settings-open");
    $("#open-sidebar").setAttribute("aria-expanded", String(open));
    $("#desktop-sidebar-toggle").setAttribute("aria-expanded", String(open));
    if (open && options.focus !== false && mobileLayout.matches)
      $("#close-sidebar").focus();
    if (options.persist === false) paneLayout?.apply();
    else paneLayout?.remember(open);
  }
  document.addEventListener("keydown", (event) => {
    if (event.key !== "Tab" || document.querySelector("dialog[open]")) return;
    const panel = mobileLayout.matches && shell.dataset.sidebar === "open"
      ? $("#sidebar") : null;
    if (!panel || settingsActive) return;
    const items = [...panel.querySelectorAll(
      'a[href], button:not([disabled]), input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])'
    )].filter((item) => item.getClientRects().length &&
      !item.closest("[hidden], [inert]"));
    if (!items.length) return;
    const first = items[0];
    const last = items[items.length - 1];
    if (!panel.contains(document.activeElement) ||
        (event.shiftKey ? document.activeElement === first :
          document.activeElement === last)) {
      event.preventDefault();
      (event.shiftKey ? last : first).focus();
    }
  });
  function closeDrawers() {
    if (mobileLayout.matches) setSidebar(false, { persist: false });
  }
  $("#open-sidebar").addEventListener("click", () => setSidebar(true));
  $("#close-sidebar").addEventListener("click", () => setSidebar(false));
  $("#desktop-sidebar-toggle").addEventListener("click", () => setSidebar(true));
  $("#scrim").addEventListener("click", closeDrawers);
  mobileLayout.addEventListener("change", (event) => {
    setSidebar(!event.matches && (paneLayout?.sidebarOpen() ?? true),
      { persist: false });
  });
  setSidebar(!mobileLayout.matches, { persist: false });
  paneLayout = createPaneLayout({ shell, mobileLayout,
    sidebarHandle: $("#sidebar-resize"),
    onLoaded(saved) {
      // A phone drawer's temporary state must not overwrite desktop preferences.
      if (!mobileLayout.matches)
        setSidebar(saved.sidebar_open, { persist: false, focus: false });
    },
  });

  $("#open-settings").addEventListener("click", () => navigation.openSettings("general"));
  $("#open-schedules").addEventListener("click", () => navigation.openSchedules());
  $("#close-schedules").addEventListener("click", () => navigation.backToWorkspace());
  $("#close-settings").addEventListener("click", () => {
    navigation.backToWorkspace();
  });

  const themeToggle = createThemeToggle({ button: $("#toggle-theme") });
  async function toggleTheme() {
    if (themeToggleBusy) return;
    if (settingsView?.hasPendingChanges()) {
      toast(t("settings.resolvePendingTheme", {},
        "先保存或放弃尚未保存的设置"), "error");
      return;
    }
    themeToggleBusy = true;
    try {
      const settings = settingsStore.get().data ?? (await loadSettings()).data;
      if (!settings?.appearance || !settings.etag)
        throw new Error(t("settings.notLoaded", {}, "当前设置尚未载入"));
      const theme = themeToggle.isDark() ? "light" : "dark";
      const patch = { appearance: { theme } };
      await previewSettings(patch);
      await applySettings(patch, settings.etag);
      toast(theme === "dark" ? t("settings.themeDarkApplied", {}, "已切换为深色主题")
        : t("settings.themeLightApplied", {}, "已切换为浅色主题"));
    } catch (error) { toast(errorMessage(error), "error"); }
    finally { themeToggleBusy = false; }
  }

  async function exportSelectedSession() {
    const session = currentExportSession();
    if (!session) return;
    try { await handleSessionAction("export", session); }
    catch (error) { toast(errorMessage(error), "error"); }
  }
  for (const button of exportButtons)
    button.addEventListener("click", () => void exportSelectedSession());

  shortcuts = createKeyboardShortcuts({
    dialog: $("#shortcuts-dialog"), navigation, search: conversationSearch,
    onNew: openNewTask,
    onExport: exportSelectedSession,
    onSettings: (open) => open ? navigation.openSettings("general")
      : $("#close-settings").click(),
    onToggleTheme: toggleTheme,
    onSessionSearch: () => sessionSearch.open(),
    onStop: stopComposer, isRunning: () => Boolean(activeRun) && !agentThreads.isOpen(),
    isDrawerOpen: () => mobileLayout.matches && shell.dataset.sidebar === "open",
    closeDrawers,
  });
  $("#open-shortcuts").addEventListener("click", () => shortcuts.openHelp());
  $("#open-about").addEventListener("click", () => openAboutWindow({ owner: $("#settings-workspace") }));
  $("#toggle-theme").addEventListener("click", () => void toggleTheme());

  function scheduleTaskRefresh() {
    if (document.hidden) {
      window.clearTimeout(tasksTimer); tasksTimer = 0; return;
    }
    const detail = taskDetailStore.get().data;
    const active = (tasksStore.get().data?.items ?? []).some((item) => !item.terminal) ||
      detail?.detail?.terminal === false || detail?.output?.complete === false;
    const delay = active ? 2500 : liveConnection.isConnected() ? 30_000 : 8000;
    if (tasksTimer && tasksDelay <= delay) return;
    window.clearTimeout(tasksTimer);
    tasksDelay = delay;
    tasksTimer = window.setTimeout(() => {
      tasksTimer = 0;
      resourceRefresh.request(["tasks", "task"]);
      scheduleTaskRefresh();
    }, delay);
  }
  tasksStore.subscribe(scheduleTaskRefresh);
  taskDetailStore.subscribe(state => {
    if (state.status === "ready" && state.data?.output?.more) resourceRefresh?.request(["task"]);
    scheduleTaskRefresh();
  });
  function scheduleRunsRefresh() {
    const snapshot = runsStore.get();
    const selected = navigation.get();
    // Continue is durable before the next run exists. During that interval
    // active_runs can be zero, even with no queued prompts or active goal.
    const continuing = () => !activeRun && [stoppedRecoveryOwner, recoveryStore.get().data]
      .some(owner => owner?.continue_pending && recoveryMatchesWorkspace(owner, navigation.get()));
    const outstanding = Number(snapshot.data?.active_runs ?? 0) > 0 || Boolean(activeRun) ||
      continuing() || (resourceRefresh && goals.active()) ||
      promptQueue.hasUnsettled(selected.projectId, selected.sessionId) || submissionController?.hasCapacityWaits() ||
      (selected.view === "workspace" && selected.sessionId &&
        draftStore?.submission(`${selected.projectId}/${selected.sessionId}`)?.state === "prepared");
    if (document.hidden || (liveConnection.isConnected() && !outstanding)) {
      window.clearTimeout(runsTimer); runsTimer = 0; return;
    }
    if (runsTimer) return;
    runsTimer = window.setTimeout(() => {
      runsTimer = 0;
      // Keep reconciliation independent of both the live channel and slow
      // peripheral reads. Each lane still permits only one in-flight GET.
      const names = ["runs", "queue", "queueCapacity"];
      if (goals.active()) names.push("goals");
      if (continuing()) names.push("recovery");
      if (activeRun && liveConnection.isConnected()) names.push("asks", "approvals");
      resourceRefresh?.request(names);
      scheduleRunsRefresh();
    }, outstanding ? 2500 : 8000);
  }
  runsStore.subscribe(scheduleRunsRefresh);
  const sessionMetadataSync = createSessionMetadataSync({ navigation,
    store: sessionDetailStore, readSession, loadSessions,
    onRestored: refreshSelectedQueue });
  function scheduleSessionRefresh() {
    window.clearTimeout(sessionTimer);
    if (document.hidden || liveConnection.isConnected()) return;
    sessionTimer = window.setTimeout(async () => {
      try { await sessionMetadataSync.refresh(); }
      catch { /* Keep the last known state until the next bounded check. */ }
      scheduleSessionRefresh();
    }, 8000);
  }
  function scheduleApprovalRefresh() {
    const pending = Number(approvalsStore.get().data?.total ?? 0);
    const interactive = pending || asksStore.get().data?.items?.length;
    const connected = liveConnection.isConnected();
    if (document.hidden || (connected && (!interactive || activeRun))) {
      window.clearTimeout(approvalsTimer); approvalsTimer = 0; return;
    }
    if (approvalsTimer) return;
    approvalsTimer = window.setTimeout(() => {
      approvalsTimer = 0;
      resourceRefresh.request(connected ? ["approvals", "asks"] : ["approvals", "asks", "recovery"]);
      scheduleApprovalRefresh();
    }, activeRun || interactive ||
      recoveryStore.get().data?.resume_required ? 2500 : 8000);
  }
  resourceRefresh = createResourceRefresh({
    enabled: () => !document.hidden,
    stores: { runs: runsStore, tasks: tasksStore, task: taskDetailStore, sessions: sessionsStore,
      approvals: approvalsStore, asks: asksStore, recovery: recoveryStore, goals },
    operations: {
      async runs() {
        const focusStop = document.activeElement === send;
        const version = routeVersion;
        await loadRuns();
        if (focusStop && !activeRun && version === routeVersion && !prompt.disabled &&
            (document.activeElement === send || document.activeElement === document.body) &&
            shell.dataset.sidebar !== "open" && !document.querySelector("dialog[open]"))
          prompt.focus({ preventScroll: true });
      },
      queue: refreshSelectedQueue, tasks: loadTasks, approvals: loadApprovals,
      queueCapacity: () => submissionController.refreshCapacityWaits(
        navigation.get().view === "workspace" ? selectedKey : ""),
      asks: refreshSelectedAsks, recovery: loadRecovery, sessions: loadSessions,
      goals: goals.refresh,
      metadata: () => sessionMetadataSync.refresh(), task: refreshSelectedTask,
    },
  });
  function scheduleLiveRefresh() {
    if (liveConnection.isConnected()) resourceRefresh.request();
  }
  function syncLocalConnection(connected) {
    if (isRemoteTarget()) return;
    const recovering = connected && localServiceReconnecting;
    localServiceReconnecting = !connected;
    if (connected && draftError?.code === "network_error") draftError = null;
    if (composerErrorState?.error?.code === "network_error" &&
        !composerErrorState.error.runAdmissionUncertain) hideComposerError();
    syncRuntimeLabel(); setRun(activeRun); renderDraftStatus();
    if (connected) void purgeRecovery.resumeReads();
    if (connected && !purgeRecovery.isPaused())
      draftStore.resumeSaves({ retryReads: recovering });
    if (recovering && !purgeRecovery.isPaused())
      void projectDraftSelection.restoreLegacy();
    if (recovering) void recoverCatalogs();
    if (recovering) void recoverSettings();
    if (connected) runStops.resume();
  }
  liveConnection.subscribe((event) => {
    if (event.type === "changed") { scheduleLiveRefresh(); void deliveries.refresh(); }
    else if (event.type === "queue_changed") promptQueue.applyDelta(event.data);
    else if (event.type === "runtime_changed") {
      runPollReads.cancel();
      runStops.clear();
      purgeRecovery.markWriteConflict(new ApiError(uiErrorText("error.detail.serviceGenerationChanged", {}, "Service generation changed"), {
        code: event.reason === "restart" ? "service_restarted" : "write_token_conflict",
      }));
    } else if (event.type === "reachable") {
      syncLocalConnection(event.connected);
    }
    else if (event.type === "status") {
      syncLocalConnection(event.connected);
      scheduleTaskRefresh(); scheduleRunsRefresh();
      scheduleSessionRefresh(); scheduleApprovalRefresh();
      if (event.connected) {
        runPollReads.cancel();
        window.clearTimeout(runMonitor); runMonitor = 0;
        void loadBootstrap();
        void refreshSelectedTimeline();
        if (!purgeRecovery.isPaused()) draftStore.resumeSaves();
        scheduleLiveRefresh();
      } else if (activeRun) scheduleRunPoll();
    }
  });
  liveConnection.pause(document.hidden);
  liveConnection.start(currentPageWriteToken());
  window.addEventListener("pagehide", () => { runPollReads.cancel(); runStops.dispose(); resourceRefresh.pause(); liveConnection.pause(true); });
  function resumeWorkspaceReads() {
    resourceRefresh.resume();
    resourceRefresh.request();
    void refreshSelectedTodo();
    void refreshSelectedTimeline();
    scheduleTaskRefresh();
    scheduleRunsRefresh();
    scheduleSessionRefresh();
    scheduleApprovalRefresh();
  }
  window.addEventListener("pageshow", event => {
    if (!document.hidden && event.persisted) resumeWorkspaceReads();
    else if (!document.hidden) resourceRefresh.resume();
    liveConnection.pause(document.hidden);
  });
  approvalsStore.subscribe(scheduleApprovalRefresh);
  asksStore.subscribe(scheduleApprovalRefresh);
  recoveryStore.subscribe(scheduleApprovalRefresh);
  recoveryStore.subscribe(scheduleRunsRefresh);
  window.setInterval(() => {
    if (document.hidden) return;
    refreshRelativeTimes();
    if (purgeRecovery.isPaused()) return;
    // A connected live channel may stay silent after the last change. Give
    // exhausted reads another chance using each store's normal probe cooldown.
    const failed = store => {
      const state = store.get();
      return state.status === "error" && isTransientReadError(state.error);
    };
    const reads = { runs: runsStore, approvals: approvalsStore, asks: asksStore };
    if (!activeRun) reads.recovery = recoveryStore;
    const names = Object.keys(reads).filter(name => failed(reads[name]));
    if (names.length) resourceRefresh.request(names);
    if (failed(todoStore) || todoStore.get().error?.code === "todo_not_synced") void refreshSelectedTodo();
  }, 30_000);
  document.addEventListener("visibilitychange", () => {
    liveConnection.pause(document.hidden);
    if (document.hidden) {
      runPollReads.cancel();
      window.clearTimeout(runMonitor); runMonitor = 0;
      resourceRefresh.pause();
      window.clearTimeout(tasksTimer); tasksTimer = 0;
      window.clearTimeout(runsTimer); runsTimer = 0;
      window.clearTimeout(sessionTimer);
      window.clearTimeout(approvalsTimer); approvalsTimer = 0;
    }
    else {
      resumeWorkspaceReads();
      refreshRelativeTimes();
      void recoverCatalogs();
      void recoverSettings();
      if (activeRun) scheduleRunPoll(100);
    }
  });

  // Begin restoring panel geometry as soon as settings choose the locale;
  // unrelated resource requests must not hold it behind their completion.
  let shellLocaleReady = Promise.resolve();
  settingsStore.subscribe(state => {
    if (state.status !== "ready" || !state.data) return;
    const snapshot = state.data;
    if (settingsActive && settingsView) return;
    applyAppearance(snapshot);
    shellLocaleReady = loadLocale(snapshot.locale).then(() => {
      if (settingsStore.get().data === snapshot)
        document.documentElement.dataset.mdoConfiguredLocale = document.documentElement.lang;
    }).catch(error => toast(errorMessage(error), "error"));
  });
  const settingsReady = loadSettings();
  void settingsReady.then(() => shellLocaleReady)
    .then(() => paneLayout.load());
  let initialLoadWarned = false;
  function reportInitialLoad(results) {
    if (initialLoadWarned ||
        !results.some(result => result.status === "rejected" &&
          result.reason?.name !== "AbortError" && !isTransientReadError(result.reason))) return;
    initialLoadWarned = true;
    toast(t("resource.partialLoad", {}, "部分资源暂时无法载入，可继续重试。"), "error");
  }
  // Host health, task, and approval reads populate their own
  // subscribed views. A delayed health response must not cover an already
  // loaded conversation with the startup timeout overlay.
  // A slow unrelated resource must not keep an explicit conversation route on
  // the uninitialized new-task shell.
  void Promise.allSettled([
    loadBootstrap(),
    loadTasks(),
    loadApprovals(),
  ]).then(reportInitialLoad);
  const sessionsReady = loadSessions();
  const catalogsReady = loadCatalogs();
  // A direct session URL already names its destination. Its sidebar and
  // selection catalogs may fill in after the conversation becomes usable;
  // routes without a session still need the catalog to choose a destination.
  const explicitSession = navigation.get().view === "workspace" &&
    Boolean(navigation.get().sessionId);
  if (explicitSession)
    void Promise.allSettled([sessionsReady, catalogsReady]).then(reportInitialLoad);
  document.documentElement.dataset.mdoStartupStage = "resources";
  const initial = await Promise.allSettled([
    ...(!explicitSession ? [sessionsReady, catalogsReady] : []),
    settingsReady,
    // The explicit route's navigation load already owns these reads and holds
    // its queue gate until they settle. A second boot read can stall the
    // startup overlay without making dispatch any safer.
    ...(!explicitSession ? [loadRecovery(), loadRuns()] : []),
  ]);
  reportInitialLoad(initial);

  // Only the opt-in startup choice waits for its language pack. Explicit
  // conversation routes still become usable without a locale fetch gate.
  if (!entryHash && !location.hash &&
      settingsStore.get().data?.workspace?.open_mode === "ask")
    await shellLocaleReady;

  document.documentElement.dataset.mdoStartupStage = "navigation";
  // Last-session restoration is a fallback, not a gate on the usable shell.
  // Keep tracking intent while that read runs so a new action wins over it.
  const androidShares = createAndroidShares({ draftStore, navigation, projectsStore, sessionsStore, modelsStore,
    mount: $("#composer-profile-controls .composer-options"),
    canWrite: () => Boolean(bootstrapStore.get().data?.ready) && !purgeRecovery.isPaused() && !localServiceReconnecting,
    onImported(result) {
      showActiveSessions(); navigation.select(result.project_id, result.session_id); closeDrawers();
      draftStore.select(result.key); prompt.focus(); void loadSessions({ retry: true });
    } });
  void startWorkspaceNavigation({ navigation, settingsStore, sessionsStore,
    runsStore,
    sessionDetailStore,
    dialog: $("#startup-choice-dialog"),
    title: $("#startup-last-title"),
    continueButton: $("#startup-continue"),
    newButton: $("#startup-new"), prompt, entryHash,
    shouldRestore: () => !androidShares.hasPending() && startupIntent.allowsRestore(),
    subscribeWritable: purgeRecovery.subscribe,
    canPersistSelection: () => !purgeRecovery.isPaused() && (!isRemoteTarget() ||
      (targetState().connected && !targetState().runtimeChanged &&
        targetState().selected.mode !== "view")) }).catch(() => {
      toast(t("startup.readFailed", {},
        "无法读取上次会话，将使用当前会话列表。"), "error");
    }).finally(() => startupIntent.destroy());
  if (!navigation.get().sessionId) void newTaskController.reconcile();
  scheduleTaskRefresh();
  scheduleSessionRefresh();
  scheduleApprovalRefresh();
  backupImport.resume();
}

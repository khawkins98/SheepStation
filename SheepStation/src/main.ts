import { os93SnapshotRestriction, usesOs93SetupCd } from "./shared/os93-setup.ts";
import { invoke } from "@tauri-apps/api/core";
import { emit, listen } from "@tauri-apps/api/event";
import { getCurrentWebview } from "@tauri-apps/api/webview";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { OPEN_SHEEP_APPS_EVENT, renderHelpWindow } from "./help/window.ts";
import { renderInspectorWindow } from "./inspector/window.ts";
import { showCatalogModal } from "./library/catalog-modal.ts";
import { bindCpuUsageHelp } from "./library/cpu-usage.ts";
import {
  applyLaunchQueue,
  checkRunning,
  drainPendingOpenPaths,
  handleFileDrop,
  handleLibraryAction,
  loadScreenshots,
  loadVms,
  offerSoftwareUpdateChanges,
  OPEN_INSPECTOR_EVENT,
  openInspectorWindow,
  pollRunningStatus,
  refreshGuestVmRuntimeStatus,
  showDeviceMenu,
  showVmActionsMenu,
  startMac,
  syncAdmissionCountdown,
  handOverVolume,
} from "./library/library-actions.ts";
import { bindLibraryEvents, readMissingSnapshotLists, refreshSnapshotsForVm, renderLibrary, refreshShutdownWatch } from "./library/library-view.ts";
import {
  clearUpgradeDiscStatusCache,
  refreshAllUpgradeDiscStatuses,
  refreshUpgradeDiscStatus,
} from "./library/upgrade-wizard.ts";
import {
  changeSoftwareDisc,
  copyFilesOntoVolume,
  highlightVolumeDropRow,
  insertGuestTools,
  invalidateMachineTypeStatus,
  refreshGuestToolsStatus,
  refreshMachineTypeStatus,
  refreshWritableVolumesAndRender,
  reloadGuestToolsStatus,
  volumeRowUnderPointer,
  workDiskVolume,
  writableVolumesFor,
} from "./library/media-modals.ts";
import { renderRunsWindow } from "./runs/window.ts";
import {
  captureSdl3WindowFrame,
  dispatchSdl3MenuCommand,
  handleSdl3CloseRequested,
  handleSdl3ConsoleEvent,
  openConsoleWindow,
  pollConsoleDeviceActivity,
  syncSdl3ChromeForVm,
  syncSdl3WindowTitleForVm,
  updateSdl3ResizePresentation,
} from "./sdl3-console/console-controller.ts";
import { loadVmPrefs } from "./settings/prefs-cache.ts";
import { handleLibrarySamePidRestart, handleSettingsSamePidRestart } from "./shared/console-resources.ts";
import type { HybridPendingApproval, McpControlStatus, PendingConsentPrompt } from "./shared/ipc-types.ts";
import { canTrustPublisher, promptUserForHybridApproval } from "./shared/hybrid-approval-ui.ts";
import { isMcpControlVisible, promptUserForConsent } from "./shared/mcp-consent.ts";
import {
  bindAppSettingsEvents,
  handleAppSettingsAction,
  loadDeveloperTools,
  OPEN_APP_SETTINGS_EVENT,
  openAppSettingsWindow,
  promptPrintToHostPrinter,
  refreshAppSettings,
  refreshHybridAppSettings,
  refreshMcpAppSettings,
  renderAppSettingsView,
  runInstallPdfConverter,
  unclassic,
} from "./settings-window/app-settings.ts";
import {
  applyDebugEnvUpdate,
  bindSettingsInputEvents,
  captureDebugEnvVars,
  ensurePrefsLoaded,
  handleSettingsAction,
  openMacSettings,
  refreshDiskService,
  refreshVdeHostStatus,
  refreshVdeLaunchReport,
  refreshVmBackups,
  renderSettings,
  settingsSections,
  vdeLaunchNoticeFor,
  waitForConfigurationSaves,
} from "./settings-window/mac-settings.ts";
import { askConfirm } from "./shared/ask.ts";
import { errorMessage } from "./shared/command-error.ts";
import type { LaunchQueueState } from "./shared/console-status.ts";
import { VM_DEBUG_ENV_UPDATED_EVENT, type DebugEnvUpdatedPayload } from "./shared/debug-env.ts";
import { deviceMenuItems, type DeviceKind } from "./shared/device-menus.ts";
import { escapeCssValue, escapeHtml } from "./shared/escape.ts";
import type { EmulatorStatus, Sdl3ConsoleEventEnvelope, VmProfile } from "./shared/ipc-types.ts";
import { JIT_CACHE_NOTICE, shouldShowJitCacheNotice } from "./shared/jit-cache-notice.ts";
import { actionForMenuCommand, libraryMenuAction } from "./shared/menu-commands.ts";
import { shouldResendMenuState } from "./shared/menu-sync.ts";
import { canRestartMac } from "./shared/power-actions.ts";
import { buildPrintSavedToastActions } from "./shared/print-actions.ts";
import { acceptSystemDiskChoices, normalizeSystemDiskGiB } from "./shared/system-disk-size.ts";
import { skipWhileRunning } from "./shared/skip-while-running.ts";
import { nativeNvramStartNotice, type NativeNvramAtStart } from "./shared/native-nvram-choice.ts";
import { showToast } from "./shared/toast.ts";
import { attachUnclassicSettingsWindow, UNCLASSIC_PENDING_CLOSE_MESSAGE } from "./shared/unclassic-settings.ts";
import { opticalDeviceReadiness } from "./shared/vm-state.ts";
import type { Kit } from "./shared/wizard-unclassic.ts";
import { shouldScrollActiveSectionOnRender, store } from "./state/app-store.ts";
import {
  closeSoftwareCancellation,
  refreshLaunchTimes,
  showAcknowledgementsModal,
  showHelpWindow,
  withSoftwareProgress,
  withStorageBusy,
} from "./state/ui-helpers.ts";
import {
  cancelWizard,
  finishSetupAssistant,
  handleWizardAction,
  openSetupAssistant,
  recheckSystemDiskCapacity,
  refreshNewWorldSupport,
} from "./wizard/wizard-actions.ts";
import { bindWizardEvents, renderWizardStep } from "./wizard/wizard-view.ts";

function triggerVmAction(action: string, vmId: string): void {
  const button = document.createElement("button");
  button.dataset.action = action;
  button.dataset.id = vmId;
  void handleAction({ target: button } as unknown as Event);
}

function menuTargetVm(): VmProfile | undefined {
  return store.vms.find((vm) => vm.id === store.selectedVmId);
}

async function syncMacMenu(): Promise<void> {
  const vm = menuTargetVm();
  const running = vm ? store.runningVmIds.has(vm.id) : false;
  const unclassicDiskAttached = Boolean(vm && running && store.unclassicDiskAttachedVmIds.has(vm.id));
  const transientDiscAttached = Boolean(vm && running && store.transientDiscAttachedVmIds.has(vm.id));
  const state = {
    vmName: vm?.name ?? null,
    running,
    snapshotBusy: Boolean(vm && (store.snapshotBusyByVm.has(vm.id) || os93SnapshotRestriction(vm) || transientDiscAttached)),
    canRestart: Boolean(vm && canRestartMac(vm)),
    canUseOptical: Boolean(vm && opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached),
    hasDisc: !usesOs93SetupCd(vm) && Boolean(vm?.runtime_optical_media),
    isConsole: running,
    pointerLocked: Boolean(vm && (store.sdl3MouseGrabbedByVm.get(vm.id) ?? false)),
    isMacWindow: false,
    canUseWritableVolumes: Boolean(vm && (writableVolumesFor(vm.id)?.supported ?? false)),
    hasWorkDisk: Boolean(vm && (writableVolumesFor(vm.id)?.hasWorkDisk ?? false)),
    workDiskOnTheMac: Boolean(vm && workDiskVolume(vm.id)?.present),
    canMarkInstalled: Boolean(
      vm && !vm.os93_setup && !running && (
        (vm.storage_topology === "native-separate-v1" && vm.newworld_boot_role === "installer")
        || (vm.installed_partition != null && vm.active_boot_partition !== vm.installed_partition)
      ),
    ),
    canBootInstaller: Boolean(
      vm && !vm.os93_setup && !running && vm.storage_topology === "native-separate-v1" && vm.installer_media,
    ),
    expertMode: store.developerToolsEnabled,
    openMacs: [...store.runningVmIds]
      .map((runningId) => store.vms.find((candidate) => candidate.id === runningId))
      .filter((candidate): candidate is VmProfile => Boolean(candidate))
      .map((candidate) => ({ label: candidate.id, title: candidate.name })),
    ...(vm
      ? (() => {
          const deviceView = {
            running,
            hasWorkDisk: writableVolumesFor(vm.id)?.hasWorkDisk ?? false,
            workDiskOnTheMac: Boolean(workDiskVolume(vm.id)?.present),
            writableVolumesSupported: writableVolumesFor(vm.id)?.supported ?? true,
            unclassicDiskAttached,
            transientDiscAttached,
          };
          const reason = (kind: DeviceKind) =>
            deviceMenuItems(kind, vm, deviceView).find((item) => item.explanation)?.label ?? null;
          return {
            opticalReason: reason("optical"),
            workDiskReason: reason("work-disk"),
            sharedFolderReason: reason("shared-folder"),
          };
        })()
      : { opticalReason: null, workDiskReason: null, sharedFolderReason: null }),
  };
  const key = JSON.stringify(state);
  if (!shouldResendMenuState(key, store.lastMenuStateKey, store.menuFocusChanged)) return;
  store.lastMenuStateKey = key;
  store.menuFocusChanged = false;
  await invoke("sync_mac_menu", { state }).catch(() => { /* the menu is a convenience */ });
}

function dispatchLibraryMenuCommand(command: string | null): boolean {
  const action = libraryMenuAction(command);
  if (!action) return false;
  if (action === "wizard" && store.emulatorUnavailable) {
    showToast("Choose SheepShaver before creating a Mac.", "info");
    return true;
  }
  triggerVmAction(action, "");
  return true;
}

async function bindMenuCommands(): Promise<void> {
  void getCurrentWindow().onFocusChanged(({ payload: focused }) => {
    if (!focused) return;
    store.menuFocusChanged = true;
    void syncMacMenu();
  });
  await listen("menu-command", (event) => {
    const command = String(event.payload);
    if (command === "app.quit") {
      void confirmAndQuitWithRunningMacs();
      return;
    }
    if (dispatchLibraryMenuCommand(command)) return;
    const vm = menuTargetVm();
    if (!vm) return;
    const action = actionForMenuCommand(command);
    if (action) triggerVmAction(action, vm.id);
  });
}

async function confirmAndQuitWithRunningMacs(exitApp = true): Promise<boolean> {
  if (store.quitConfirmInFlight) return false;
  store.quitConfirmInFlight = true;
  try {
    const liveRunningIds = await invoke<string[]>("get_quit_blocking_vm_ids").catch(() => [...store.runningVmIds]);
    if (liveRunningIds.length === 0) {
      if (exitApp) {
        try {
          await invoke("confirm_app_quit", { confirmedRunningIds: [] });
        } catch (err) {
          showToast(`Could not quit: ${errorMessage(err)}`, "error");
          return false;
        }
      }
      return true;
    }

    const running = liveRunningIds.map((id) => ({
      id,
      name: store.vms.find((vm) => vm.id === id)?.name ?? id,
    }));
    const names = running.map((vm) => `“${vm.name}”`).join(", ");
    const plural = running.length === 1 ? "Mac is" : "Macs are";
    const proceed = await askConfirm({
      id: "quit-with-running-macs-confirm",
      title: `${running.length} ${plural} still running`,
      confirmLabel: "Force Them to Stop and Quit",
      cancelLabel: "Go Back",
      destructive: true,
      busy: () => store.storageBusy,
      body: `
        <p>${escapeHtml(names)}</p>
        <p>Quitting SheepStation forces running Macs to stop, losing anything they have not saved.</p>
        <p class="ss-text-muted">Going back lets you shut them down from inside Mac OS
          (Special → Shut Down), which is the only way to be sure their disks are written out.</p>`,
    });
    if (!proceed) return false;

    for (const vm of running) {
      await invoke("force_stop_vm", { id: vm.id }).catch((err) =>
        console.error(`force stop of ${vm.id} during quit failed: ${errorMessage(err)}`),
      );
    }
    if (exitApp) {
      try {
        await invoke("confirm_app_quit", { confirmedRunningIds: liveRunningIds });
      } catch (err) {
        showToast(`Could not quit: ${errorMessage(err)}`, "error");
        return false;
      }
    }
    return true;
  } finally {
    store.quitConfirmInFlight = false;
  }
}

function isMacOsHost(): boolean {
  return typeof navigator !== "undefined" && /mac/i.test(navigator.platform || navigator.userAgent || "");
}

async function guardLibraryCloseWhileMacsRun(): Promise<void> {
  if (isMacOsHost()) return;
  const thisWindow = getCurrentWindow();
  let closeAuthorized = false;
  await thisWindow.onCloseRequested(async (event) => {
    if (closeAuthorized) return;
    const running = [...store.runningVmIds]
      .map((id) => store.vms.find((vm) => vm.id === id))
      .filter((vm): vm is VmProfile => Boolean(vm));
    if (running.length === 0) return;

    event.preventDefault();
    const confirmed = await confirmAndQuitWithRunningMacs(false);
    if (!confirmed) return;

    closeAuthorized = true;
    await thisWindow.close();
  });
}

function render(): void {
  const app = document.getElementById("app")!;
  const active = document.activeElement as HTMLElement | null;
  const activeId = active?.id || "";
  const activeSelection = activeId === "library-search" && active instanceof HTMLInputElement
    ? { start: active.selectionStart, end: active.selectionEnd }
    : null;
  const activeAction = active?.dataset.action || "";
  const activeMac = active?.dataset.id;
  const activeTarget = active?.dataset.target || "";
  const activeMode = active?.dataset.mode || "";
  const activeSection = active?.dataset.section || "";
  const prevSettingsSection = document.querySelector<HTMLElement>(".console-settings__pane")?.dataset.settingsSection ?? null;
  const scrollPositions = [".settings-content", ".console-settings__nav", ".console-settings__pane", ".cc-list", ".cc-detail"]
    .map((selector) => {
      const node = document.querySelector<HTMLElement>(selector);
      return {
        selector,
        top: node?.scrollTop ?? 0,
        section: node?.dataset.settingsSection,
        key: node?.dataset.scrollKey,
      };
    });
  switch (store.currentView) {
    case "library":
      app.innerHTML = renderLibrary();
      break;
    case "wizard":
      app.innerHTML = renderWizardStep();
      break;
    case "settings":
      app.innerHTML = renderSettings();
      refreshVdeHostStatus();
      break;
    case "app-settings":
      app.innerHTML = renderAppSettingsView();
      break;
    case "inspector":
      return;
  }
  bindEvents();
  for (const saved of scrollPositions) {
    const pane = document.querySelector<HTMLElement>(saved.selector);
    if (pane && pane.dataset.settingsSection === saved.section && pane.dataset.scrollKey === saved.key) {
      pane.scrollTop = saved.top;
    }
  }
  void syncMacMenu();
  syncAdmissionCountdown();
  if (store.currentView === "library" && store.selectedVmId && store.runningVmIds.has(store.selectedVmId)) {
    updateSdl3ResizePresentation(
      store.selectedVmId,
      store.sdl3ResizeStateByVm.get(store.selectedVmId) ?? null,
    );
  }
  let restore: HTMLElement | null = null;
  if (store.pendingFocusSelector) {
    restore = document.querySelector(store.pendingFocusSelector) as HTMLElement | null;
    store.pendingFocusSelector = "";
  } else if (store.focusWizardHeading) {
    restore = document.getElementById("wizard-step-title");
    store.focusWizardHeading = false;
  } else if (activeId) {
    restore = document.getElementById(activeId);
    if (!restore && activeAction === "unclassic") restore = document.getElementById("unclassic-primary");
  } else if (activeAction) {
    const macPart = activeMac ? `[data-id="${escapeCssValue(activeMac)}"]` : "";
    const targetPart = activeTarget ? `[data-target="${escapeCssValue(activeTarget)}"]` : "";
    const modePart = activeMode ? `[data-mode="${escapeCssValue(activeMode)}"]` : "";
    const sectionPart = activeSection ? `[data-section="${escapeCssValue(activeSection)}"]` : "";
    restore = document.querySelector(
      `[data-action="${escapeCssValue(activeAction)}"]${macPart}${targetPart}${modePart}${sectionPart}`,
    );
  }
  restore?.focus({ preventScroll: true });
  if (activeSelection && restore instanceof HTMLInputElement) {
    try {
      restore.setSelectionRange(activeSelection.start, activeSelection.end);
    } catch { /* input type may disallow selection ranges on some engines */ }
  }
  const nextSettingsSection = document.querySelector<HTMLElement>(".console-settings__pane")?.dataset.settingsSection ?? null;
  if (shouldScrollActiveSectionOnRender(store.currentView, prevSettingsSection, nextSettingsSection, activeSection)) {
    restore?.scrollIntoView({ block: "nearest", inline: "nearest" });
  }
}

function bindEvents(): void {
  document.querySelectorAll("[data-action]").forEach((el) => {
    if (el.closest("#context-menu")) return;
    el.addEventListener("click", handleAction);
  });

  bindLibraryEvents((e, vmId, vmName) => {
    showVmActionsMenu(
      e.clientX,
      e.clientY,
      vmId,
      vmName,
      true,
      false,
      e.currentTarget as HTMLElement | null,
      handleAction,
    );
  });
  bindWizardEvents(recheckSystemDiskCapacity);
  bindAppSettingsEvents();
  bindSettingsInputEvents();
}

async function handleAction(e: Event): Promise<void> {
  const target = (e.target as HTMLElement).closest("[data-action]") as HTMLElement | null;
  if (!target) return;

  const action = target.dataset.action;
  const id = target.dataset.id;
  if (!action) return;

  if (await handleWizardAction(action, target)) return;
  if (await handleAppSettingsAction(action, target, e, refreshNewWorldSupport)) return;
  if (action === "mcp-stop-control" && id) {
    // The user's emergency brake for remote control: a failure must not look like success.
    await invoke("mcp_stop_control", { vmId: id })
      .catch((err) => showToast(`Could not stop Remote Control: ${errorMessage(err)}`, "error"));
    await refreshMcpControlStatuses();
    render();
    return;
  }
  if (action === "mcp-pause-control" && id) {
    await invoke("mcp_pause_control", { vmId: id })
      .catch((err) => showToast(`Could not pause Remote Control: ${errorMessage(err)}`, "error"));
    await refreshMcpControlStatuses();
    render();
    return;
  }
  if (action === "mcp-resume-control" && id) {
    await invoke("mcp_resume_control", { vmId: id })
      .catch((err) => showToast(`Could not resume Remote Control: ${errorMessage(err)}`, "error"));
    await refreshMcpControlStatuses();
    render();
    return;
  }
  if (await handleSettingsAction(action, target, id)) return;
  await handleLibraryAction(action, target, id, handleAction);
}

async function refreshMcpControlStatuses(): Promise<void> {
  try {
    const list = await invoke<McpControlStatus[]>("mcp_list_control_statuses");
    store.mcpControlByVm.clear();
    for (const item of list) {
      if (isMcpControlVisible(item)) store.mcpControlByVm.set(item.vmId, item);
    }
  } catch {
    // Non-fatal if backend has no control statuses.
  }
}

/** The 2-second timer's entry to the status poll; overlapping ticks are skipped, not stacked. */
const pollRunningStatusTick = skipWhileRunning(pollRunningStatus);

let activeConsentPrompt: { requestId: string; controller: AbortController } | null = null;
let activeHybridApprovalDigest: string | null = null;
const MAX_HYBRID_APPROVAL_QUEUE = 16;

function isHybridDigestDecided(packageDigest: string): boolean {
  return Boolean(
    store.hybridPolicy?.entries.some(
      (e) =>
        e.packageDigest === packageDigest &&
        (e.status === "approved" || e.status === "revoked"),
    ),
  );
}

async function drainHybridApprovalQueue(): Promise<void> {
  if (store.isAssistantWindow || store.isSettingsWindow || store.currentView === "app-settings") return;
  if (store.hybridApprovalModalActive) return;
  store.hybridApprovalModalActive = true;
  try {
    while (store.hybridApprovalQueue.length > 0) {
      const pending = store.hybridApprovalQueue.shift()!;
      if (isHybridDigestDecided(pending.packageDigest)) continue;
      activeHybridApprovalDigest = pending.packageDigest;
      let choice;
      try {
        choice = await promptUserForHybridApproval(pending);
      } finally {
        activeHybridApprovalDigest = null;
      }
      if (choice === "deny") continue;
      const maxMemMib = Math.min(Math.max(pending.requestedMemMib, 1), 4096);
      const maxTimeoutMs = 30_000;
      try {
        if (choice === "trust_publisher" && canTrustPublisher(pending)) {
          store.hybridPolicy = await invoke("trust_hybrid_publisher", {
            publisherId: pending.publisherId,
            pubkeySha256: pending.pubkeySha256,
            trustTier: "third_party",
            maxMemMib,
            maxTimeoutMs,
            allowTiles: pending.allowTiles,
          });
          store.hybridPolicyError = null;
          await emit("hybrid-policy-changed", {});
          showToast(`Trusted publisher ${pending.publisherId}. Retry launching the app.`, "success", 5000);
        } else if (choice === "allow_version") {
          store.hybridPolicy = await invoke("approve_hybrid_package", {
            packageDigest: pending.packageDigest,
            packageId: pending.packageId,
            trustTier: pending.hasValidSig ? "third_party" : "local_dev",
            maxMemMib,
            maxTimeoutMs,
            allowTiles: pending.allowTiles,
          });
          store.hybridPolicyError = null;
          await emit("hybrid-policy-changed", {});
          showToast(`Approved ${pending.packageId}. Retry launching the app.`, "success", 5000);
        }
      } catch (err) {
        showToast(`Could not save Hybrid Application approval: ${String(err ?? "unknown error")}`, "error", 6000);
      }
    }
  } finally {
    activeHybridApprovalDigest = null;
    store.hybridApprovalModalActive = false;
  }
}

async function drainPendingMcpConsents(): Promise<void> {
  if (store.isAssistantWindow || store.isSettingsWindow || store.currentView === "app-settings") return;
  if (store.mcpConsentModalActive) {
    // Close the visible prompt immediately if the backend expired or cancelled it.
    const currentPrompt = activeConsentPrompt;
    if (currentPrompt) {
      const pending = await invoke<PendingConsentPrompt[]>("mcp_pending_consents").catch(() => null);
      if (
        pending !== null &&
        activeConsentPrompt === currentPrompt &&
        !pending.some((p) => p.requestId === currentPrompt.requestId)
      ) {
        currentPrompt.controller.abort();
      }
    }
    return;
  }
  store.mcpConsentModalActive = true;
  try {
    while (true) {
      const pending = await invoke<PendingConsentPrompt[]>("mcp_pending_consents").catch(() => []);
      if (pending.length === 0) break;
      const current = pending[0];
      const controller = new AbortController();
      activeConsentPrompt = { requestId: current.requestId, controller };
      const decision = await promptUserForConsent(current, controller.signal);
      activeConsentPrompt = null;
      if (decision === null) continue;
      await invoke("mcp_respond_consent", {
        requestId: current.requestId,
        decision,
      }).catch((err) => {
        const msg = String(err ?? "");
        if (/expir|not found|unknown|no pending/i.test(msg)) {
          showToast("That permission request expired before you responded.", "info");
        } else {
          showToast(`Could not save permission choice: ${msg || "unknown error"}`, "error");
        }
      });
    }
  } finally {
    activeConsentPrompt = null;
    store.mcpConsentModalActive = false;
  }
}

store.hooks = {
  render,
  syncMacMenu,
  loadVms,
  pollRunningStatus,
  startMac,
  openMacSettings,
  openConsoleWindow,
  openSetupAssistant,
  openAppSettingsWindow,
  finishSetupAssistant,
  showHelpWindow,
  showAcknowledgementsModal,
  ensurePrefsLoaded,
  refreshVdeHostStatus,
  handleFileDrop,
  dispatchSdl3MenuCommand,
  dispatchLibraryMenuCommand,
  handOverVolume,
  syncSdl3ChromeForVm,
  refreshGuestVmRuntimeStatus,
  refreshMachineTypeStatus,
  refreshVmBackups,
  refreshVdeLaunchReport,
  refreshDiskService,
  loadScreenshots,
  showDeviceMenu: (kind, vmId, trigger) => showDeviceMenu(kind, vmId, trigger, handleAction),
  triggerVmAction,
};

async function init(): Promise<void> {
  if (new URLSearchParams(window.location.search).get("help")) {
    await renderHelpWindow(async () => {
      const library = await WebviewWindow.getByLabel("main");
      if (!library) return false;
      await library.show();
      await library.setFocus();
      await emit(OPEN_SHEEP_APPS_EVENT);
      return true;
    });
    return;
  }
  await loadDeveloperTools();
  if (new URLSearchParams(window.location.search).get("runs")) {
    renderRunsWindow();
    return;
  }
  try {
    store.nativeSystemDiskChoices = acceptSystemDiskChoices(
      await invoke<unknown>("native_system_disk_choices"),
    );
    store.wizardState.systemDiskGiB = normalizeSystemDiskGiB(
      store.wizardState.systemDiskGiB,
      store.nativeSystemDiskChoices,
    );
  } catch { /* keep the shipped list */ }
  await bindMenuCommands();
  void listen("developer-tools-changed", (event) => {
    const enabled = (event.payload as { enabled?: boolean })?.enabled;
    if (typeof enabled !== "boolean" || enabled === store.developerToolsEnabled) return;
    store.developerToolsEnabled = enabled;
    if (!enabled && store.settingsSection === "debug") store.settingsSection = "general";
    render();
  });

  const initParams = new URLSearchParams(window.location.search);
  store.isAssistantWindow = initParams.get("assistant") === "1";
  store.isSettingsWindow = Boolean(initParams.get("settings"));
  store.isInspectorWindow = Boolean(initParams.get("inspector"));
  if (store.isInspectorWindow) {
    store.currentView = "inspector";
  }
  // Before the first load: until this is set the window counts as the Library, and one redraw from a
  // background read would select the first Mac here, where Machine menu commands then act on it.
  if (initParams.get("appsettings")) {
    store.currentView = "app-settings";
  }

  store.vms = await loadVms();
  store.runningVmIds = await checkRunning();
  try {
    const sleepingIds = await invoke<string[]>("get_sleeping_vms");
    store.sleepingVmIds.clear();
    for (const id of sleepingIds) {
      if (store.runningVmIds.has(id)) store.sleepingVmIds.add(id);
    }
  } catch { /* keep empty sleep state */ }

  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
    window.addEventListener("ns-ui-test-fail-next-launch", () => {
      store.uiTestLaunchFailuresRemaining = 1;
    });
    let releaseCancellationFixture: (() => void) | null = null;
    window.addEventListener("ns-ui-test-hold-software-operation", (event) => {
      const operationId = (event as CustomEvent<string>).detail;
      void withStorageBusy("ui-test", "Preparing cancellation fixture…", () =>
        withSoftwareProgress(operationId, () => new Promise<void>((resolve) => {
          releaseCancellationFixture = resolve;
        })), "Held at the packaged UI cancellation boundary.");
    });
    window.addEventListener("ns-ui-test-release-software-operation", () => {
      releaseCancellationFixture?.();
      releaseCancellationFixture = null;
    });
    window.addEventListener("ns-ui-test-close-linkout", (event) => {
      const operationId = (event as CustomEvent<string>).detail;
      void closeSoftwareCancellation(operationId).then(() => {
        window.dispatchEvent(new Event("ns-ui-test-linkout-noncancellable"));
      });
    });
    window.addEventListener("ns-ui-test-request-sdl3-close", (event) => {
      const detail = (event as CustomEvent<string | { id?: string }>).detail;
      const targetId = typeof detail === "string" ? detail : detail?.id ?? store.selectedVmId;
      if (targetId) void handleSdl3CloseRequested(targetId);
    });
  }

  const params = new URLSearchParams(window.location.search);
  store.isAssistantWindow = params.get("assistant") === "1";

  if (params.get("appsettings")) {
    store.currentView = "app-settings";
    render();
    const unclassicBinding = attachUnclassicSettingsWindow({
      controller: unclassic,
      listen,
      onCloseBlocked: () => showToast(UNCLASSIC_PENDING_CLOSE_MESSAGE, "info"),
    });
    await refreshAppSettings();
    void listen("mcp-settings-changed", async () => {
      await refreshMcpAppSettings();
      render();
    });
    void listen("mcp-control-changed", async () => {
      await refreshMcpAppSettings();
      render();
    });
    void getCurrentWindow().onCloseRequested((event) => {
      if (unclassicBinding.blockCloseIfPending()) {
        event.preventDefault();
      }
    });
    return;
  }

  if (params.get("settings")) {
    const settingsVmId = params.get("settings")!;
    store.selectedVmId = settingsVmId;
    store.isSettingsWindow = true;
    store.currentView = "settings";
    store.settingsSection = params.get("section") || "general";
    await loadVmPrefs(settingsVmId);
    await refreshVmBackups(settingsVmId);
    await store.refreshVmPolicies(settingsVmId, false);
    const thisWindow = getCurrentWindow();
    let closeAuthorized = false;
    let settingsClosed = false;
    let writableVolumesPollInterval: ReturnType<typeof setInterval> | null = null;
    const settingsUnlistens: Array<() => void> = [];
    const registerSettingsUnlisten = (pending: Promise<() => void>) => {
      void pending.then((unlisten) => {
        if (settingsClosed) unlisten();
        else settingsUnlistens.push(unlisten);
      }).catch(() => {});
    };
    const unclassicBinding = attachUnclassicSettingsWindow({
      controller: unclassic,
      listen,
      onStatusChange: (status) => {
        store.settingsUnclassicRuntimeAvailable = status?.available ?? false;
        if (!settingsClosed) render();
      },
      onCloseBlocked: () => showToast(UNCLASSIC_PENDING_CLOSE_MESSAGE, "info"),
    });
    const cleanupSettingsWindow = () => {
      if (settingsClosed) return;
      settingsClosed = true;
      unclassicBinding.dispose();
      if (store.statusPollInterval) {
        clearInterval(store.statusPollInterval);
        store.statusPollInterval = null;
      }
      if (writableVolumesPollInterval) {
        clearInterval(writableVolumesPollInterval);
        writableVolumesPollInterval = null;
      }
      while (settingsUnlistens.length > 0) {
        settingsUnlistens.pop()?.();
      }
    };
    await thisWindow.onCloseRequested((event) => {
      if (closeAuthorized) {
        cleanupSettingsWindow();
        return;
      }
      event.preventDefault();
      if (unclassicBinding.blockCloseIfPending()) return;
      if (store.storageBusy || store.pdfConverterBusy || document.querySelector(".modal-overlay")) {
        showToast("Finish the current operation or dismiss its dialog before closing settings.", "info");
        return;
      }
      (document.activeElement as HTMLElement | null)?.blur();
      if (document.querySelector(".modal-overlay")) return;
      captureDebugEnvVars(settingsVmId);
      void waitForConfigurationSaves().then(async () => {
        cleanupSettingsWindow();
        closeAuthorized = true;
        await thisWindow.destroy();
      }).catch((error) => {
        closeAuthorized = false;
        showToast(`Could not close settings: ${errorMessage(error)}`, "error");
      });
    });
    registerSettingsUnlisten(listen("show-configuration-section", (event) => {
      const payload = event.payload as { id?: string; section?: string };
      if (payload.id !== settingsVmId) return;
      store.settingsSection = settingsSections().some(([key]) => key === payload.section)
        ? payload.section!
        : "general";
      render();
    }));
    registerSettingsUnlisten(listen("vm-updated", async (event) => {
      if ((event.payload as { id?: string })?.id && (event.payload as { id?: string }).id !== settingsVmId) return;
      const guestToolsWarm = reloadGuestToolsStatus(settingsVmId, false);
      const machineTypeWarm = refreshMachineTypeStatus(settingsVmId, false);
      const policyWarm = store.refreshVmPolicies(settingsVmId, false);
      store.vms = await loadVms();
      await loadVmPrefs(settingsVmId);
      await Promise.all([guestToolsWarm, machineTypeWarm, policyWarm]);
      if (!settingsClosed) {
        const updatedVm = store.vms.find((vm) => vm.id === settingsVmId);
        if (updatedVm) await getCurrentWindow().setTitle(`Settings for “${updatedVm.name}”`);
        render();
      }
    }));
    registerSettingsUnlisten(listen("mcp-control-changed", async () => {
      await refreshMcpControlStatuses();
      if (!settingsClosed) render();
    }));
    registerSettingsUnlisten(listen("vm-samepid-restarted", async (event) => {
      const restartedId = (event.payload as { id?: string })?.id;
      if (restartedId) invalidateMachineTypeStatus(restartedId);
      await handleSettingsSamePidRestart(
        event.payload as { id?: string; runId?: number },
        settingsVmId,
        {
          refreshLaunchTimes,
          refreshGuestVmRuntimeStatus,
          refreshShutdownWatch,
          render,
        },
      );
    }));
    registerSettingsUnlisten(listen(VM_DEBUG_ENV_UPDATED_EVENT, (event) => {
      const payload = event.payload as DebugEnvUpdatedPayload;
      if (payload?.id !== settingsVmId) return;
      if (applyDebugEnvUpdate(payload) && store.settingsSection === "debug") render();
    }));
    registerSettingsUnlisten(listen("vm-deleted", (event) => {
      if ((event.payload as { id?: string }).id === settingsVmId) {
        cleanupSettingsWindow();
        closeAuthorized = true;
        void thisWindow.destroy();
      }
    }));
    registerSettingsUnlisten(listen("pdf-converter-changed", () => {
      void invoke<EmulatorStatus>("check_emulator_status")
        .then((status) => {
          store.engineStatus = status;
          if (!settingsClosed && store.settingsSection === "network") render();
        })
        .catch(() => {});
    }));
    registerSettingsUnlisten(getCurrentWebview().onDragDropEvent(async (event) => {
      if (event.payload.type === "leave") {
        highlightVolumeDropRow(null);
        return;
      }
      const volume = volumeRowUnderPointer(event.payload.position);
      if (event.payload.type === "enter" || event.payload.type === "over") {
        highlightVolumeDropRow(volume);
        return;
      }
      if (event.payload.type === "drop") {
        highlightVolumeDropRow(null);
        if (volume) await copyFilesOntoVolume(settingsVmId, volume, [...event.payload.paths]);
        else showToast("Drop files onto a writable disk row, or onto the Mac display to install software.", "info");
      }
    }));
    // A pause set before this window opened sends no event, and its Resume button must show.
    await refreshMcpControlStatuses();
    render();
    void refreshWritableVolumesAndRender(settingsVmId);
    void invoke<EmulatorStatus>("check_emulator_status")
      .catch((): EmulatorStatus => ({ found: false, path: "", detail: "" }))
      .then((status) => {
        store.engineStatus = status;
        if (!settingsClosed && store.settingsSection === "network") render();
      });
    if (store.runningVmIds.has(settingsVmId)) {
      void refreshLaunchTimes().then(() => {
        if (!settingsClosed) render();
      });
      void refreshGuestVmRuntimeStatus(settingsVmId).then((changed) => {
        if (changed && !settingsClosed) render();
      });
    }
    store.statusPollInterval = setInterval(pollRunningStatusTick, 2000);
    void refreshDiskService(settingsVmId);
    writableVolumesPollInterval = setInterval(() => {
      void refreshDiskService(settingsVmId);
      if (["storage", "work-disk", "system-disk"].includes(store.settingsSection)) {
        void refreshWritableVolumesAndRender(settingsVmId);
      }
    }, 3000);
    return;
  }

  const inspectorVmId = params.get("inspector");
  if (inspectorVmId) {
    store.selectedVmId = inspectorVmId;
    renderInspectorWindow(
      inspectorVmId,
      store.vms.find((v) => v.id === inspectorVmId)?.name || "this Mac",
    );
    return;
  }

  void listen("printer-job-saved", (event) => {
    if (store.currentView !== "library") return;
    const payload = event.payload as {
      vmId?: string;
      path?: string;
      filename?: string;
      format?: string;
      openedInPreview?: boolean;
    } | null;
    if (!payload?.filename) return;
    const isPdf = payload.format === "pdf";
    const fmt = isPdf ? "PDF" : "PostScript";
    const suffix = payload.openedInPreview ? " (opened in Preview)" : "";
    const filePath = payload.path;
    const filename = payload.filename;
    const vmId = payload.vmId ?? null;
    const actions = buildPrintSavedToastActions({
      format: payload.format ?? "ps",
      filePath,
      canInstallConverter: Boolean(
        store.engineStatus?.ghostscriptInstallerAvailable
          && !store.engineStatus?.ghostscriptAvailable
          && !store.pdfConverterBusy,
      ),
      onOpen: () => {
        if (!filePath) return;
        void invoke("open_printed_file", { path: filePath }).catch((err) =>
          showToast(`Could not open ${filename}: ${errorMessage(err)}`, "error"),
        );
      },
      onReveal: () => {
        if (!filePath) return;
        void invoke("reveal_printed_file", { path: filePath }).catch((err) =>
          showToast(`Could not reveal ${filename} in Finder: ${errorMessage(err)}`, "error"),
        );
      },
      onPrint: () => {
        if (!filePath) return;
        void promptPrintToHostPrinter(filePath, filename, vmId);
      },
      onInstallConverter: () => {
        void runInstallPdfConverter();
      },
    });
    showToast(`Saved ${fmt}: ${filename}${suffix}`, "success", 12000, {
      actions,
      dismissible: Boolean(actions),
    });
  });

  void listen("pdf-converter-changed", () => {
    void invoke<EmulatorStatus>("check_emulator_status")
      .then((status) => {
        store.engineStatus = status;
      })
      .catch(() => {});
  });

  if (store.isAssistantWindow) {
    void listen("unclassic-runtime-changed", () => {
      void invoke<Kit>("unclassic_availability")
        .then((kit) => {
          store.wizardState.kit = kit;
          render();
        })
        .catch(() => {});
    });
  }

  if (!store.isAssistantWindow && params.get("selected")) {
    store.selectedVmId = params.get("selected");
  }
  await loadScreenshots();

  try {
    const status = await invoke<EmulatorStatus>("check_emulator_status");
    store.engineStatus = status;
    if (!status.found) {
      store.emulatorUnavailable = true;
      store.errorBanner = status.detail;
    } else {
      store.emulatorUnavailable = false;
      store.quarantineDetected = await invoke<boolean>("check_quarantine");
    }
  } catch { /* browser preview */ }

  void getCurrentWebview().onDragDropEvent((event) => {
    const type = event.payload.type;
    document.querySelectorAll(".drop-zone").forEach((zone) =>
      zone.classList.toggle("drag-over", type === "enter" || type === "over"));
    if (type === "drop" && event.payload.paths.length) void handleFileDrop(event.payload.paths);
  });

  if (!store.isAssistantWindow) {
    void listen(OPEN_APP_SETTINGS_EVENT, () => {
      void openAppSettingsWindow();
    });
    void listen<{ id?: string }>(OPEN_INSPECTOR_EVENT, (event) => {
      const targetId = event.payload?.id;
      if (targetId) void openInspectorWindow(targetId);
    });
    void listen(OPEN_SHEEP_APPS_EVENT, () => {
      const openCatalog = document.querySelector<HTMLElement>("#catalog-modal");
      if (openCatalog && !store.storageBusy) {
        const appsTab = openCatalog.querySelector<HTMLButtonElement>('[data-library-tab="apps"]');
        appsTab?.click();
        appsTab?.focus();
      } else if (store.storageBusy || document.querySelector(".modal-overlay")) {
        showToast("Finish the current operation or close the open dialog first.", "info");
      } else if (store.selectedVmId && store.currentView === "library") {
        void showCatalogModal(store.selectedVmId, { initialTab: "apps" });
      } else {
        showToast("Select a Mac in the Library to open Sheep Apps.", "info");
      }
    });
  }

  void listen("vm-updated", async (event) => {
    const updatedId = (event.payload as { id?: string })?.id;
    const setup = event.payload as { created?: boolean; setupError?: string; reason?: string; runId?: number };
    if (updatedId && !store.vms.find((vm) => vm.id === updatedId)?.os93_setup && setup.reason === "native-target-confirmed") {
      store.toolsAfterInstall.confirmed(
        updatedId,
        setup.runId,
        () => !!store.storageBusy || !!document.querySelector(".modal-overlay"),
        (run, disc) => {
          store.guestToolsPromptedThisSession.add(updatedId);
          if (disc === "tools") void insertGuestTools(updatedId, run);
          else void changeSoftwareDisc(updatedId, disc, true, undefined, run);
        },
        (disc) => {
          store.guestToolsPromptedThisSession.add(updatedId);
          showToast(
            disc !== "tools"
              ? "Setup timed out. Choose a disc in Mac Settings → Guest Services."
              : "SheepStation Disc setup timed out. Choose Insert SheepStation Disc when you’re ready.",
            "error",
            10000,
          );
        },
      );
    }
    if (setup.created && updatedId) store.revealLibraryMac(updatedId);
    if (setup.setupError) {
      store.errorBanner = setup.setupError;
      store.errorBannerVmId = updatedId || null;
    }
    if (updatedId) store.vmMediaHealth.delete(updatedId);
    else store.vmMediaHealth.clear();
    store.vms = await loadVms();
    if (store.selectedVmId && (!updatedId || updatedId === store.selectedVmId)) {
      await loadVmPrefs(store.selectedVmId);
    }
    if (updatedId) {
      void refreshUpgradeDiscStatus(updatedId);
    } else {
      void refreshAllUpgradeDiscStatuses(store.vms);
    }
    if (updatedId && store.runningVmIds.has(updatedId)) {
      void refreshGuestToolsStatus(updatedId, false);
      void syncSdl3ChromeForVm(updatedId, true);
    }
    render();
  });

  void listen("vm-deleted", (event) => {
    const deletedId = (event.payload as { id?: string })?.id;
    clearUpgradeDiscStatusCache(deletedId);
  });

  void listen<{ id?: string; attached?: boolean }>("transient-disk-changed", (event) => {
    const targetId = event.payload?.id;
    if (!targetId) return;
    if (event.payload?.attached) {
      store.transientDiscAttachedVmIds.add(targetId);
    } else {
      store.transientDiscAttachedVmIds.delete(targetId);
    }
    if (store.runningVmIds.has(targetId)) {
      void refreshGuestToolsStatus(targetId, false);
      void syncSdl3ChromeForVm(targetId, true);
    }
    render();
  });

  void listen("vm-samepid-restarted", async (event) => {
    const payload = event.payload as { id?: string; runId?: number };
    if (payload?.id) {
      store.hangWatches.clear(payload.id);
      store.toolsAfterInstall.clear(payload.id);
      invalidateMachineTypeStatus(payload.id);
      try {
        const runs = await invoke<Record<string, { runId: number }>>("get_vm_launch_times");
        store.sdl3ResizeSessions.restarted(payload, runs[payload.id]?.runId);
      } catch { /* retain fail-closed refusal */ }
    }
    await handleLibrarySamePidRestart(
      payload,
      store.selectedVmId,
      {
        refreshLaunchTimes,
        refreshGuestVmRuntimeStatus,
        refreshShutdownWatch,
        render,
      },
    );
  });

  const jitCacheNoticeShown = new Set<string>();
  void listen("jit-cache-warning", (event) => {
    const id = (event.payload as { id?: string })?.id;
    if (shouldShowJitCacheNotice(jitCacheNoticeShown, id)) showToast(JIT_CACHE_NOTICE, "info", 20000);
  });

  void listen<{ id?: string; launchId?: number }>("vm-process-started", (event) => {
    const { id, launchId } = event.payload ?? {};
    if (id) invalidateMachineTypeStatus(id);
    if (id && typeof launchId === "number") store.sdl3GuestScreens.begin(id);
    if (
      id
      && typeof launchId === "number"
      && vdeLaunchNoticeFor(id).observe({ launchId, detail: null })
      && store.currentView === "library"
      && store.selectedVmId === id
    ) {
      render();
    }
  });

  // Sent once, by the cold start or OS 9.3 setup that gave this Mac its NVRAM device, or by the
  // cold start that could not. It stays long enough to outlast the Mac's own window opening over
  // the Library.
  void listen<NativeNvramAtStart>("native-nvram-at-start", (event) => {
    const { id } = event.payload;
    showToast(nativeNvramStartNotice(event.payload), "info", 60000, {
      actions: [{ label: "Mac Settings", onClick: () => void openMacSettings(id, "pram") }],
      dismissible: true,
    });
  });

  void listen("launch-queue", (event) => {
    const payload = event.payload as { id?: string } & Partial<LaunchQueueState>;
    if (
      payload?.id
      && applyLaunchQueue(
        payload.id,
        { ...payload, waiting: payload.waiting === true },
      )
      && store.currentView === "library"
    ) {
      render();
    }
  });

  void listen<Sdl3ConsoleEventEnvelope>("sdl3-console-event", (event) => {
    void handleSdl3ConsoleEvent(event.payload);
  });

  void listen<{ id?: string; sleeping?: boolean }>("vm-sleep-state", (event) => {
    const targetId = event.payload?.id;
    if (!targetId) return;
    if (event.payload?.sleeping) {
      store.sleepingVmIds.add(targetId);
      store.hangWatches.setSleeping(targetId, true);
    } else {
      store.sleepingVmIds.delete(targetId);
    }
    if (store.currentView === "library") render();
  });

  void listen<{ id?: string }>("vm-snapshots-changed", (event) => {
    const targetId = event.payload?.id;
    if (!targetId) return;
    void refreshSnapshotsForVm(targetId);
    void refreshUpgradeDiscStatus(targetId);
  });

  void listen<{ id?: string }>("sdl3-window-frame-changed", (event) => {
    const targetId = event.payload?.id;
    if (targetId) void captureSdl3WindowFrame(targetId);
  });

  void listen<{ id?: string; menuId?: string }>("sdl3-menu-command", (event) => {
    const { id: targetId, menuId } = event.payload ?? {};
    if (!targetId || !menuId) return;
    void dispatchSdl3MenuCommand(targetId, menuId);
  });

  void listen<{ id?: string }>("vm-screenshot-updated", async (event) => {
    const updatedId = event.payload?.id;
    if (!updatedId) return;
    try {
      const src = await invoke<string | null>("get_vm_screenshot", { id: updatedId });
      if (src) {
        store.vmScreenshots.set(updatedId, src);
        if (store.currentView === "library") render();
      }
    } catch { /* transient file read race */ }
  });

  void listen(VM_DEBUG_ENV_UPDATED_EVENT, (event) => {
    applyDebugEnvUpdate(event.payload as DebugEnvUpdatedPayload);
  });

  void listen<{ vmId?: string }>("mcp-control-changed", async (event) => {
    await refreshMcpControlStatuses();
    const targetId = event.payload?.vmId;
    if (targetId && store.runningVmIds.has(targetId)) {
      void syncSdl3WindowTitleForVm(targetId);
    } else {
      for (const vmId of store.runningVmIds) {
        void syncSdl3WindowTitleForVm(vmId);
      }
    }
    if (store.currentView === "library") render();
  });

  void listen("mcp-consent-changed", () => {
    void drainPendingMcpConsents();
  });

  void listen<HybridPendingApproval>("hybrid-pending-approval", (event) => {
    const pending = event.payload;
    if (!pending || typeof pending.packageDigest !== "string") return;
    if (activeHybridApprovalDigest === pending.packageDigest) return;
    if (isHybridDigestDecided(pending.packageDigest)) return;
    if (store.hybridApprovalQueue.some((p) => p.packageDigest === pending.packageDigest)) return;
    if (store.hybridApprovalQueue.length >= MAX_HYBRID_APPROVAL_QUEUE) return;
    store.hybridApprovalQueue.push(pending);
    void drainHybridApprovalQueue();
  });

  void listen("hybrid-policy-changed", () => {
    if (store.currentView === "app-settings") {
      void refreshHybridAppSettings().then(() => store.requestRender());
    }
  });

  void listen("mcp-settings-changed", async () => {
    await refreshMcpControlStatuses();
    if (store.currentView === "library") render();
  });

  void refreshMcpControlStatuses().then(() => {
    if (store.currentView === "library") render();
  });
  void drainPendingMcpConsents();

  if (!store.isAssistantWindow) {
    for (const id of store.runningVmIds) {
      await openConsoleWindow(id, false);
    }
  }

  document.addEventListener("keydown", (event) => {
    if (event.key !== "Enter" || store.currentView !== "wizard" || event.isComposing) return;
    if (event.metaKey || event.ctrlKey || event.altKey || event.shiftKey) return;
    if (document.querySelector(".modal-overlay, .context-menu")) return;
    const focused = event.target as HTMLElement | null;
    if (focused?.closest("button, a, summary, input, textarea, select, [contenteditable]")) return;
    const primary = document.querySelector<HTMLButtonElement>(".wizard-nav .btn-primary:not([disabled])");
    if (!primary) return;
    event.preventDefault();
    primary.click();
  });

  bindCpuUsageHelp(document);

  document.addEventListener("keydown", (event) => {
    // isComposing: Escape that dismisses an input method's candidate window is not a request to
    // discard the setup (the Enter handler above has the same guard).
    if (event.key !== "Escape" || store.currentView !== "wizard" || event.isComposing) return;
    if (document.querySelector(".modal-overlay, .context-menu")) return;
    event.preventDefault();
    void cancelWizard();
  });

  if (store.isAssistantWindow) {
    await getCurrentWindow().onCloseRequested((event) => {
      if (store.assistantCloseAuthorized) return;
      event.preventDefault();
      void cancelWizard();
    });
    const button = document.createElement("button");
    button.dataset.action = "wizard";
    await handleAction({ target: button } as unknown as Event);
  } else {
    await guardLibraryCloseWhileMacsRun();
    render();
    void offerSoftwareUpdateChanges();
    // Only the Library shows these, and only after its first draw, when the running Macs are known.
    void readMissingSnapshotLists(store.vms);
    void listen("open-paths-available", () => {
      void drainPendingOpenPaths();
    });
    void drainPendingOpenPaths();
    if (await invoke<boolean>("take_pending_app_quit").catch(() => false)) {
      void confirmAndQuitWithRunningMacs();
    }
    const startupCommand = params.get("library-menu");
    if (libraryMenuAction(startupCommand)) {
      params.delete("library-menu");
      const query = params.toString();
      window.history.replaceState(null, "", `index.html${query ? `?${query}` : ""}`);
      dispatchLibraryMenuCommand(startupCommand);
    }
  }

  store.statusPollInterval = setInterval(pollRunningStatusTick, 2000);
  if (!store.isAssistantWindow) {
    if (store.selectedVmId && store.runningVmIds.has(store.selectedVmId)) {
      void pollConsoleDeviceActivity(store.selectedVmId);
    }
    setInterval(() => {
      if (store.currentView !== "library") return;
      if (store.selectedVmId && store.runningVmIds.has(store.selectedVmId)) {
        void pollConsoleDeviceActivity(store.selectedVmId);
      }
      for (const swapVmId of store.pendingOpticalSwapRetryByVm.keys()) {
        if (swapVmId !== store.selectedVmId && store.runningVmIds.has(swapVmId)) {
          void pollConsoleDeviceActivity(swapVmId);
        }
      }
    }, 250);
  }
}

void init();

import { systemDiskLabel } from "../shared/console-resources.ts";
import { OS93_DISC_GUIDANCE, usesOs93SetupCd, canBeginOs93, OS93_STEPS, wantsOs93 } from "../shared/os93-setup.ts";
import { invoke } from "@tauri-apps/api/core";
import { emit, emitTo } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import html2canvas from "html2canvas";
import { openDialog } from "../native-dialog.ts";
import {
  captureSdl3WindowFrame,
  forgetConsoleWindowState,
  loadConsoleWindowState,
  openConsoleWindow,
  pollConsoleDeviceActivity,
  pollSdl3FrontApp,
  requestGuestRestart,
  restoreSdl3WindowFrame,
  saveConsoleWindowState,
  setMacSleep,
  showConsolePowerDecision,
  syncSdl3ChromeForVm,
  syncSdl3WindowTitleForVm,
} from "../sdl3-console/console-controller.ts";
import { normalizeCpuSpeedPct } from "../settings/cpu-speed.ts";
import { loadVmPrefs, getPref, prefsLoadedFor } from "../settings/prefs-cache.ts";
import {
  captureDebugEnvVars,
  getDebugEnvVars,
  migrateLegacyGuestVmStore,
  openMacSettings,
  refreshVmBackups,
  refreshVdeLaunchReport,
} from "../settings-window/mac-settings.ts";
import {
  explainedErrorText,
  explainImportSettingsError,
  explainMediaError,
  explainStartError,
  startErrorBanner,
  startErrorDialog,
} from "../shared/action-errors.ts";
import { askConfirm, askText, renderConfirmActions } from "../shared/ask.ts";
import { errorCode, errorMessage } from "../shared/command-error.ts";
import { copyTextFrom, summaryToast } from "../shared/copy-text.ts";
import { admissionTimeoutView, startCountdown, transportStatusView, type LaunchQueueState } from "../shared/console-status.ts";
import { debugEnvStorageKey } from "../shared/debug-env.ts";
import {
  DEVICE_NAMES,
  deviceMenu,
  deviceMenuMechanism,
  renderDeviceMenuHtml,
  updateConsoleWorkDisk,
  type DeviceKind,
} from "../shared/device-menus.ts";
import { workspaceIcon } from "../shared/workspace-icons.ts";
import { titleFromFileName, volumeNameFor } from "../shared/disc-titles.ts";
import { chooseDropTargetVm } from "../shared/drop-target.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { fileName, formatGiB } from "../shared/format.ts";
import { applyTextIfChanged } from "../shared/front-app.ts";
import { offerGuestToolsAtFinish, offerUpdatesAtFinish, setupDiscChoices, type SetupDisc } from "../shared/guest-tools.ts";
import { renameOfferPlan, renameReport, type NameChange } from "../shared/hfs-names.ts";
import type {
  BackupPlan,
  DiskBackup,
  ExchangeDiskPlan,
  GuestVmRuntimeStatus,
  ImportPlan,
  MediaCaptureStatus,
  RomInfo,
  SnapshotSummary,
  VmProfile,
} from "../shared/ipc-types.ts";
import { invokeIpc } from "../shared/ipc-types.ts";
import { openModal, rememberOpener, wireModalChoice } from "../shared/modal-shell.ts";
import { NATIVE_NVRAM_DUPLICATE_NOTE, NATIVE_NVRAM_RESTORE_NOTE } from "../shared/native-nvram-choice.ts";
import { classifyOpenedPath, dispatchSpecialOpenedPath, type MacPointerOpenResult, type SheepvmImportResult, type SheepvmInspectResult } from "../shared/open-dispatch.ts";
import { setPopupExpanded } from "../shared/opener.ts";
import { pickFile, pickFiles, pickFolder } from "../shared/pick-file.ts";
import { canRestartMac, powerActions } from "../shared/power-actions.ts";
import { releaseChord } from "../shared/release-chord.ts";
import { RunningPoller } from "../shared/running-poll.ts";
import { formatSdl3CpuLabel, parseSdl3CpuPercent } from "../shared/sdl3-console.ts";
import { findActiveSuspendedSnapshot, formatSnapshotActionError, formatSnapshotTimestamp, isSuspendedSnapshot, snapshotDisplayTitle } from "../shared/snapshots.ts";
import { offerCopy, renderOfferActions, runSoftwareUpdateOffers, type OfferAnswer, type ScheduleOffer } from "../shared/software-update-offer.ts";
import { showToast } from "../shared/toast.ts";
import { forgetVolumePlan, handOverPlan } from "../shared/volume-dialogs.ts";
import { workDiskPlan } from "../shared/work-disk-form.ts";
import { disksNotDuplicated, workDiskCreationToast, type VolumeActionResult } from "../shared/writable-volumes.ts";
import { store } from "../state/app-store.ts";
import {
  bringLibraryWindowToFront,
  refreshLaunchTimes,
  showAcknowledgementsModal,
  showHelpWindow,
  withStorageBusy,
} from "../state/ui-helpers.ts";
import { openMacList, validateNewWorldMedia, validateNewWorldSystemDisk } from "../wizard/wizard-actions.ts";
import { showCatalogModal } from "./catalog-modal.ts";
import {
  clearUpgradeDiscStatusCache,
  isValidUpgradeDiscStatus,
  refreshAllUpgradeDiscStatuses,
  refreshUpgradeDiscStatus,
} from "./upgrade-wizard.ts";
import {
  blockedWhenNoEngine,
  refreshShutdownWatch,
  refreshSnapshotsForVm,
} from "./library-view.ts";
import {
  announceVolumeAction,
  confirmForceEject,
  copyFilesOntoVolume,
  detachTransientSheepstationDisc,
  guestToolsReadinessFor,
  insertGuestTools,
  invalidateMachineCapabilityStatus,
  invalidateMachineTypeStatus,
  notifyIfUnclassicOpticalBlocked,
  refreshGuestToolsStatus,
  refreshHostMediaDevices,
  refreshMediaCaptureStatus,
  refreshWritableVolumes,
  resolveWritablePersistenceForAttach,
  showForgetVolumeModal,
  showHandOverModal,
  showRenameModal,
  showShortenNamesModal,
  showWorkDiskModal,
  stageAndInsert,
  volumeLabelFor,
  workDiskStatusText,
  workDiskVolume,
  writableVolumesFor,
} from "./media-modals.ts";

function shortLabelHash(id: string): string {
  let hash = 0x811c9dc5;
  for (let i = 0; i < id.length; i++) {
    hash ^= id.charCodeAt(i);
    hash = Math.imul(hash, 0x01000193);
  }
  return (hash >>> 0).toString(16).padStart(8, "0");
}

export async function loadVms(): Promise<VmProfile[]> {
  try {
    let profiles = await invoke<VmProfile[]>("list_vms");
    if (await migrateLegacyGuestVmStore(profiles)) profiles = await invoke<VmProfile[]>("list_vms");
    store.libraryLoadError = profiles.length === 0
      ? (await invoke<string | null>("library_load_error"))
      : null;
    if (!store.isInspectorWindow && !store.isSettingsWindow && !store.isAssistantWindow && store.currentView === "library" && Array.isArray(profiles)) {
      void refreshAllUpgradeDiscStatuses(profiles);
    }
    return profiles;
  } catch (err) {
    store.libraryLoadError = `Your Macs could not be read: ${errorMessage(err)}`;
    return [];
  }
}

export async function queryRunning(): Promise<Set<string> | null> {
  try {
    const ids = await invoke<string[]>("get_running_vms");
    await refreshLaunchTimes();
    return new Set(ids);
  } catch {
    return null;
  }
}

export async function checkRunning(): Promise<Set<string>> {
  return (await queryRunning()) ?? new Set(store.runningVmIds);
}

export async function refreshGuestVmRuntimeStatus(vmId: string): Promise<boolean> {
  try {
    const epoch = store.guestVmRuntimeStatusByVm.requestEpoch(vmId);
    const before = JSON.stringify(store.guestVmRuntimeStatusByVm.value(vmId) ?? null);
    const status = await invoke<GuestVmRuntimeStatus | null>("get_guest_vm_runtime_status", { id: vmId });
    if (!store.guestVmRuntimeStatusByVm.apply(vmId, epoch, status)) return false;
    return before !== JSON.stringify(store.guestVmRuntimeStatusByVm.value(vmId) ?? null);
  } catch {
    return false;
  }
}

/** Macs whose screen is being saved right now. */
const screenshotsInFlight = new Set<string>();

export async function restoreSnapshotAndMarkRunning(
  id: string,
  snapshotId: string,
  busyLabel: string,
  successToast: string,
): Promise<void> {
  const resyncRtc = store.snapshotResyncRtcByVm.get(id) ?? false;
  store.snapshotBusyByVm.set(id, busyLabel);
  store.requestRender();
  try {
    await invoke("restore_vm_snapshot", {
      id,
      snapshotId,
      resyncRtc,
      macOverride: null,
      cloneDisks: true,
    });
    store.vms = await loadVms();
    await emit("vm-updated", { id });
    store.guestVmRuntimeStatusByVm.clear(id);
    store.runningVmIds.add(id);
    store.vmLaunchTimestamps.set(id, Date.now());
    await emit("vm-running-state", { id, running: true });
    store.emulatorUnavailable = false;
    store.errorBanner = null;
    store.errorBannerVmId = null;
    await refreshSnapshotsForVm(id, false);
    const restoredVm = store.vms.find((vm) => vm.id === id);
    store.mediaCaptureByVm.set(id, {
      mic_enabled: Boolean(restoredVm?.microphone_enabled),
      mic_active: false,
      mic_device: restoredVm?.microphone_device ?? "",
      camera_enabled: Boolean(restoredVm?.camera_enabled),
      camera_active: false,
      camera_device: restoredVm?.camera_device ?? "",
    });
    void refreshGuestToolsStatus(id, false);
    void syncSdl3ChromeForVm(id, true);
    void restoreSdl3WindowFrame(id);
    void refreshWritableVolumes(id);
    void refreshMediaCaptureStatus(id);
    void pollConsoleDeviceActivity(id);
    showToast(successToast, "success", 4000);
  } finally {
    store.snapshotBusyByVm.delete(id);
  }
}

/**
 * Ask before a restore throws away work. Resuming the suspended session loses nothing while the
 * disks are as it left them; adding files, restoring a disk backup or going back to another
 * snapshot in between changes them. If that cannot be determined, ask.
 */
async function confirmRestore(id: string, snapshot: SnapshotSummary, opener?: HTMLElement): Promise<boolean> {
  const time = `<strong>${escapeHtml(formatSnapshotTimestamp(snapshot.createdUnixMs))}</strong>`;
  if (isSuspendedSnapshot(snapshot)) {
    const changed = await invoke<boolean>("snapshot_disks_changed", { id, snapshotId: snapshot.id })
      .catch(() => true);
    if (!changed) return true;
    await bringLibraryWindowToFront().catch(() => {});
    return askConfirm({
      id: "resume-changed-confirm",
      title: "Resume and Lose Newer Changes?",
      confirmLabel: "Resume Anyway",
      destructive: true,
      opener,
      busy: () => store.storageBusy,
      body: `<p>This Mac's disks have changed since it was suspended at ${time}. Resuming puts the disks back to how they were then. Anything done to them since, such as saving files or restoring a disk backup, is undone and cannot be recovered.</p>
        <p class="ss-text-muted">To keep the newer changes instead, choose Cancel, then delete the <strong>Suspended</strong> snapshot. This Mac then starts up normally, without the apps and documents that were open when you suspended it.</p>`,
    });
  }
  return askConfirm({
    id: "restore-snapshot-confirm",
    title: "Go Back to This Snapshot?",
    confirmLabel: "Restore Snapshot",
    destructive: true,
    opener,
    busy: () => store.storageBusy,
    body: `<p>This Mac returns to exactly how it was at ${time}. Anything saved or changed on its disks since then is lost and cannot be recovered.</p>
      <p class="ss-text-muted">To keep the current state too, choose Cancel, then <strong>Duplicate</strong> this Mac first.</p>`,
  });
}

export async function startMac(id: string, insertAfterInstall?: SetupDisc): Promise<void> {
  if (id) store.admissionTimeoutByVm.delete(id);
  if (id && !store.pendingStarts.has(id) && !store.snapshotBusyByVm.has(id)) {
    store.pendingStarts.add(id);
    let resumingSuspended = false;
    try {
      if (!store.snapshotsLoadedForVm.has(id)) {
        await refreshSnapshotsForVm(id, false);
      }
      const suspended = findActiveSuspendedSnapshot(store.snapshotsByVm.get(id) ?? []);
      if (suspended) {
        if (!(await confirmRestore(id, suspended))) return;
        resumingSuspended = true;
        await restoreSnapshotAndMarkRunning(
          id,
          suspended.id,
          "Resuming Mac…",
          "Mac resumed from suspended state.",
        );
        store.requestRender();
        return;
      }
      store.vms = await loadVms();
      if (!store.vms.find((item) => item.id === id)) throw new Error("This Mac is no longer available.");
      const launchEnvVars = { ...getDebugEnvVars(id) };
      // The WebView acceptance build may leave an observation directory in
      // local storage. Production IPC rejects that test-only override.
      if (import.meta.env.VITE_SILICONSHEEP_UI_TEST !== "1") {
        delete launchEnvVars.NS_UI_DUMP_DIR;
      }
      if (store.vms.find((vm) => vm.id === id)?.machine_target === "newworld") {
        delete launchEnvVars.NS_JIT_DIAG_LOG;
      }
      const envVars = Object.keys(launchEnvVars).length > 0 ? launchEnvVars : null;
      if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1" && store.uiTestLaunchFailuresRemaining > 0) {
        store.uiTestLaunchFailuresRemaining -= 1;
        await Promise.resolve();
        throw new Error("Injected asynchronous launch failure (UI acceptance)");
      }
      const selected = store.vms.find((vm) => vm.id === id);
      if (
        !insertAfterInstall
        && selected?.unclassic?.enabled
        && selected.newworld_boot_role === "installed"
        && (selected.exchange_disk || selected.runtime_optical_media)
      ) {
        showToast(
          "Attached media uses the second disk slot, so the UnClassic volume is not mounted at startup. Shortcuts copied onto your Mac startup disk still launch UnClassic normally.",
          "info",
          9000,
        );
      }
      const runId = await invoke<number>("launch_vm", {
        id,
        envVars,
        skipUnclassicDisk: Boolean(insertAfterInstall),
      });
      if (insertAfterInstall) store.toolsAfterInstall.arm(id, runId, insertAfterInstall);
      store.vms = await loadVms();
      await emit("vm-updated", { id });
      store.guestVmRuntimeStatusByVm.clear(id);
      store.runningVmIds.add(id);
      store.sdl3SeamlessByVm.set(id, Boolean(store.vms.find((vm) => vm.id === id)?.seamless));
      const launchedVm = store.vms.find((vm) => vm.id === id);
      store.mediaCaptureByVm.set(id, {
        mic_enabled: Boolean(launchedVm?.microphone_enabled),
        mic_active: false,
        mic_device: launchedVm?.microphone_device ?? "",
        camera_enabled: Boolean(launchedVm?.camera_enabled),
        camera_active: false,
        camera_device: launchedVm?.camera_device ?? "",
      });
      await refreshLaunchTimes();
      await emit("vm-running-state", { id, running: true });
      store.emulatorUnavailable = false;
      store.errorBanner = null;
      store.errorBannerVmId = null;
      void refreshGuestToolsStatus(id, false);
      void syncSdl3ChromeForVm(id, true);
      void restoreSdl3WindowFrame(id);
      void refreshWritableVolumes(id).then(() => {
        if (store.runningVmIds.has(id)) void syncSdl3ChromeForVm(id);
      });
      void refreshMediaCaptureStatus(id);
      void pollConsoleDeviceActivity(id);
      const hotkeyPref = prefsLoadedFor() === id
        ? getPref("hotkey")
        : await invoke<{ key: string; value: string }[]>("get_vm_prefs", { id })
            .then((entries) => entries.find((entry) => entry.key === "hotkey")?.value ?? "")
            .catch(() => "");
      showToast(
        `This Mac is starting. Click inside its display to use the mouse and keyboard; press ${releaseChord(hotkeyPref)} to give them back.`,
        "info",
        8000,
      );
      store.requestRender();
    } catch (err) {
      store.selectedVmId = id;
      store.emulatorUnavailable = errorCode(err) === "emulator_unavailable"
        || errorMessage(err).includes("SheepShaver binary");
      const explained = explainStartError(
        resumingSuspended ? formatSnapshotActionError("restore", err) : err,
      );
      store.errorBanner = startErrorBanner(
        resumingSuspended ? "This Mac could not resume." : "This Mac could not start.",
        explained,
      );
      store.errorBannerVmId = id;
      store.vmMediaHealth.delete(id);
      store.pendingFocusSelector = "#launch-recovery";
      showToast(
        startErrorDialog(
          resumingSuspended ? "Resume failed." : "Start failed.",
          explained,
          store.currentView !== "library",
        ),
        "error",
        15000,
      );
      store.requestRender();
    } finally {
      store.pendingStarts.delete(id);
    }
  }
}

export function updateLibraryAdmissionCountdown(): void {
  if (store.currentView !== "library" || !store.selectedVmId) return;
  const queue = store.launchQueueByVm.get(store.selectedVmId);
  const callout = document.querySelector<HTMLElement>("[data-sdl3-admission-callout]");
  if (!queue?.waiting || !callout) return;
  const view = transportStatusView("connecting", queue);
  applyTextIfChanged(callout.querySelector<HTMLElement>("strong"), view.heading);
  applyTextIfChanged(callout.querySelector<HTMLElement>("p"), view.copy);
}

export function syncAdmissionCountdown(): void {
  const queue = store.selectedVmId && store.currentView === "library" && store.runningVmIds.has(store.selectedVmId)
    ? store.launchQueueByVm.get(store.selectedVmId)
    : undefined;
  const counting = Boolean(queue?.waiting && queue.boundS);
  if (counting && !store.stopAdmissionCountdown) {
    store.stopAdmissionCountdown = startCountdown(() => {
      updateLibraryAdmissionCountdown();
    });
  } else if (!counting && store.stopAdmissionCountdown) {
    store.stopAdmissionCountdown();
    store.stopAdmissionCountdown = null;
  }
}

export function applyLaunchQueue(vmId: string, queue: LaunchQueueState | null | undefined): boolean {
  const before = JSON.stringify(store.launchQueueByVm.get(vmId) ?? null);
  if (queue?.waiting) {
    store.launchQueueByVm.set(vmId, {
      waiting: true,
      purpose: queue.purpose ?? null,
      reason: queue.reason ?? null,
      boundS: queue.boundS ?? null,
      max: queue.max ?? null,
      waitingSinceMs: queue.waitingSinceMs ?? null,
    });
  } else {
    store.launchQueueByVm.delete(vmId);
  }
  const changed = before !== JSON.stringify(store.launchQueueByVm.get(vmId) ?? null);
  if (changed && store.selectedVmId === vmId) {
    syncAdmissionCountdown();
  }
  return changed;
}

export async function loadScreenshots(): Promise<void> {
  for (const vm of store.vms) {
    try {
      const src = await invoke<string | null>("get_vm_screenshot", { id: vm.id });
      if (src) {
        store.vmScreenshots.set(vm.id, src);
      }
    } catch {
      // No screenshot available.
    }
  }
}

export async function noteAdmissionTimeout(id: string): Promise<void> {
  const refused = await invoke<LaunchQueueState | null>("get_launch_admission_timeout", { id }).catch(() => null);
  if (!refused) {
    store.admissionTimeoutByVm.delete(id);
    return;
  }
  store.admissionTimeoutByVm.set(id, refused);
  if (store.isSettingsWindow) return;
  const name = store.vms.find((vm) => vm.id === id)?.name ?? "This Mac";
  const view = admissionTimeoutView(name, refused);
  store.errorBanner = `${view.heading}. ${view.copy}`;
  store.errorBannerVmId = id;
}

export const runningPoller = new RunningPoller({
  query: queryRunning,
  current: () => store.runningVmIds,
  effects: {
    started: (id) => {
      store.admissionTimeoutByVm.delete(id);
    },
    stopped: async (id) => {
      store.toolsAfterInstall.clear(id);
      await noteAdmissionTimeout(id);
      store.guestVmRuntimeStatusByVm.clear(id);
      store.launchQueueByVm.delete(id);
      store.shutdownStalls.clear(id);
      store.hangWatches.clear(id);
      store.consoleFrontAppByVm.delete(id);
      store.sdl3HostAudioQuietByVm.delete(id);
      store.sdl3FullscreenByVm.delete(id);
      store.sdl3SeamlessByVm.delete(id);
      store.mediaCaptureByVm.delete(id);
      store.sdl3ResolutionLocked.delete(id);
      store.sdl3MouseGrabbedByVm.delete(id);
      store.sdl3CpuPctByVm.delete(id);
      store.sdl3LastChromeJsonByVm.delete(id);
      store.sdl3WindowTitleByVm.delete(id);
      store.sdl3RestoredFrameVms.delete(id);
      store.sdl3ResizeSessions.clear(id);
      store.sdl3ResizeStateByVm.delete(id);
      store.sdl3GuestScreens.clear(id);
      store.sdl3FrontAppInFlight.delete(id);
      store.sleepingVmIds.delete(id);
      store.unclassicDiskAttachedVmIds.delete(id);
      store.transientDiscAttachedVmIds.delete(id);
      store.consoleActivityLastByVm.delete(id);
      store.consoleActivityPollBusy.delete(id);
      for (const kind of ["system", "exchange", "optical"] as const) {
        store.consoleDeviceActivitySnapshot.delete(`${id}:${kind}`);
        store.consoleActivityHoldUntil.delete(`${id}:${kind}`);
      }
      store.vdeLaunchNoticesByVm.delete(id);
      invalidateMachineTypeStatus(id);
      invalidateMachineCapabilityStatus(id);
      store.vmMediaHealth.delete(id);
      store.vms = await loadVms();
      await refreshUpgradeDiscStatus(id);
      if (store.selectedVmId === id) {
        syncAdmissionCountdown();
      }
      if (!store.isSettingsWindow) await emit("vm-running-state", { id, running: false });
    },
    changed: async (next) => {
      const startedIds = [...next].filter((id) => !store.runningVmIds.has(id));
      store.runningVmIds = next;
      for (const id of startedIds) {
        invalidateMachineTypeStatus(id);
        invalidateMachineCapabilityStatus(id);
        void refreshMediaCaptureStatus(id);
        void refreshUpgradeDiscStatus(id);
      }
      if (store.runningVmIds.size === 0) {
        store.vms = await loadVms();
        await loadScreenshots();
      }
      if (store.currentView === "library" || store.currentView === "settings") store.requestRender();
    },
  },
});

export async function pollRunningStatus(): Promise<void> {
  const polled = await runningPoller.poll();
  const newRunning = polled?.running ?? new Set(store.runningVmIds);
  const changed = polled?.changed ?? false;

  const statusVmId = store.selectedVmId;
  if (statusVmId && newRunning.has(statusVmId)) {
    const statusChanged = await refreshGuestVmRuntimeStatus(statusVmId);
    const stallChanged = await refreshShutdownWatch(statusVmId);
    if (store.selectedVmId === statusVmId && (statusChanged || stallChanged)) {
      if (store.currentView === "library" || store.currentView === "settings") {
        store.requestRender();
      }
    }
    void refreshMediaCaptureStatus(statusVmId);
  }

  if (store.selectedVmId && (changed || ++store.writableVolumesCounter >= 3)) {
    store.writableVolumesCounter = 0;
    const vmId = store.selectedVmId;
    const before = JSON.stringify(writableVolumesFor(vmId));
    await refreshWritableVolumes(vmId);
    if (store.selectedVmId === vmId && JSON.stringify(writableVolumesFor(vmId)) !== before) {
      const vm = store.vms.find((candidate) => candidate.id === vmId);
      if (store.currentView === "library" && vm && store.runningVmIds.has(vmId) && document.querySelector(".sdl3-running-panel")) {
        updateConsoleWorkDisk(document, workDiskStatusText(vm, true), () => {
          const menu = store.openWorkDiskMenu;
          if (menu?.vmId === vmId && !menu.refresh(menu.html())) store.openWorkDiskMenu = null;
        }, () => void store.hooks.syncMacMenu());
      } else {
        store.requestRender();
      }
    }
  }

  if (store.isSettingsWindow) return;

  let sdl3LibraryNeedsRender = false;
  for (const id of newRunning) {
    void restoreSdl3WindowFrame(id);
    const vm = store.vms.find((candidate) => candidate.id === id);
    if (vm) void pollSdl3FrontApp(vm);
    try {
      const statsRaw = await invoke<string>("rpc_get_stats", { id });
      const cpuPct = parseSdl3CpuPercent(statsRaw);
      if (cpuPct != null && store.sdl3CpuPctByVm.get(id) !== cpuPct) {
        store.sdl3CpuPctByVm.set(id, cpuPct);
        if (store.currentView === "library" && store.selectedVmId === id) {
          const cpuEl = document.querySelector<HTMLElement>(".sdl3-running-panel [data-sdl3-cpu]");
          if (cpuEl) applyTextIfChanged(cpuEl, formatSdl3CpuLabel(cpuPct));
          else sdl3LibraryNeedsRender = true;
        }
      }
    } catch {
      // RPC server may still be warming up or closing.
    }
    void syncSdl3ChromeForVm(id);
  }
  if (sdl3LibraryNeedsRender) {
    store.requestRender();
  }
  if (store.selectedVmId && newRunning.has(store.selectedVmId)) {
    void refreshVdeLaunchReport(store.selectedVmId);
    const selectedSdl3Id = store.selectedVmId;
    await invoke<LaunchQueueState | null>("get_launch_queue_state", { id: selectedSdl3Id })
      .then((queue) => {
        if (applyLaunchQueue(selectedSdl3Id, queue) && store.currentView === "library") {
          store.requestRender();
        }
      })
      .catch(() => false);
  }

  if (store.runningVmIds.size > 0 && !store.screenshotInProgress && ++store.screenshotCounter >= 5) {
    store.screenshotCounter = 0;
    store.screenshotInProgress = true;
    for (const id of store.runningVmIds) {
      try {
        const src = await invoke<string | null>("get_vm_screenshot", { id });
        if (src) store.vmScreenshots.set(id, src);
      } catch {
        /* the guest display may not have painted a frame yet */
      }
    }
    store.screenshotInProgress = false;
    if (store.currentView === "library") store.requestRender();
  }
}

export function openContextMenu(
  options: {
    x: number;
    y: number;
    label: string;
    html: string;
    alignRight?: boolean;
    vmId?: string;
    opener?: HTMLElement | null;
  },
  onAction: (ev: Event) => void,
): (html: string) => boolean {
  const returnFocus = rememberOpener(options.opener);
  store.closeActiveContextMenu?.(false);
  document.getElementById("context-menu")?.remove();
  store.openWorkDiskMenu = null;

  const menu = document.createElement("div");
  menu.id = "context-menu";
  menu.className = "context-menu";
  if (options.vmId) menu.dataset.vmId = options.vmId;
  menu.setAttribute("role", "menu");
  menu.setAttribute("aria-label", options.label);
  document.body.appendChild(menu);

  const positionMenu = () => {
    const bounds = menu.getBoundingClientRect();
    const left = options.alignRight ? options.x - bounds.width : options.x;
    menu.style.left = `${Math.max(8, Math.min(left, window.innerWidth - bounds.width - 8))}px`;
    menu.style.top = `${Math.max(8, Math.min(options.y, window.innerHeight - bounds.height - 8))}px`;
  };

  let closed = false;
  let armDismissTimer: ReturnType<typeof setTimeout> | null = null;
  const dismiss = (ev: Event) => {
    if (!menu.contains(ev.target as Node)) closeMenu(false);
  };
  const dismissOnEscape = (ev: KeyboardEvent) => {
    if (ev.key === "Escape") closeMenu(true);
  };
  const closeMenu = (restoreFocus: boolean) => {
    if (closed) return;
    closed = true;
    if (armDismissTimer !== null) {
      clearTimeout(armDismissTimer);
      armDismissTimer = null;
    }
    menu.remove();
    if (store.openWorkDiskMenu?.refresh === refresh) store.openWorkDiskMenu = null;
    document.removeEventListener("click", dismiss);
    document.removeEventListener("keydown", dismissOnEscape);
    if (store.closeActiveContextMenu === closeMenu) store.closeActiveContextMenu = null;
    const trigger = returnFocus.find();
    setPopupExpanded(trigger, false);
    if (restoreFocus) trigger?.focus();
  };
  store.closeActiveContextMenu = closeMenu;

  let items: HTMLElement[] = [];
  let menuHtml: string | undefined;
  const refresh = (html: string): boolean => {
    if (!menu.isConnected || (menuHtml !== undefined && returnFocus.opener && !returnFocus.opener.isConnected)) {
      return false;
    }
    if (html === menuHtml) return true;
    const active = document.activeElement as HTMLElement | null;
    const menuHadFocus = menu.contains(active);
    const action = menuHadFocus ? active?.dataset.action : undefined;
    menu.innerHTML = html;
    menuHtml = html;

    items = Array.from(menu.querySelectorAll<HTMLElement>("[data-action]:not([disabled])"));
    for (const btn of items) {
      if (!btn.getAttribute("role")?.startsWith("menuitem")) btn.setAttribute("role", "menuitem");
      btn.addEventListener("click", (ev) => {
        closeMenu(true);
        onAction(ev);
      });
    }
    for (const row of menu.querySelectorAll<HTMLElement>("[data-menu-explanation]")) {
      row.setAttribute("role", "menuitem");
      row.setAttribute("aria-disabled", "true");
    }
    positionMenu();
    if (menuHadFocus) (items.find((item) => item.dataset.action === action) ?? items[0])?.focus();
    return true;
  };
  refresh(options.html);
  menu.addEventListener("keydown", (ev) => {
    const current = items.indexOf(document.activeElement as HTMLElement);
    if (ev.key === "Tab") {
      closeMenu(true);
      return;
    }
    let next = current;
    if (ev.key === "ArrowDown") next = (current + 1) % items.length;
    else if (ev.key === "ArrowUp") next = (current - 1 + items.length) % items.length;
    else if (ev.key === "Home") next = 0;
    else if (ev.key === "End") next = items.length - 1;
    else return;
    ev.preventDefault();
    items[next]?.focus();
  });
  document.addEventListener("keydown", dismissOnEscape);
  armDismissTimer = setTimeout(() => {
    armDismissTimer = null;
    if (!closed) document.addEventListener("click", dismiss);
  }, 0);
  setPopupExpanded(returnFocus.opener, true);
  items[0]?.focus();
  return refresh;
}

export function showDeviceMenu(
  kind: DeviceKind,
  vmId: string,
  trigger: HTMLElement,
  onAction: (ev: Event) => void,
): void {
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const html = () => {
    const status = writableVolumesFor(vmId);
    const view = {
      running: store.runningVmIds.has(vmId),
      hasWorkDisk: status?.hasWorkDisk ?? false,
      workDiskOnTheMac: Boolean(workDiskVolume(vmId)?.present),
      writableVolumesSupported: status?.supported ?? true,
      unclassicDiskAttached: store.runningVmIds.has(vmId) && store.unclassicDiskAttachedVmIds.has(vmId),
      transientDiscAttached: store.runningVmIds.has(vmId) && store.transientDiscAttachedVmIds.has(vmId),
      guestTools: guestToolsReadinessFor(vm),
    };
    return renderDeviceMenuHtml(deviceMenu(kind, vm, view), deviceMenuMechanism(kind, vm, view), vmId);
  };
  if (kind === "optical" && !store.guestToolsStatusByVm.has(vmId)) void refreshGuestToolsStatus(vmId, false);

  const rect = trigger.getBoundingClientRect();
  const refresh = openContextMenu(
    {
      x: rect.left,
      y: rect.top,
      label: `${DEVICE_NAMES[kind]} for ${vm.name}`,
      html: html(),
      vmId,
      opener: trigger,
    },
    onAction,
  );
  if (kind === "work-disk") store.openWorkDiskMenu = { vmId, html, refresh };
}

export function isEligibleFaithful922ForCloneUpgrade(vm: VmProfile): boolean {
  return !vm.disposable
    && vm.machine_target === "newworld"
    && vm.storage_topology === "native-separate-v1"
    && vm.newworld_boot_role === "installed"
    && vm.system_architecture !== "newclassic"
    && (!vm.os_target || vm.os_target === "macos922")
    && (!vm.os_version || vm.os_version === "Mac OS 9.2.2")
    && vm.machine_capability !== "enhanced";
}

export function showVmActionsMenu(
  x: number,
  y: number,
  vmId: string,
  vmName: string,
  includePower = true,
  alignRight = false,
  opener: HTMLElement | null | undefined,
  onAction: (ev: Event) => void,
): void {
  const returnFocus = rememberOpener(opener);
  const existing = document.getElementById("context-menu");
  if (existing) {
    const isSameTrigger =
      returnFocus.opener?.dataset.action === "vm-actions" && existing.dataset.vmId === vmId;
    if (store.closeActiveContextMenu) store.closeActiveContextMenu(false);
    else existing.remove();
    if (isSameTrigger) return;
  }

  const isRunning = store.runningVmIds.has(vmId);
  const isStarting = store.pendingStarts.has(vmId);
  const vmForMenu = store.vms.find((vm) => vm.id === vmId);
  const hasUnresolvedVolumeOwnership = Boolean(
    vmForMenu?.writable_volumes?.some(
      (volume) => volume.handover_dir || volume.retained_handover_dir,
    ),
  );
  const canMarkInstalled =
    !isRunning
    && !vmForMenu?.os93_setup
    && ((vmForMenu?.storage_topology === "native-separate-v1"
      && vmForMenu.newworld_boot_role === "installer")
      || (vmForMenu?.installed_partition != null
        && vmForMenu.active_boot_partition !== vmForMenu.installed_partition));
  const canCloneUpgrade = Boolean(vmForMenu && isEligibleFaithful922ForCloneUpgrade(vmForMenu));
  const hasSuspendedSnapshot = Boolean(findActiveSuspendedSnapshot(store.snapshotsByVm.get(vmId) ?? []));
  setPopupExpanded(returnFocus.opener, true);
  const menu = document.createElement("div");
  menu.id = "context-menu";
  menu.className = "context-menu";
  menu.dataset.vmId = vmId;
  menu.setAttribute("role", "menu");
  menu.setAttribute("aria-label", `Actions for ${vmName}`);
  const powerItems = (vmForMenu ? powerActions(vmForMenu, isRunning, store.sleepingVmIds.has(vmId)) : [])
    .map((power) => `<button class="context-menu__item${power.danger ? " context-menu__item--danger" : ""}" data-action="${power.action}" data-id="${escapeAttr(vmId)}"${power.danger ? ' title="Terminates the emulator immediately. Unsaved work is lost."' : ""}>${workspaceIcon("power", 16)} ${escapeHtml(power.label)}</button>`)
    .join("");
  menu.innerHTML = `
    ${includePower && isRunning
      ? `<button class="context-menu__item" data-action="show-vm" data-id="${escapeAttr(vmId)}">${workspaceIcon("display", 16)} Open Mac</button>
         ${powerItems}`
      : includePower
        ? `<button class="context-menu__item" data-action="launch" data-id="${escapeAttr(vmId)}"${blockedWhenNoEngine()}>${workspaceIcon("power", 16)} Start</button>`
        : ""
    }
    ${!includePower && isRunning ? `${powerItems}<div class="context-menu__sep"></div>` : ""}
    ${includePower ? `<button class="context-menu__item" data-action="settings" data-id="${escapeAttr(vmId)}">${workspaceIcon("settings", 16)} Mac Settings…</button>
      <div class="context-menu__sep"></div>` : ""}
    ${canMarkInstalled
      ? `<button class="context-menu__item" data-action="mark-installed" data-id="${escapeAttr(vmId)}" title="${vmForMenu?.storage_topology === "native-separate-v1" ? "Start this Mac from the disk Mac OS was installed on. The installer stays available for repair." : "Back up this Mac's disk, then start from the installed system next time."}">${workspaceIcon("check", 16)} Finish Installation…</button>
         <div class="context-menu__sep"></div>`
      : ""}
    <button class="context-menu__item" data-action="rename" data-id="${escapeAttr(vmId)}">${workspaceIcon("rename", 16)} Rename…</button>
    <button class="context-menu__item" data-action="duplicate" data-id="${escapeAttr(vmId)}" data-name="${escapeAttr(vmName)}">${workspaceIcon("duplicate", 16)} Duplicate</button>
    ${canCloneUpgrade ? `<button class="context-menu__item" data-action="clone-and-upgrade" data-id="${escapeAttr(vmId)}" data-name="${escapeAttr(vmName)}" ${isRunning || isStarting || hasSuspendedSnapshot ? "disabled" : ""} title="${isRunning ? "Shut down this Mac before cloning and upgrading it to OS 9.3." : isStarting ? "Wait for startup to finish before cloning and upgrading this Mac to OS 9.3." : hasSuspendedSnapshot ? "Resume and shut down this Mac, or delete its Suspended snapshot, before cloning and upgrading." : "Create an Enhanced copy ready for CD-based OS 9.3 setup while keeping this Mac untouched as a backup."}">${workspaceIcon("duplicate", 16)} Create Enhanced Copy for OS 9.3 Setup…</button>` : ""}
    <button class="context-menu__item" data-action="create-spare" data-id="${escapeAttr(vmId)}" data-name="${escapeAttr(vmName)}" ${isRunning ? "disabled" : ""} title="${isRunning ? "Shut down this Mac before creating a Spare Mac." : "Create a disposable cold-boot copy with camera, microphone, networking, clipboard, shared folders, and automation disabled."}">${workspaceIcon("duplicate", 16)} New Spare Mac…</button>
    <button class="context-menu__item" data-action="reveal" data-id="${escapeAttr(vmId)}">${workspaceIcon("shared-folder", 16)} Show Files</button>
    <div class="context-menu__sep"></div>
    ${store.developerToolsEnabled ? `<button class="context-menu__item" data-action="open-inspector" data-id="${escapeAttr(vmId)}">${workspaceIcon("activity", 16)} Inspector</button>` : ""}
    <button class="context-menu__item" data-action="bug-report" data-id="${escapeAttr(vmId)}">${workspaceIcon("bug", 16)} Create Bug Report…</button>
    <button class="context-menu__item" data-action="copy-bug-summary" data-id="${escapeAttr(vmId)}" title="Copies the app, macOS and Mac details an issue needs. No file paths, logs or pictures.">${workspaceIcon("bug", 16)} Copy Summary</button>
    <div class="context-menu__sep"></div>
    <button class="context-menu__item context-menu__item--danger" data-action="delete" data-id="${escapeAttr(vmId)}" ${hasUnresolvedVolumeOwnership ? "disabled" : ""} title="${hasUnresolvedVolumeOwnership ? "Put back every handed-over volume, then retry or explicitly discard every saved host change before deleting this Mac." : vmForMenu?.disposable ? "Discards this disposable Spare Mac and the files it owns. The original Mac is untouched." : "Deletes this Mac and the disks it owns. Disk images attached from elsewhere are not deleted."}">${workspaceIcon("trash", 16)} ${vmForMenu?.disposable ? "Discard Spare Mac…" : "Delete"}</button>
  `;
  document.body.appendChild(menu);

  const bounds = menu.getBoundingClientRect();
  const left = alignRight ? x - bounds.width : x;
  menu.style.left = `${Math.max(8, Math.min(left, window.innerWidth - bounds.width - 8))}px`;
  menu.style.top = `${Math.max(8, Math.min(y, window.innerHeight - bounds.height - 8))}px`;

  let closed = false;
  let armDismissTimer: ReturnType<typeof setTimeout> | null = null;
  const dismiss = (ev: Event) => {
    if (!menu.contains(ev.target as Node)) closeMenu(false);
  };
  const dismissOnEscape = (ev: KeyboardEvent) => {
    if (ev.key === "Escape") closeMenu(true);
  };
  const closeMenu = (restoreFocus: boolean) => {
    if (closed) return;
    closed = true;
    if (armDismissTimer !== null) {
      clearTimeout(armDismissTimer);
      armDismissTimer = null;
    }
    menu.remove();
    document.removeEventListener("click", dismiss);
    document.removeEventListener("keydown", dismissOnEscape);
    const trigger = returnFocus.find();
    setPopupExpanded(trigger, false);
    if (restoreFocus) trigger?.focus();
    if (store.closeActiveContextMenu === closeMenu) store.closeActiveContextMenu = null;
  };
  store.closeActiveContextMenu = closeMenu;
  const menuItems = Array.from(menu.querySelectorAll<HTMLElement>("[data-action]"));
  menuItems.forEach((btn) => {
    btn.setAttribute("role", "menuitem");
    btn.addEventListener("click", (ev) => {
      closeMenu(true);
      onAction(ev);
    });
  });
  menu.addEventListener("keydown", (ev) => {
    const current = menuItems.indexOf(document.activeElement as HTMLElement);
    if (ev.key === "Tab") {
      closeMenu(true);
      return;
    }
    let next = current;
    if (ev.key === "ArrowDown") next = (current + 1) % menuItems.length;
    else if (ev.key === "ArrowUp") next = (current - 1 + menuItems.length) % menuItems.length;
    else if (ev.key === "Home") next = 0;
    else if (ev.key === "End") next = menuItems.length - 1;
    else return;
    ev.preventDefault();
    menuItems[next]?.focus();
  });
  document.addEventListener("keydown", dismissOnEscape);
  armDismissTimer = setTimeout(() => {
    armDismissTimer = null;
    if (!closed) document.addEventListener("click", dismiss);
  }, 0);
  menuItems[0]?.focus();
}

export async function selectLibraryMacWithoutBoot(id: string): Promise<void> {
  store.vms = await loadVms();
  store.revealLibraryMac(id);
  store.currentView = "library";
  await loadVmPrefs(id);
  store.requestRender();
  void store.hooks.syncMacMenu();
}

export async function drainPendingOpenPaths(): Promise<void> {
  const paths = await invoke<string[]>("take_pending_open_paths").catch(() => []);
  if (paths.length) {
    await handleFileDrop(paths);
  }
}

let fileDropChain: Promise<void> = Promise.resolve();

// A queued drop can outlive a long disk check. Never reinterpret an image
// dropped for a managed copy as a Legacy disk to attach in place.
function wizardDropTarget(): string | null {
  if (store.currentView !== "wizard") return null;
  const w = store.wizardState;
  const mode = w.machineTarget === "oldworld" ? w.diskMode : w.targetDiskMode;
  return [store.wizardStep, w.machineTarget, w.machineCapability, mode].join("|");
}

export function handleFileDrop(paths: string[]): Promise<void> {
  if (paths.length === 0) return Promise.resolve();
  const batch = [...paths];
  const destination = wizardDropTarget();
  const run = fileDropChain.then(() => processFileDropBatch(batch, destination));
  fileDropChain = run.catch(() => {});
  return run;
}

async function processFileDropBatch(paths: string[], destination: string | null): Promise<void> {
  for (const rawPath of paths) {
    const classified = classifyOpenedPath(rawPath);
    const specialOutcome = await dispatchSpecialOpenedPath(classified, {
      openMacPointer: (target) => invoke<MacPointerOpenResult>("open_mac_pointer", { path: target }),
      inspectSheepvmBundle: (target) =>
        invoke<SheepvmInspectResult>("inspect_sheepvm_bundle", { path: target }),
      importSheepvmBundle: (target, allowQuarantined) =>
        invoke<SheepvmImportResult>("import_sheepvm_bundle", {
          path: target,
          allowQuarantined,
        }),
      confirmQuarantinedSheepvm: (inspect) =>
        askConfirm({
          id: "sheepvm-quarantine-confirm",
          title: `Import “${fileName(inspect.path)}”?`,
          confirmLabel: "Import Mac",
          busy: () => store.storageBusy,
          body: `
            <p>${escapeHtml(inspect.quarantineWarning ?? "macOS marked this .sheepvm bundle as downloaded from the internet (com.apple.quarantine).")}</p>
            <p class="ss-text-muted">Importing copies its settings into your Mac Library without starting it. Only import bundles from a source you trust.</p>`,
        }),
      selectMac: selectLibraryMacWithoutBoot,
      handleLegacyDrop: async () => {},
      notifyInfo: (message, durationMs) => showToast(message, "info", durationMs),
      notifySuccess: (message, durationMs) => showToast(message, "success", durationMs),
      notifyError: (message, durationMs) => showToast(message, "error", durationMs),
    });
    if (specialOutcome === "handled") continue;
    if (classified.kind === "media" && destination !== wizardDropTarget()) {
      showToast("Setup changed. Drop the file again on the matching step.", "info");
      continue;
    }

    const path = classified.path;
    const basename = classified.basename;
    const extension = classified.extension;
    const onRomStep = store.currentView === "wizard" && store.wizardStep === 1;
    const onStorageStep = store.currentView === "wizard" && store.wizardStep === 2;
    const romExtensions = new Set([".rom", ".bin", ".img"]);
    const diskExtensions = new Set([".dsk", ".img", ".hfv", ".image"]);
    const cdExtensions = new Set([".iso", ".toast", ".cdr", ".dmg"]);

    if (classified.kind === "prefs") {
      try {
        const name = basename.replace("_prefs", "").replace(".", " ") || "Imported Mac";
        await invoke("import_from_prefs", { prefsPath: path, name: `Imported: ${name}` });
        store.vms = await loadVms();
        store.currentView = "library";
        store.requestRender();
        showToast("Mac imported from prefs file", "success");
      } catch (err) {
        showToast(explainedErrorText("Import failed.", explainImportSettingsError(err)), "error");
      }
    } else if (onRomStep && romExtensions.has(extension)) {
      store.wizardState.romPath = path;
      try {
        const info = await invoke<RomInfo>("verify_rom", { path });
        if (store.wizardState.romPath !== path) return;
        store.wizardState.romStatus = info.status as "" | "verified" | "accepted" | "error";
        store.wizardState.romName = info.name;
      } catch {
        if (store.wizardState.romPath !== path) return;
        store.wizardState.romStatus = "accepted";
      }
      store.requestRender();
      showToast("ROM file dropped", "info");
    } else if (onStorageStep && store.wizardState.machineTarget === "newworld" && store.wizardState.targetDiskMode === "existing" && diskExtensions.has(extension)) {
      store.wizardState.targetDiskPath = path;
      await validateNewWorldSystemDisk(path);
      if (destination === wizardDropTarget()) showToast("New World system disk dropped", "info");
    } else if (onStorageStep && wantsOs93(store.wizardState) && store.wizardState.targetDiskMode === "existing" && cdExtensions.has(extension)) {
      store.wizardState.cdPath = path;
      store.requestRender();
      showToast("Setup CD selected", "info");
    } else if (onStorageStep && store.wizardState.machineTarget === "newworld" && store.wizardState.targetDiskMode === "create" && cdExtensions.has(extension)) {
      store.wizardState.diskMode = "existing";
      store.wizardState.diskPath = path;
      await validateNewWorldMedia(path);
      if (destination === wizardDropTarget()) showToast("New World installer dropped", "info");
    } else if (onStorageStep && store.wizardState.machineTarget === "oldworld" && diskExtensions.has(extension)) {
      if (store.wizardState.diskMode !== "existing") {
        showToast("Choose an install CD image for a new disk. To use a disk image in place, select Change and choose an existing disk.", "error", 8000);
        continue;
      }
      store.wizardState.diskPath = path;
      store.requestRender();
      showToast("Disk image dropped", "info");
    } else if (onStorageStep && store.wizardState.machineTarget === "oldworld" && cdExtensions.has(extension)) {
      store.wizardState.cdPath = path;
      store.requestRender();
      showToast("CD image dropped", "info");
    } else if (store.currentView === "library") {
      const target = chooseDropTargetVm({
        vms: store.visibleLibraryMacs(),
        runningVmIds: store.runningVmIds,
        selectedVmId: document.querySelector<HTMLElement>('.vm-row[aria-selected="true"]')?.dataset.id ?? null,
        filtered: Boolean(store.libraryQuery.trim()) || store.libraryTargetFilter !== "all",
      });
      if (target.kind === "vm") {
        const quarantined = await invoke<boolean>("check_file_quarantine", { path }).catch(() => false);
        if (quarantined) {
          showToast(
            `Note: “${fileName(path)}” was marked by macOS as downloaded from the internet (com.apple.quarantine). Preparing it read-only without starting any Mac.`,
            "info",
            8000,
          );
        }
        await stageAndInsert(target.id, path, { title: titleFromFileName(fileName(path)) });
      } else if (target.reason === "filtered") {
        showToast("Select a visible Mac or clear the filter before dropping software.", "error");
      } else if (target.reason === "none-running") {
        showToast("Start a Mac before dropping software onto it", "error");
      } else {
        showToast(
          "Multiple Macs are running -- open the one you want and drop the file onto its Console window instead",
          "error",
          8000,
        );
      }
    } else {
      const where = onRomStep
        ? "Choose a ROM file (.rom, .bin, or .img)."
        : onStorageStep
          ? "Choose media supported by this storage step (.dsk, .img, .hfv, .image, .dmg, .iso, .toast, or .cdr)."
          : "Drop ROM or media files on the matching wizard step, or drop a SheepShaver prefs file to import it.";
      showToast(`Unsupported drop: ${basename}. ${where}`, "error", 8000);
    }
  }
}

export async function offerSoftwareUpdateChanges(): Promise<void> {
  if (store.softwareUpdateOffersAsked) return;
  store.softwareUpdateOffersAsked = true;
  const offers = await invoke<ScheduleOffer[]>("software_update_offers").catch(() => []);
  if (!offers.length) return;
  await runSoftwareUpdateOffers(offers, {
    canAsk: (id) => !store.pendingStarts.has(id) && !store.runningVmIds.has(id),
    ask: (offer) => {
      const copy = offerCopy(offer);
      return openModal<OfferAnswer>({
        id: "software-update-offer",
        title: copy.title,
        body: `${copy.body}${renderOfferActions()}`,
        cancelValue: "not-now",
        busy: () => store.storageBusy,
        wire: (shell) => {
          wireModalChoice(shell, "never", "never");
          wireModalChoice(shell, "not-now", "not-now");
          return wireModalChoice(shell, "turn-off", "turn-off");
        },
      });
    },
    invoke: (command, args) => invoke(command, args),
    notify: (message, kind) => showToast(message, kind, kind === "error" ? 10000 : 5000),
  });
}

async function attachWritableVolume(id: string, path: string): Promise<void> {
  try {
    const result = await invoke<VolumeActionResult>("attach_writable_volume", { id, path });
    announceVolumeAction(result, "The disk is connecting. It appears on the Mac's desktop in a moment.");
    store.vms = await loadVms();
    await refreshWritableVolumes(id);
  } catch (err) {
    showToast(`Could not change that disk: ${errorMessage(err)}`, "error", 10000);
  }
  store.requestRender();
}

async function detachWritableVolume(id: string, path: string): Promise<void> {
  try {
    const result = await invoke<VolumeActionResult>("detach_writable_volume", { id, path });
    announceVolumeAction(result, "The disk is no longer on the Mac.");
    store.vms = await loadVms();
    await refreshWritableVolumes(id);
  } catch (err) {
    showToast(`Could not change that disk: ${errorMessage(err)}`, "error", 10000);
  }
  store.requestRender();
}

export async function handOverVolume(id: string, path: string, opener: HTMLElement | null = null): Promise<void> {
  const handOver = handOverPlan(await showHandOverModal(volumeLabelFor(id, path), opener));
  if (handOver.action === "tell") {
    showToast(handOver.message, "info", 4000);
    return;
  }
  try {
    await withStorageBusy(id, "Opening the disk here…", async () => {
      const result = await invoke<VolumeActionResult>("hand_over_volume", { id, path });
      announceVolumeAction(result);
      if (result.ok && result.folder) {
        try {
          await invoke("reveal_volume_folder", { folder: result.folder });
        } catch (err) {
          showToast(`The disk is here, but the folder could not be opened: ${errorMessage(err)}`, "error", 10000);
        }
      }
      store.vms = await loadVms();
      await refreshWritableVolumes(id);
      await emit("vm-updated", { id });
    }, "Taking the disk off the Mac and copying its contents out.");
  } catch (err) {
    showToast(`Could not open the disk here: ${errorMessage(err)}`, "error", 10000);
  }
  store.requestRender();
}

export const OPEN_INSPECTOR_EVENT = "open-inspector-window";

export async function openInspectorWindow(id: string): Promise<void> {
  // Auxiliary windows (such as configuration-*) do not hold create-webview-window
  // capability; delegate Inspector window creation/focus to the main Library window.
  if (store.isSettingsWindow || store.isAssistantWindow) {
    await emitTo("main", OPEN_INSPECTOR_EVENT, { id }).catch((err) => {
      showToast(`Failed to open Inspector: ${errorMessage(err)}`, "error");
    });
    return;
  }
  const slug = id.replace(/[^a-zA-Z0-9_-]/g, "-");
  const label = `inspector-${slug}-${shortLabelHash(id)}`;
  try {
    const existing = await WebviewWindow.getByLabel(label);
    if (existing) {
      await existing.unminimize().catch(() => {});
      await existing.show().catch(() => {});
      await existing.setFocus();
      return;
    }
  } catch { /* doesn't exist yet */ }

  const vmName = store.vms.find((v) => v.id === id)?.name || "this Mac";
  try {
    const inspectorWin = new WebviewWindow(label, {
      url: `index.html?inspector=${encodeURIComponent(id)}`,
      title: `${vmName} — Inspector`,
      width: 900,
      height: 700,
      resizable: true,
      minWidth: 700,
      minHeight: 500,
    });
    void inspectorWin.once("tauri://error", (event) => {
      showToast(`Failed to open Inspector: ${errorMessage(event.payload)}`, "error");
    });
  } catch (err) {
    showToast(`Failed to open Inspector: ${errorMessage(err)}`, "error");
  }
}

export async function handleLibraryAction(
  action: string,
  target: HTMLElement,
  id: string | undefined,
  onAction: (ev: Event) => void,
): Promise<boolean> {
  switch (action) {
      case "select-vm":
        if (id && id !== store.selectedVmId) {
          captureDebugEnvVars();
          store.selectedVmId = id;
          await loadVmPrefs(id);
          void refreshSnapshotsForVm(id);
          void refreshUpgradeDiscStatus(id);
          if (store.runningVmIds.has(id)) {
            void refreshWritableVolumes(id);
          }
          store.requestRender();
        }
        return true;

      case "vm-actions":
        if (id) {
          const rect = target.getBoundingClientRect();
          showVmActionsMenu(rect.right, rect.bottom + 4, id, target.dataset.name || "this Mac", false, true, target, onAction);
        }
        return true;

      case "open-runs": {
        try {
          const existing = await WebviewWindow.getByLabel("runs");
          if (existing) {
            await existing.setFocus();
            return true;
          }
        } catch { /* doesn't exist yet */ }
        try {
          const runsWin = new WebviewWindow("runs", {
            url: "index.html?runs=1",
            title: "Host Runs — Diagnostics",
            width: 960,
            height: 720,
            resizable: true,
            minWidth: 640,
            minHeight: 400,
          });
          runsWin.once("tauri://error", (event) => {
            showToast(`Failed to open Runs: ${errorMessage(event.payload)}`, "error");
          });
        } catch (err) {
          showToast(`Failed to open Runs: ${errorMessage(err)}`, "error");
        }
        return true;
      }

      case "open-inspector":
        if (id) await openInspectorWindow(id);
        return true;

      case "show-recovery-mac":
        if (id) await selectLibraryMacWithoutBoot(id);
        return true;

      case "clear-library-filter":
        store.libraryQuery = "";
        store.libraryTargetFilter = "all";
        store.requestRender();
        return true;

      case "bug-report":
        if (!id) {
          showToast("Select a Mac first to create a bug report.", "info", 4000);
          return true;
        }
        showToast("Generating bug report...", "info", 3000);
        try {
          let uiScreenshot: string | null = null;
          try {
            const canvas = await html2canvas(document.getElementById("app")!, {
              scale: 1,
              useCORS: true,
              logging: false,
            });
            uiScreenshot = canvas.toDataURL("image/png");
          } catch {
            // Proceed without screenshot.
          }
          const zipPath = await invoke<string>("generate_bug_report", {
            id,
            uiScreenshotB64: uiScreenshot,
          });
          showToast(`Bug report saved to ${zipPath}`, "success", 10000);
        } catch (err) {
          showToast(`Failed to generate report: ${errorMessage(err)}`, "error");
        }
        return true;

      case "copy-bug-summary":
        if (!id) {
          showToast("Select a Mac first to copy its summary.", "info", 4000);
          return true;
        }
        showToast(...summaryToast(await copyTextFrom(invoke<string>("bug_report_summary", { id }))));
        return true;

      case "show-acknowledgements":
        await showAcknowledgementsModal();
        return true;

      case "show-help":
        await showHelpWindow();
        return true;

      case "clear-quarantine":
        try {
          const msg = await invoke<string>("clear_quarantine");
          store.quarantineDetected = false;
          showToast(msg, "success");
          store.requestRender();
        } catch (err) {
          showToast(
            `Could not clear the quarantine flag: ${errorMessage(err)}\n\n` +
              "You can also clear it yourself in Terminal with: xattr -d com.apple.quarantine <path>",
            "error",
            9000,
          );
        }
        return true;

      case "reload-library":
        store.vms = await loadVms();
        if (store.libraryLoadError) showToast("Your Macs still could not be read", "error", 6000);
        else showToast("Library loaded", "success");
        store.requestRender();
        return true;

      case "device-menu": {
        const kind = target.dataset.device as DeviceKind | undefined;
        if (kind && id) showDeviceMenu(kind, id, target, onAction);
        return true;
      }

      case "rename": {
        const renameVm = store.vms.find((vm) => vm.id === id);
        if (!renameVm || !id) return true;
        const proposed = await showRenameModal(renameVm, target);
        if (proposed === null) return true;
        const { renameOutcome } = await import("../shared/rename.ts");
        const outcome = renameOutcome(renameVm.name, proposed);
        if (outcome.action !== "rename") return true;
        try {
          await invoke("update_vm_setting", { id, key: "name", value: outcome.name });
          store.vms = await loadVms();
          if (store.runningVmIds.has(id)) {
            void syncSdl3WindowTitleForVm(id);
            void syncSdl3ChromeForVm(id, true);
          }
          showToast("Renamed", "success", 2500);
          store.requestRender();
        } catch (err) {
          showToast(`Could not rename this Mac: ${errorMessage(err)}`, "error", 6000);
        }
        return true;
      }

      case "reveal-library":
        await invoke("reveal_vm_library").catch((err) =>
          showToast(`Could not open the folder holding your Macs: ${errorMessage(err)}`, "error", 6000),
        );
        return true;

      case "import-prefs": {
        const path = await pickFile("Create a Mac from SheepShaver Settings");
        if (path) {
          try {
            const name = path.split("/").pop()?.replace("_prefs", "").replace(".", " ") || "Imported Mac";
            await invoke("import_from_prefs", { prefsPath: path, name: `Imported: ${name}` });
            store.vms = await loadVms();
            showToast("Mac imported from prefs file", "success");
            store.requestRender();
          } catch (err) {
            showToast(explainedErrorText("Import failed.", explainImportSettingsError(err)), "error");
          }
        }
        return true;
      }

      case "settings":
        if (id) await openMacSettings(id);
        return true;

      case "show-vm":
        if (id) await openConsoleWindow(id);
        return true;

      case "hide-guest-window":
        if (id) {
          try {
            await invoke("hide_vm_window", { id });
          } catch (err) {
            showToast(errorMessage(err), "error", 5000);
          }
        }
        return true;

      case "show-guest-window":
        if (id) {
          try {
            await invoke("show_vm_window", { id });
          } catch (err) {
            showToast(errorMessage(err), "error", 5000);
          }
        }
        return true;

      case "release-pointer":
        if (id) {
          try {
            await invoke("rpc_set_mouse_grab", { id, enabled: false });
            store.sdl3MouseGrabbedByVm.set(id, false);
            store.sdl3LastChromeJsonByVm.delete(id);
            void syncSdl3ChromeForVm(id, true);
            store.requestRender();
            showToast("Guest input released", "success");
          } catch (err) {
            showToast(`Could not release the pointer: ${errorMessage(err)}`, "error", 8000);
          }
        }
        return true;

      case "console-power": {
        const powerVm = store.vms.find((vm) => vm.id === id);
        if (!powerVm) return true;
        const decision = await showConsolePowerDecision(powerVm, target);
        if (decision === "cancel") return true;
        if (decision === "sleep" || decision === "wake") {
          await setMacSleep(powerVm.id, decision === "sleep");
          return true;
        }
        try {
          if (decision === "restart") {
            await requestGuestRestart(powerVm.id);
          } else if (decision === "shutdown") {
            await invoke("request_guest_shutdown", { id });
            showToast("Shut down requested…", "info", 5000);
          } else if (await askConfirm({
            id: "force-stop-confirm",
            title: `Force Stop “${powerVm.name}”?`,
            confirmLabel: "Force Stop",
            destructive: true,
            busy: () => store.storageBusy,
            body: `
              <p>This immediately terminates the emulator. Anything the guest has not already
                saved <strong>will be lost</strong>.</p>`,
          })) {
            await invoke("force_stop_vm", { id });
            showToast("Force-stopping the emulator with dump-safe cleanup…", "info", 5000);
          }
        } catch (err) {
          showToast(`Could not apply the power action: ${errorMessage(err)}`, "error", 8000);
        }
        return true;
      }

      case "toggle-sdl3-fullscreen":
        if (id) {
          const nextWant = !(store.sdl3FullscreenByVm.get(id) ?? false);
          try {
            if (nextWant) await captureSdl3WindowFrame(id);
            await invoke("set_vm_fullscreen", { id, want: nextWant });
            store.sdl3FullscreenByVm.set(id, nextWant);
            const prevState = loadConsoleWindowState(id);
            if (prevState) {
              saveConsoleWindowState(id, { ...prevState, fullscreen: nextWant });
            } else {
              await captureSdl3WindowFrame(id);
            }
            void syncSdl3ChromeForVm(id);
            store.requestRender();
          } catch (err) {
            showToast(`Could not change full screen: ${errorMessage(err)}`, "error", 8000);
          }
        }
        return true;

      case "toggle-sdl3-seamless":
        if (id) {
          if (store.vms.find((candidate) => candidate.id === id)?.disposable) {
            showToast("Seamless mode stays disabled on a disposable Spare Mac.", "info", 6000);
            return true;
          }
          try {
            let current = store.sdl3SeamlessByVm.get(id);
            if (current === undefined) {
              current = await invoke<boolean>("get_vm_seamless", { id }).catch(() => false);
            }
            const nextWant = !current;
            const active = await invoke<boolean>("set_vm_seamless", { id, want: nextWant });
            store.sdl3SeamlessByVm.set(id, active);
            if (active) store.sdl3FullscreenByVm.set(id, false);
            void syncSdl3ChromeForVm(id);
            store.requestRender();
          } catch (err) {
            showToast(`Could not change seamless mode: ${errorMessage(err)}`, "error", 8000);
          }
        }
        return true;

      case "disconnect-sdl3-mic":
        if (id) {
          try {
            const cur = store.mediaCaptureByVm.get(id);
            const vm = store.vms.find((candidate) => candidate.id === id);
            const status = await invoke<MediaCaptureStatus>("set_vm_media_capture", {
              id,
              micEnabled: false,
              micDevice: cur?.mic_device ?? vm?.microphone_device ?? null,
              cameraEnabled: cur?.camera_enabled ?? Boolean(vm?.camera_enabled),
              cameraDevice: cur?.camera_device ?? vm?.camera_device ?? null,
            });
            store.mediaCaptureByVm.set(id, status);
            showToast("Microphone disconnected for this session.", "info", 3000);
            store.requestRender();
          } catch (err) {
            showToast(`Could not disconnect microphone: ${errorMessage(err)}`, "error", 6000);
          }
        }
        return true;

      case "disconnect-sdl3-camera":
        if (id) {
          try {
            const cur = store.mediaCaptureByVm.get(id);
            const vm = store.vms.find((candidate) => candidate.id === id);
            const status = await invoke<MediaCaptureStatus>("set_vm_media_capture", {
              id,
              micEnabled: cur?.mic_enabled ?? Boolean(vm?.microphone_enabled),
              micDevice: cur?.mic_device ?? vm?.microphone_device ?? null,
              cameraEnabled: false,
              cameraDevice: cur?.camera_device ?? vm?.camera_device ?? null,
            });
            store.mediaCaptureByVm.set(id, status);
            showToast("Camera disconnected for this session.", "info", 3000);
            store.requestRender();
          } catch (err) {
            showToast(`Could not disconnect camera: ${errorMessage(err)}`, "error", 6000);
          }
        }
        return true;

      case "request-mic-permission":
        try {
          const perm = await invoke<string>("request_media_permission", { kind: "microphone" });
          await refreshHostMediaDevices(false);
          store.requestRender();
          if (perm === "authorized") {
            showToast("Microphone access allowed.", "success", 2500);
          } else {
            showToast(`Microphone permission is ${perm}. Open System Settings -> Privacy & Security -> Microphone if denied.`, "info", 5000);
          }
        } catch (err) {
          showToast(`Could not request microphone permission: ${errorMessage(err)}`, "error", 6000);
        }
        return true;

      case "request-camera-permission":
        try {
          const perm = await invoke<string>("request_media_permission", { kind: "camera" });
          await refreshHostMediaDevices(false);
          store.requestRender();
          if (perm === "authorized") {
            showToast("Camera access allowed.", "success", 2500);
          } else {
            showToast(`Camera permission is ${perm}. Open System Settings -> Privacy & Security -> Camera if denied.`, "info", 5000);
          }
        } catch (err) {
          showToast(`Could not request camera permission: ${errorMessage(err)}`, "error", 6000);
        }
        return true;

      case "toggle-sdl3-resolution-lock":
        if (id) {
          const nextLocked = !store.sdl3ResolutionLocked.has(id);
          if (nextLocked) {
            store.sdl3ResolutionLocked.add(id);
          } else {
            store.sdl3ResolutionLocked.delete(id);
          }
          store.sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          showToast(nextLocked ? "Window resolution locked" : "Window resolution unlocked", "info", 2500);
          store.requestRender();
        }
        return true;

      case "toggle-sdl3-pointer-grab":
        if (id) {
          const nextGrab = !(store.sdl3MouseGrabbedByVm.get(id) ?? false);
          try {
            await invoke("rpc_set_mouse_grab", { id, enabled: nextGrab });
            store.sdl3MouseGrabbedByVm.set(id, nextGrab);
            store.sdl3LastChromeJsonByVm.delete(id);
            void syncSdl3ChromeForVm(id, true);
            store.requestRender();
          } catch (err) {
            store.sdl3LastChromeJsonByVm.delete(id);
            void syncSdl3ChromeForVm(id, true);
            showToast(`Could not change pointer capture: ${errorMessage(err)}`, "error", 6000);
          }
        }
        return true;

      case "toggle-sdl3-audio":
        if (id) {
          const nextQuiet = !(store.sdl3HostAudioQuietByVm.get(id) ?? false);
          try {
            await invoke("set_vm_host_audio_quiet", { id, quiet: nextQuiet });
            store.sdl3HostAudioQuietByVm.set(id, nextQuiet);
            store.sdl3LastChromeJsonByVm.delete(id);
            void syncSdl3ChromeForVm(id, true);
            showToast(nextQuiet ? "This Mac is muted. Your computer's own sound is unchanged." : "This Mac's sound is on again.", "info", 3000);
            store.requestRender();
          } catch (err) {
            store.sdl3LastChromeJsonByVm.delete(id);
            void syncSdl3ChromeForVm(id, true);
            showToast(`Could not change this Mac's sound: ${errorMessage(err)}`, "error", 8000);
          }
        }
        return true;

      case "open-display-settings":
        if (id) await openMacSettings(id, "display");
        return true;

      case "capture-sdl3-screenshot":
        // The Mac hands each frame to one request, so a second click in the meantime would fail.
        if (id && !screenshotsInFlight.has(id)) {
          screenshotsInFlight.add(id);
          try {
            const src = await invoke<string>("save_vm_screenshot", { id });
            if (src) store.vmScreenshots.set(id, src);
            store.requestRender();
            showToast("Screenshot saved in Pictures, in the folder “SheepStation Screenshots”.", "success", 6000);
          } catch (err) {
            showToast(`Could not save a screenshot: ${errorMessage(err)}`, "error", 6000);
          } finally {
            screenshotsInFlight.delete(id);
          }
        }
        return true;

      case "open-mac-list":
        await openMacList(store.selectedVmId || undefined);
        return true;

      case "back-to-library":
        if (store.isSettingsWindow) {
          await getCurrentWindow().close();
        } else {
          store.currentView = "library";
          store.requestRender();
        }
        return true;

      case "cancel-queued-start":
        if (id && !(target as HTMLButtonElement).disabled) {
          (target as HTMLButtonElement).disabled = true;
          try {
            await invoke("force_stop_vm", { id });
            showToast("Start cancelled.", "info", 5000);
          } catch (err) {
            (target as HTMLButtonElement).disabled = false;
            showToast(`Could not cancel the start: ${errorMessage(err)}`, "error", 8000);
          }
        }
        return true;

      case "launch":
        if (id) await startMac(id);
        return true;

      case "open-system-disk-settings":
        if (id) await openMacSettings(id, "system-disk");
        return true;
      case "open-work-disk-settings":
        if (id) await openMacSettings(id, "work-disk");
        return true;
      case "open-optical-settings":
        if (id) await openMacSettings(id, "optical");
        return true;
      case "open-shared-folder-settings":
        if (id) await openMacSettings(id, "shared-folder");
        return true;
      case "open-advanced-settings":
        if (id) await openMacSettings(id, "advanced");
        return true;
      case "open-storage-recovery":
        if (id) await openMacSettings(id, "system-disk");
        return true;

      case "hang-wait":
        if (id && store.hangWatches.dismissForWait(id)) store.requestRender();
        return true;

      case "cpuspeed-preset": {
        const raw = target?.dataset.cpuspeed;
        if (!raw) return true;
        const slider = document.getElementById("setting-cpuspeed") as HTMLInputElement | null;
        if (!slider) return true;
        slider.value = String(normalizeCpuSpeedPct(raw));
        slider.dispatchEvent(new Event("input", { bubbles: true }));
        slider.dispatchEvent(new Event("change", { bubbles: true }));
        return true;
      }

      case "restart": {
        const restartVm = store.vms.find((vm) => vm.id === id);
        if (!restartVm || !canRestartMac(restartVm)) return true;
        try {
          await requestGuestRestart(restartVm.id);
          store.requestRender();
        } catch (err) {
          console.error("Failed to request guest restart:", err);
          showToast(`Couldn't restart this Mac: ${errorMessage(err)}`, "error", 6000);
        }
        return true;
      }

      case "sleep":
      case "wake":
        if (id) await setMacSleep(id, action === "sleep");
        return true;

      case "save-snapshot": {
        if (!id || store.snapshotBusyByVm.has(id)) return true;
        store.snapshotBusyByVm.set(id, "Saving snapshot…");
        store.requestRender();
        void syncSdl3ChromeForVm(id);
        try {
          await invoke<SnapshotSummary>("save_vm_snapshot", {
            id,
            name: null,
            resyncRtc: false,
          });
          await refreshSnapshotsForVm(id, false);
          showToast("Snapshot saved.", "success", 4000);
        } catch (err) {
          console.error("Failed to save snapshot:", err);
          if (store.snapshotRaiseLibraryOnError.has(id)) {
            await bringLibraryWindowToFront().catch(() => {});
          }
          showToast(formatSnapshotActionError("save", err), "error", 6000);
        } finally {
          store.snapshotRaiseLibraryOnError.delete(id);
          store.snapshotBusyByVm.delete(id);
          store.requestRender();
          void syncSdl3ChromeForVm(id);
        }
        return true;
      }

      case "suspend-to-disk": {
        if (!id || store.snapshotBusyByVm.has(id)) return true;
        store.snapshotBusyByVm.set(id, "Suspending Mac to disk…");
        store.requestRender();
        void syncSdl3ChromeForVm(id);
        try {
          await invoke<SnapshotSummary>("suspend_vm_to_disk", { id });
          store.sleepingVmIds.delete(id);
          store.unclassicDiskAttachedVmIds.delete(id);
          await refreshSnapshotsForVm(id, false);
          store.runningVmIds = await checkRunning();
          showToast("Mac suspended to disk.", "success", 4000);
        } catch (err) {
          console.error("Failed to suspend Mac:", err);
          if (store.snapshotRaiseLibraryOnError.has(id)) {
            await bringLibraryWindowToFront().catch(() => {});
          }
          showToast(formatSnapshotActionError("suspend", err), "error", 6000);
        } finally {
          store.snapshotRaiseLibraryOnError.delete(id);
          store.snapshotBusyByVm.delete(id);
          store.requestRender();
          void syncSdl3ChromeForVm(id);
        }
        return true;
      }

      case "restore-snapshot": {
        const snapshotId = target.dataset.snapshotId;
        if (!id || !snapshotId || store.snapshotBusyByVm.has(id)) return true;
        const chosen = (store.snapshotsByVm.get(id) ?? []).find((snapshot) => snapshot.id === snapshotId);
        if (!chosen || !(await confirmRestore(id, chosen, target)) || store.snapshotBusyByVm.has(id)) return true;
        try {
          await restoreSnapshotAndMarkRunning(
            id,
            snapshotId,
            "Restoring Mac from snapshot…",
            "Mac restored from snapshot.",
          );
        } catch (err) {
          console.error("Failed to restore snapshot:", err);
          showToast(formatSnapshotActionError("restore", err), "error", 6000);
        } finally {
          store.requestRender();
        }
        return true;
      }

      case "delete-snapshot": {
        const snapshotId = target.dataset.snapshotId;
        if (!id || !snapshotId || store.snapshotBusyByVm.has(id)) return true;
        const targetSnapshot = (store.snapshotsByVm.get(id) ?? []).find((s) => s.id === snapshotId);
        const label = targetSnapshot ? snapshotDisplayTitle(targetSnapshot) : snapshotId;
        const confirmed = await askConfirm({
          id: "delete-snapshot-confirm",
          title: "Delete Snapshot?",
          confirmLabel: "Delete Snapshot",
          destructive: true,
          opener: target,
          busy: () => store.storageBusy,
          body: `<p>Delete snapshot <strong>${escapeHtml(label)}</strong>? This removes its saved memory and disk state permanently and cannot be undone.</p>`,
        });
        if (!confirmed) return true;
        if (store.snapshotBusyByVm.has(id)) return true;
        store.snapshotBusyByVm.set(id, "Deleting snapshot…");
        store.requestRender();
        try {
          await invoke("delete_vm_snapshot", { id, snapshotId });
          await refreshSnapshotsForVm(id, false);
          showToast("Snapshot deleted.", "info", 3500);
        } catch (err) {
          console.error("Failed to delete snapshot:", err);
          showToast(formatSnapshotActionError("delete", err), "error", 6000);
        } finally {
          store.snapshotBusyByVm.delete(id);
          store.requestRender();
        }
        return true;
      }

      case "stop": {
        const stopVm = store.vms.find((vm) => vm.id === id);
        if (!stopVm) return true;
        try {
          await invoke("request_guest_shutdown", { id });
          showToast("Shut down requested…", "info", 4000);
          store.requestRender();
        } catch (err) {
          console.error("Failed to request guest shutdown:", err);
          showToast(`Couldn't ask this Mac to shut down: ${errorMessage(err)}`, "error", 6000);
        }
        return true;
      }

      case "force-stop": {
        const forceVm = store.vms.find((vm) => vm.id === id);
        if (!forceVm) return true;
        const confirmed = await openModal<boolean>({
          id: "force-stop-modal",
          title: `Force Stop “${forceVm.name}”?`,
          cancelValue: false,
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>This immediately terminates the emulator. Anything Mac OS has not already
              written to disk will be lost.</p>
            <p class="ss-text-muted">To stop safely, choose <strong>Special &gt; Shut Down</strong>
              inside Mac OS, or use <strong>Shut Down</strong> here and wait for it to finish.</p>
            <div class="modal-panel__actions">
              <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
              <button class="btn btn-danger" data-modal="force-stop">Force Stop</button>
            </div>`,
          wire: (shell) => wireModalChoice(shell, "force-stop", true),
        });
        if (!confirmed) return true;
        try {
          await invoke("force_stop_vm", { id });
          showToast("Force-stopping the emulator with dump-safe cleanup…", "info", 4000);
          store.requestRender();
        } catch (err) {
          console.error("Failed to force stop this Mac:", err);
          showToast(`Couldn't force stop this Mac: ${errorMessage(err)}`, "error", 6000);
        }
        return true;
      }

      case "reveal":
        if (id) {
          invoke("reveal_vm_in_finder", { id }).catch((err) =>
            showToast(
              `Could not show this Mac's files: ${errorMessage(err)}. Its folder may have been moved or renamed.`,
              "error",
              6000,
            ),
          );
        }
        return true;

      case "backup-disk":
        if (store.selectedVmId) {
          const vmId = store.selectedVmId;
          try {
            const plan = await invoke<BackupPlan>("get_vm_backup_plan", { id: vmId });
            if (!plan.canCompleteSafely) {
              showToast(`Backup refused: ${formatGiB(plan.availableBytes)} available; worst-case copy plus safety headroom requires ${formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes)}.`, "error", 12000);
              return true;
            }
            if (!await askConfirm({
              id: "backup-disk-confirm",
              title: `Back Up ${plan.diskName}?`,
              confirmLabel: "Back Up",
              opener: target,
              busy: () => store.storageBusy,
              body: `
                <p>SheepStation saves a copy of this Mac's system disk inside the Mac's own folder and keeps the newest five.</p>
                ${(store.vms.find((vm) => vm.id === vmId)?.writable_volumes ?? []).some((volume) => !volume.session_only)
                  ? "<p><strong>Only the system disk is backed up.</strong> Work Disks and Software Library disks are not included.</p>" : ""}
                <dl class="plan-figures">
                  <dt>Disk size</dt><dd>${escapeHtml(formatGiB(plan.logicalBytes))}</dd>
                  <dt>Most space the backup can need</dt><dd>${escapeHtml(formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes))}</dd>
                  <dt>Free on this computer</dt><dd>${escapeHtml(formatGiB(plan.availableBytes))}</dd>
                </dl>
                <p class="ss-text-muted">Deleting this Mac also deletes its backups. To keep one somewhere else, choose <strong>Actions → Show Files</strong> after backing up and copy the <strong>backups</strong> folder.</p>`,
            })) return true;
            const result = await withStorageBusy(vmId, `Backing up ${plan.diskName}`, () =>
              invoke<DiskBackup>("backup_vm_disk", { id: vmId, confirmedFullCopy: true }));
            await refreshVmBackups(vmId);
            showToast(
              result.cleanupWarning
                ? `Backup completed using ${result.copyMethod}, but old-backup cleanup needs attention: ${result.cleanupWarning}`
                : `Backup completed using ${result.copyMethod}`,
              result.cleanupWarning ? "error" : "success",
              result.cleanupWarning ? 12000 : 5000,
            );
            store.requestRender();
          } catch (err) {
            showToast(`Backup failed: ${errorMessage(err)}`, "error");
          }
        }
        return true;

      case "restore-backup": {
        const backupId = target.dataset.backupId;
        const keepsPram = Boolean(store.vms.find((candidate) => candidate.id === id)?.native_nvram_device);
        if (id && backupId && await askConfirm({
          id: "restore-backup-confirm",
          title: "Restore This Backup?",
          confirmLabel: "Restore",
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>SheepStation first preserves the current disk as a rollback backup, then stages and
              validates the selected disk, then commits its matching startup-role metadata in one
              step.</p>
            <p class="ss-text-muted">The installer ISO is never copied or changed.</p>
            ${keepsPram ? `<p class="ss-text-muted">${escapeHtml(NATIVE_NVRAM_RESTORE_NOTE)}</p>` : ""}`,
        })) {
          try {
            const result = await withStorageBusy(id, "Restoring this Mac's disk", () =>
              invoke<string>("restore_vm_backup", { id, backupId }));
            // Settings has its own store. The Library must recheck the boot
            // role and OS receipts against the replacement disk.
            await emit("vm-updated", { id }).catch(() => {
              showToast("The disk was restored. Reopen SheepStation to refresh this Mac in the Library.", "error");
            });
            store.vms = await loadVms();
            await refreshVmBackups(id);
            await store.refreshVmPolicies(id, false);
            showToast(keepsPram ? `${result} ${NATIVE_NVRAM_RESTORE_NOTE}` : result, "success", 10000);
            store.requestRender();
          } catch (err) {
            showToast(`Restore failed: ${errorMessage(err)}`, "error", 12000);
          }
        }
        return true;
      }

      case "create-spare":
        if (id) {
          const vmName = target.dataset.name || store.vms.find((vm) => vm.id === id)?.name || "Mac";
          if (store.runningVmIds.has(id)) {
            showToast(`Shut down “${vmName}” first, then create a Spare Mac.`, "info", 6000);
            return true;
          }
          try {
            const spareResult = await withStorageBusy(id, `Creating Spare Mac from ${vmName}`, () =>
              invoke<VmProfile>("create_spare_mac", { id, newName: `${vmName} (Spare)` }));
            store.vms = await loadVms();
            store.selectedVmId = spareResult.id;
            showToast(
              `Created disposable Spare Mac “${spareResult.name}”. Camera, microphone, networking, redirects, clipboard, shared folders, and automation are off (not a security sandbox).`,
              "success",
              10000,
            );
            store.requestRender();
          } catch (err) {
            showToast(`Could not create Spare Mac: ${errorMessage(err)}`, "error", 10000);
          }
        }
        return true;

      case "duplicate":
        if (id) {
          // The Machine menu sends only the id, so the name comes from the Library then.
          const vmName = target.dataset.name || store.vms.find((vm) => vm.id === id)?.name || "Mac";
          if (store.runningVmIds.has(id)) {
            showToast(`Shut down “${vmName}” first, then duplicate it.`, "info", 6000);
            return true;
          }
          const sourceVolumes = store.vms.find((vm) => vm.id === id)?.writable_volumes ?? [];
          try {
            const dupResult = await withStorageBusy(id, `Duplicating ${vmName}`, () =>
              invoke<VmProfile>("duplicate_vm", { id, newName: `${vmName} (Copy)` }));
            store.vms = await loadVms();
            // The next click should act on the copy just made, not on the original.
            store.selectedVmId = dupResult.id;
            const leftOut = disksNotDuplicated(sourceVolumes, dupResult.writable_volumes ?? []);
            if (dupResult.shared_disk_warning) {
              showToast(dupResult.shared_disk_warning, "error", 10000);
            } else if (leftOut) {
              showToast(`Mac duplicated. ${leftOut}`, "info", 12000);
            } else if (dupResult.native_nvram_device) {
              showToast(NATIVE_NVRAM_DUPLICATE_NOTE, "success", 8000);
            } else {
              showToast("Mac duplicated", "success");
            }
            store.requestRender();
          } catch (err) {
            showToast(`Failed to duplicate: ${errorMessage(err)}`, "error");
          }
        }
        return true;

      case "clone-and-upgrade": {
        if (!id) return true;
        const sourceVm = store.vms.find((vm) => vm.id === id);
        const vmName = target.dataset.name || sourceVm?.name || "Mac";
        if (store.runningVmIds.has(id) || store.pendingStarts.has(id)) {
          showToast(
            store.pendingStarts.has(id)
              ? `Wait for “${vmName}” to finish starting, then shut it down before cloning and upgrading to OS 9.3.`
              : `Shut down “${vmName}” first, then clone and upgrade it to OS 9.3.`,
            "info",
            6000,
          );
          return true;
        }
        if (!sourceVm || !isEligibleFaithful922ForCloneUpgrade(sourceVm)) {
          showToast("Clone & Upgrade to OS 9.3 is available only for installed Faithful Mac OS 9.2.2 Macs.", "info", 6000);
          return true;
        }
        if (!store.snapshotsLoadedForVm.has(id)) {
          try {
            const list = await invoke<SnapshotSummary[]>("list_vm_snapshots", { id });
            store.snapshotsByVm.set(id, list);
            store.snapshotsLoadedForVm.add(id);
          } catch (err) {
            showToast(`Could not inspect saved snapshots before cloning: ${errorMessage(err)}`, "error", 6000);
            return true;
          }
        }
        if (findActiveSuspendedSnapshot(store.snapshotsByVm.get(id) ?? [])) {
          showToast("Resume and shut down this Mac, or delete its Suspended snapshot, before cloning and upgrading.", "error", 8000);
          return true;
        }
        const proposedName = await askText({
          id: "clone-and-upgrade-confirm",
          title: "Create Enhanced Copy for OS 9.3 Setup",
          label: "Name for the OS 9.3 copy",
          initial: `${vmName} (OS 9.3)`,
          confirmLabel: "Create Copy",
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>Creates a separate copy of <strong>${escapeHtml(vmName)}</strong> set to
              <strong>SheepStation OS 9.3 (Enhanced)</strong>.</p>
            <p class="ss-text-muted">Your original Mac OS 9.2.2 Mac and its disk are left untouched
              as a backup. The copy enables Enhanced capabilities; OS 9.3 is not installed yet. Select it in the Library and choose your universal Mac OS 9.2.2 CD to run companion setup.</p>`,
          validate: (value) => {
            if ([...value].some((ch) => ch.charCodeAt(0) < 32)) {
              return "Mac name cannot contain control characters.";
            }
            return null;
          },
        });
        if (!proposedName) return true;
        try {
          const upgraded = await withStorageBusy(id, `Cloning and upgrading ${vmName}`, () =>
            invokeIpc("clone_and_upgrade_vm", { id, newName: proposedName }));
          store.vms = await loadVms();
          store.revealLibraryMac(upgraded.id);
          await loadVmPrefs(upgraded.id);
          void refreshSnapshotsForVm(upgraded.id, false);
          await emit("vm-updated", { id: upgraded.id });
          if (upgraded.shared_disk_warning) {
            showToast(upgraded.shared_disk_warning, "error", 10000);
          } else {
            showToast(
              `Created Enhanced copy ready for OS 9.3 setup “${upgraded.name}”. Your original Mac is untouched.`,
              "success",
              8000,
            );
          }
          store.requestRender();
        } catch (err) {
          showToast(`Failed to clone and upgrade: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "install-os93-upgrade":
      case "begin-os93-setup": {
        if (!id || store.runningVmIds.has(id) || store.pendingStarts.has(id) || store.storageBusy) return true;
        const vm = store.vms.find((item) => item.id === id);
        if (!vm || findActiveSuspendedSnapshot(store.snapshotsByVm.get(id) ?? []) || !canBeginOs93(vm, store.upgradeDiscStatusByVm.get(id))) return true;
        const targetIdentity = JSON.stringify([vm.name, vm.system_disk, vm.disk_paths]);
        // A picker/confirmation can outlive a launch, removal, or verified receipt refresh.
        const stillEligible = () => !store.runningVmIds.has(id) && !store.pendingStarts.has(id)
          && !store.storageBusy && store.vms.some((item) => item.id === id && JSON.stringify([item.name, item.system_disk, item.disk_paths]) === targetIdentity && canBeginOs93(item, store.upgradeDiscStatusByVm.get(id)))
          && !findActiveSuspendedSnapshot(store.snapshotsByVm.get(id) ?? []);
        const installerPath = await pickFile("Choose Universal Mac OS 9.2.2 CD", [{ name: "Installer CD Image", extensions: ["iso", "toast", "cdr", "dmg"] }]);
        if (!installerPath || !stillEligible()) return true;
        if (!await askConfirm({
          busy: () => store.storageBusy, id: "begin-os93-confirm", title: `Set Up OS 9.3 on ${vm.name}?`, confirmLabel: "Prepare & Start",
          body: `<p><strong>Target: ${escapeHtml(vm.name)}</strong></p><p>System disk: ${escapeHtml(systemDiskLabel(vm))}</p><p>Apple CD: ${escapeHtml(installerPath)}</p><p>This updates this Mac's disk. Back it up yourself before continuing. There is no uninstall option; returning to 9.2.2 requires restoring your own backup.</p>${OS93_STEPS}<p>Cancel now to leave this Mac unchanged.</p>`,
        })) return true;
        if (!stillEligible()) return true;
        try {
          await withStorageBusy(id, "Preparing OS 9.3 setup", () => invokeIpc("begin_os93_setup", { id, installerPath }));
          store.vms = await store.hooks.loadVms();
          await startMac(id);
        } catch (err) {
          showToast(`Could not prepare OS 9.3 setup: ${errorMessage(err)}. Keep your backup and select the universal Mac OS 9.2.2 CD again to retry.`, "error", 12000);
        }
        store.requestRender();
        return true;
      }

      case "remove-upgrade-package": {
        const packageId = target.dataset.packageId;
        if (!id || !packageId) return true;
        const cachedStatus = store.upgradeDiscStatusByVm.get(id);
        const pkgTitle = cachedStatus?.packages.find((pkg) => pkg.packageId === packageId)?.title ?? packageId;
        const confirmed = await askConfirm({
          id: "remove-upgrade-package-confirm",
          title: `Remove “${pkgTitle}”?`,
          confirmLabel: "Remove Package",
          destructive: true,
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>Removes <strong>${escapeHtml(pkgTitle)}</strong> from this Mac's Applications folder while keeping your own files intact.</p>
            <p class="ss-text-muted">Because OS upgrades are forward-only, this version of SheepStation cannot install a removed optional app again. A later OS upgrade can. Use <strong>Duplicate</strong> first if you want a backup copy.</p>`,
        });
        if (!confirmed) return true;
        try {
          const nextStatus = await withStorageBusy(id, `Removing ${pkgTitle}`, () =>
            invokeIpc("remove_upgrade_package", { id, packageId }));
          if (isValidUpgradeDiscStatus(nextStatus)) {
            store.upgradeDiscStatusByVm.set(id, nextStatus);
          } else {
            await refreshUpgradeDiscStatus(id, false);
          }
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast(`Removed ${pkgTitle}.`, "success", 5000);
          store.requestRender();
        } catch (err) {
          showToast(`Could not remove ${pkgTitle}: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "mark-installed":
        if (id && !store.vms.find((vm) => vm.id === id)?.os93_setup) {
          const vm = store.vms.find((candidate) => candidate.id === id);
          const native = vm?.storage_topology === "native-separate-v1";
          const status = native ? await refreshGuestToolsStatus(id, false) : null;
          const offer = vm && offerGuestToolsAtFinish(vm, status);
          const updates = vm && offerUpdatesAtFinish(vm, status);
          let insertAfterInstall: SetupDisc | undefined;
          const confirmLabel = native ? "Eject CD & Start Mac" : "Finish Installation";
          const confirmed = await openModal<boolean>({
            id: "mark-installed-confirm",
            title: native ? "Installation complete?" : "Finish installation?",
            opener: target,
            cancelValue: false,
            busy: () => store.storageBusy,
            body: (native
              ? `<p>If Mac OS has finished installing, eject the installer CD?</p>
                 <p>This Mac will start from its own disk. You can insert the installer again for repairs.</p>
                 ${setupDiscChoices(!!offer, !!updates, status?.discVersion ?? 0)}`
              : `<p>Continue after installation has finished and you have shut down inside Mac OS.</p>
                 <p>SheepStation backs up this Mac's disk before switching to the installed system.</p>`)
              + renderConfirmActions({ confirmLabel }),
            onSubmit: (shell) => shell.resolveWith(true),
            wire: (shell) => {
              for (const choice of ["tools", "updates", "runtime", "skip"] as const) {
                const input = shell.query<HTMLInputElement>(`input[name="setup-disc"][value="${choice}"]`);
                input?.addEventListener("change", () => {
                  if (input.checked) insertAfterInstall = choice === "skip" ? undefined : choice;
                });
              }
              return wireModalChoice(shell, "confirm", true);
            },
          });
          if (!confirmed) return true;
          try {
            await invoke("mark_vm_installed", { id });
            if (offer || updates) store.guestToolsPromptedThisSession.add(id);
            store.vms = await loadVms();
            await store.refreshVmPolicies(id, false);
            store.requestRender();
            if (native) {
              await startMac(id, insertAfterInstall);
            } else {
              showToast("Disk backed up. Start this Mac to use Mac OS.", "success");
            }
          } catch (err) {
            showToast(`Failed to switch boot target: ${errorMessage(err)}`, "error");
          }
        }
        return true;

      case "boot-installer-again":
        if (store.vms.find((vm) => vm.id === id)?.os93_setup) return true;
        if (id && await askConfirm({
          id: "boot-installer-again-confirm",
          title: "Use the installer at the next start?",
          confirmLabel: "Use Installer Next Time",
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>The next start boots from the read-only installer ISO.</p>
            <p class="ss-text-muted">Your standalone system disk stays attached and is not
              erased.</p>`,
        })) {
          try {
            await invoke("boot_native_installer_again", { id });
            store.vms = await loadVms();
            await store.refreshVmPolicies(id, false);
            showToast("Installer selected for the next start; the system disk remains attached", "success");
            store.requestRender();
          } catch (err) {
            showToast(`Could not select the installer: ${errorMessage(err)}`, "error");
          }
        }
        return true;

      case "locate-native-installer": {
        if (store.vms.find((vm) => vm.id === id)?.os93_setup) return true;
        const path = await pickFile("Locate Mac OS 9.2.2 Installer ISO", [
          { name: "Optical Images", extensions: ["iso", "toast", "cdr", "dmg"] },
        ]);
        if (id && path) {
          try {
            await invoke("locate_native_installer", { id, path });
            store.vms = await loadVms();
            showToast("Installer ISO validated and selected for the next start", "success");
            store.requestRender();
          } catch (err) {
            showToast(explainedErrorText("Could not use that installer ISO.", explainMediaError(err)), "error");
          }
        }
        return true;
      }

      case "discard-spare":
      case "delete":
        if (id) {
          const targetVm = store.vms.find((v) => v.id === id);
          const vmName = targetVm?.name || "this Mac";
          if (targetVm?.disposable) {
            let hasChanges = true;
            try {
              hasChanges = await invoke<boolean>("spare_mac_has_changes", { id });
            } catch {
              hasChanges = true;
            }
            if (hasChanges && !await askConfirm({
              id: "discard-spare-mac-confirm",
              title: `Discard changed Spare Mac “${vmName}”?`,
              confirmLabel: "Discard Spare Mac",
              destructive: true,
              opener: target,
              busy: () => store.storageBusy,
              body: `
                <p>This disposable Spare Mac has changed since it was created. Discarding it
                  permanently removes this copy and the disks it owns; anything inside it
                  <strong>cannot be recovered</strong>.</p>
                <p class="ss-text-muted">Your original Mac and its files are not affected.</p>`,
            })) {
              return true;
            }
            try {
              await withStorageBusy(id, `Discarding “${vmName}”`, async () => {
                await invoke<boolean>("discard_spare_mac", { id, confirmed: true });
                await emit("vm-deleted", { id });
                store.debugEnvVarsByVm.delete(id);
                store.vmPoliciesByVm.delete(id);
                clearUpgradeDiscStatusCache(id);
                try { localStorage.removeItem(debugEnvStorageKey(id)); } catch { /* best effort */ }
                forgetConsoleWindowState(id);
                store.vms = await loadVms();
                store.pendingFocusSelector = ".cc-sidebar .vm-row";
              }, "Removing this disposable Spare Mac and the files it owns.");
              showToast(`Discarded Spare Mac “${vmName}”`, "success");
              store.requestRender();
            } catch (err) {
              showToast(`Failed to discard Spare Mac: ${errorMessage(err)}`, "error", 10000);
            }
            return true;
          }
          if (await askConfirm({
            id: "delete-mac-confirm",
            title: `Delete “${vmName}”?`,
            confirmLabel: "Delete This Mac",
            destructive: true,
            opener: target,
            busy: () => store.storageBusy,
            body: `
              <p>This deletes this Mac and everything stored inside it: the disks it owns and their
                backups. Anything inside them is gone and <strong>cannot be recovered</strong>.</p>
              <p class="ss-text-muted">Disk images you attached from elsewhere on your Mac are left
                where they are and are not deleted.</p>`,
          })) {
            try {
              await withStorageBusy(id, `Deleting “${vmName}”`, async () => {
                await invoke("delete_vm", { id });
                await emit("vm-deleted", { id });
                store.debugEnvVarsByVm.delete(id);
                store.vmPoliciesByVm.delete(id);
                clearUpgradeDiscStatusCache(id);
                try { localStorage.removeItem(debugEnvStorageKey(id)); } catch { /* best effort */ }
                forgetConsoleWindowState(id);
                store.vms = await loadVms();
                store.pendingFocusSelector = ".cc-sidebar .vm-row";
              }, "Removing this Mac and the disks it owns.");
              store.requestRender();
            } catch (err) {
              console.error("Failed to delete this Mac:", err);
              showToast(`Failed to delete this Mac: ${errorMessage(err)}`, "error", 10000);
            }
          }
        }
        return true;

      case "create-exchange-disk": {
        if (!id) return true;
        try {
          const plan = await invoke<ExchangeDiskPlan>("get_exchange_disk_plan", { id });
          if (!plan.canCompleteSafely) {
            showToast(
              `Not enough space: ${formatGiB(plan.availableBytes)} available; the disk and safety headroom require ${formatGiB(plan.logicalBytes + plan.safetyHeadroomBytes)}.`,
              "error",
              10000,
            );
            return true;
          }
          if (!await askConfirm({
            id: "create-exchange-disk-confirm",
            title: "Create a Removable Disk?",
            confirmLabel: "Create the Disk",
            opener: target,
            busy: () => store.storageBusy,
            body: `
              <p>A ${escapeHtml(formatGiB(plan.logicalBytes))} managed Removable Disk named
                <strong>${escapeHtml(plan.volume)}</strong>, belonging to this Mac.</p>
              <p class="ss-text-muted">Transfers from this computer are allowed only while the Mac
                is stopped, and it cannot be attached at the same time as an optical disc.</p>`,
          })) return true;
          await invoke("create_exchange_disk", { id });
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast("Managed Removable Disk created", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not create Removable Disk: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "disconnect-exchange-disk":
        if (!id) return true;
        try {
          await invoke("disconnect_exchange_disk", { id });
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast("Removable disk disconnected; its managed file was retained", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not disconnect removable disk: ${errorMessage(err)}`, "error", 10000);
        }
        return true;

      case "import-removable-disk": {
        if (!id) return true;
        const path = await pickFile("Import Writable Removable Disk Image", [
          { name: "Disk Images", extensions: ["dsk", "img", "hfv"] },
        ]);
        if (!path) return true;
        try {
          const plan = await invoke<ImportPlan>("get_removable_disk_import_plan", { id, path });
          if (!plan.canCompleteSafely) {
            showToast(
              `Not enough space: ${formatGiB(plan.availableBytes)} available; the managed copy and safety headroom require ${formatGiB(plan.logicalBytes + plan.safetyHeadroomBytes)}.`,
              "error",
              10000,
            );
            return true;
          }
          const confirmed = await askConfirm({
            id: "import-removable-confirm",
            title: "Import as This Mac's Removable Disk?",
            confirmLabel: "Import",
            opener: target,
            busy: () => store.storageBusy,
            body: `
              <p><strong>${escapeHtml(plan.diskName)}</strong> —
                ${escapeHtml(formatGiB(plan.logicalBytes))}, volume
                “${escapeHtml(plan.volume)}”.</p>
              <p class="ss-text-muted">SheepStation copies and verifies it inside the Mac bundle.
                The selected source stays untouched; guest writes affect only the managed copy.</p>`,
          });
          if (!confirmed) return true;
          await invoke("import_removable_disk", { id, path, confirmedFullCopy: true });
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast("Removable disk image imported as a verified managed copy", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not import removable disk: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "reconnect-removable-disk": {
        if (!id) return true;
        try {
          await invoke("reconnect_removable_disk", { id });
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast("Imported removable disk reconnected", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not reconnect removable disk: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "import-exchange-file": {
        if (!id) return true;
        const path = await pickFile("Import One File to the Removable Disk");
        if (!path) return true;
        try {
          const result = await invoke<{ guestName: string; bytes: number; sha256: string }>(
            "import_exchange_file",
            { id, path },
          );
          showToast(
            `Imported ${result.guestName} (${result.bytes.toLocaleString()} bytes, SHA-256 ${result.sha256.slice(0, 12)}…)`,
            "success",
            8000,
          );
        } catch (err) {
          showToast(`Could not import file: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "export-exchange-file": {
        if (!id) return true;
        const guestName = await askText({
          id: "export-exchange-file-prompt",
          title: "Export a File From the Removable Disk",
          label: "Filename on the Removable Disk",
          confirmLabel: "Choose Folder…",
          opener: target,
          busy: () => store.storageBusy,
          body: `
            <p>Type the exact name of a file at the top level of the Removable Disk.</p>
            <p class="ss-text-muted">Classic Mac OS filenames hold at most 31 characters.</p>`,
          validate: (value) => {
            if (value.length > 31) return "Classic Mac OS filenames hold at most 31 characters.";
            if (!/^[\x20-\x7e]+$/.test(value)) return "Use plain ASCII characters only.";
            if (value.includes(":")) return "A classic Mac OS filename cannot contain a colon.";
            return null;
          },
        });
        if (!guestName) return true;
        const folderResult = await openDialog({
          title: "Choose Export Folder",
          directory: true,
          multiple: false,
        });
        const destination = typeof folderResult === "string" ? folderResult : null;
        if (!destination) return true;
        try {
          const result = await invoke<{ hostPath: string; bytes: number; sha256: string }>(
            "export_exchange_file",
            { id, guestName, destination },
          );
          showToast(
            `Exported ${result.hostPath} (${result.bytes.toLocaleString()} bytes, SHA-256 ${result.sha256.slice(0, 12)}…)`,
            "success",
            8000,
          );
        } catch (err) {
          showToast(`Could not export file: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "insert-runtime-optical": {
        if (usesOs93SetupCd(store.vms.find((vm) => vm.id === id))) { showToast(OS93_DISC_GUIDANCE, "info"); return true; }
        if (!id || notifyIfUnclassicOpticalBlocked(id)) return true;
        const path = await pickFile("Insert Software", [
          {
            name: "Software",
            extensions: ["iso", "toast", "cdr", "dmg", "img", "dsk", "sit", "hqx", "zip", "sea", "bin", "cpt"],
          },
        ]);
        if (!path) return true;
        await stageAndInsert(id, path, { title: titleFromFileName(fileName(path)) });
        return true;
      }

      case "insert-guest-tools":
        if (id) await insertGuestTools(id);
        return true;

      case "detach-transient-sheepstation-disc":
        if (id) await detachTransientSheepstationDisc(id);
        return true;

      case "insert-software-folder": {
        if (!id || notifyIfUnclassicOpticalBlocked(id)) return true;
        const folder = await pickFolder("Insert a Folder of Mac Files");
        if (!folder) return true;
        await stageAndInsert(id, folder, { title: titleFromFileName(fileName(folder)) });
        return true;
      }

      case "show-catalog":
        if (id) await showCatalogModal(id);
        return true;

      case "show-classic-software":
        if (id) await showCatalogModal(id, { initialTab: "apps" });
        return true;

      case "create-work-disk": {
        if (!id) return true;
        const plan = workDiskPlan(await showWorkDiskModal(id, target));
        if (plan.action === "tell") {
          showToast(plan.message, "info", 4000);
          return true;
        }
        const { name, sizeMb } = plan.request;
        try {
          await withStorageBusy(id, plan.busyLabel, async () => {
            const result = await invoke<VolumeActionResult>("create_work_disk", {
              id,
              name,
              sizeMb,
            });
            store.vms = await loadVms();
            const status = await refreshWritableVolumes(id);
            const { message, tone, durationMs } = workDiskCreationToast(result, name, status);
            showToast(message, tone, durationMs);
            await emit("vm-updated", { id });
          }, "Formatting an HFS volume Mac OS can use.");
        } catch (err) {
          showToast(`Could not create the Work Disk: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "work-disk-attach": {
        if (!id) return true;
        const workDisk = workDiskVolume(id);
        if (!workDisk) {
          store.hooks.triggerVmAction("create-work-disk", id);
          return true;
        }
        await attachWritableVolume(id, workDisk.path);
        return true;
      }

      case "work-disk-detach": {
        if (!id) return true;
        const workDisk = workDiskVolume(id);
        if (workDisk) await detachWritableVolume(id, workDisk.path);
        return true;
      }

      case "attach-writable-disk-image": {
        if (!id) return true;
        const sourcePath = await pickFile("Attach Writable Disk Image", [
          { name: "Disk Images", extensions: ["dsk", "dmg", "img"] },
        ]);
        if (!sourcePath) return true;
        const label = volumeNameFor(titleFromFileName(fileName(sourcePath)));
        try {
          const incomingPath = await invoke<string>("resolve_writable_volume_path", {
            id,
            sourcePath,
            label,
          });
          const persistence = await resolveWritablePersistenceForAttach(
            id,
            incomingPath,
            label,
            target,
            false,
          );
          if (persistence.action === "tell") {
            showToast(persistence.message, "info", 4000);
            return true;
          }
          await withStorageBusy(id, `Attaching "${label}"…`, async () => {
            const result = await invoke<VolumeActionResult>("attach_local_writable_volume", {
              id,
              sourcePath,
              label,
              readOnly: false,
              sessionOnly: persistence.sessionOnly,
            });
            store.vms = await loadVms();
            await refreshWritableVolumes(id);
            await emit("vm-updated", { id });
            announceVolumeAction(
              result,
              persistence.sessionOnly
                ? `"${label}" is on its way to the Mac for this session only.`
                : `"${label}" is on its way to the Mac -- anything you do with it is kept.`,
            );
          }, "Copying your writable disk into this Mac's folder.");
        } catch (err) {
          showToast(`Could not attach that disk image: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "drop-files-on-volume": {
        const path = target.dataset.volume;
        if (!id || !path) return true;
        const files = await pickFiles("Choose Files to Copy onto This Disk");
        if (files.length === 0) return true;
        await copyFilesOntoVolume(id, path, files, target);
        return true;
      }

      case "hand-over-volume": {
        const path = target.dataset.volume;
        if (id && path) await handOverVolume(id, path, target);
        return true;
      }

      case "show-volume-folder": {
        const path = target.dataset.volume;
        const volume = id ? store.writableVolumesByVm.get(id)?.volumes.find((candidate) => candidate.path === path) : undefined;
        if (!volume?.handoverDir) return true;
        try {
          await invoke("reveal_volume_folder", { folder: volume.handoverDir });
        } catch (err) {
          showToast(`Could not open the folder: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      case "put-volume-back": {
        const path = target.dataset.volume;
        if (!id || !path) return true;
        let renamed: NameChange[] = [];
        try {
          renamed = await invoke<NameChange[]>("preview_put_back_name_changes", { id, path });
        } catch (err) {
          showToast(`Could not check this disk's filenames: ${errorMessage(err)}`, "error", 10000);
          return true;
        }
        if (renamed.length > 0) {
          const plan = renameOfferPlan(
            await showShortenNamesModal(renamed, "Rename and Put Back", target),
            renamed,
            "The disk is still open on this computer, and nothing was renamed.",
          );
          if (plan.action === "tell") {
            showToast(plan.message, "info", 5000);
            return true;
          }
          try {
            renamed = await invoke<NameChange[]>("apply_put_back_name_changes", { id, path });
          } catch (err) {
            if (errorCode(err) === "macroman_unencodable" || errorMessage(err).includes("cannot store in MacRoman")) {
              try {
                await withStorageBusy(id, "Putting the disk back…", async () => {
                  const result = await invoke<VolumeActionResult>("put_volume_back", { id, path });
                  announceVolumeAction(result);
                  store.vms = await loadVms();
                  await refreshWritableVolumes(id);
                  await emit("vm-updated", { id });
                }, "Checking the changed filenames and safely giving the unchanged disk back to the Mac.");
              } catch (recoveryErr) {
                showToast(`Could not put the disk back: ${errorMessage(recoveryErr)}`, "error", 10000);
              }
              store.requestRender();
              return true;
            }
            showToast(`Could not shorten those names: ${errorMessage(err)}`, "error", 10000);
            return true;
          }
        }
        try {
          await withStorageBusy(id, "Putting the disk back…", async () => {
            const result = await invoke<VolumeActionResult>("put_volume_back", { id, path });
            announceVolumeAction(result);
            if (renamed.length > 0) showToast(renameReport(renamed), "info", 10000);
            store.vms = await loadVms();
            await refreshWritableVolumes(id);
            await emit("vm-updated", { id });
          }, "Writing your changes back and giving the disk to the Mac.");
        } catch (err) {
          showToast(`Could not put the disk back: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "retry-retained-put-back": {
        const path = target.dataset.volume;
        if (!id || !path) return true;
        try {
          await withStorageBusy(id, "Retrying saved changes…", async () => {
            const result = await invoke<VolumeActionResult>("retry_retained_put_back", { id, path });
            announceVolumeAction(result);
            store.vms = await loadVms();
            await refreshWritableVolumes(id);
            await emit("vm-updated", { id });
          }, "Checking every filename before taking the disk from the Mac again.");
        } catch (err) {
          showToast(`Could not retry the saved changes: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "discard-retained-handover": {
        const path = target.dataset.volume;
        if (!id || !path || !await askConfirm({
          id: "discard-retained-handover-confirm",
          title: "Discard Saved Changes?",
          confirmLabel: "Discard Saved Changes",
          destructive: true,
          opener: target,
          busy: () => store.storageBusy,
          body: `<p>This permanently deletes the saved host changes for this disk. They will not be copied to the Mac and cannot be recovered.</p><p class="ss-text-muted">The disk currently on the Mac is left unchanged. After discarding, you may remove the disk or delete this Mac.</p>`,
        })) return true;
        try {
          await withStorageBusy(id, "Discarding saved changes…", async () => {
            await invoke("discard_retained_handover", { id, path });
            store.vms = await loadVms();
            await refreshWritableVolumes(id);
            await emit("vm-updated", { id });
          }, "Removing the preserved host changes for this disk.");
          showToast("Saved host changes discarded; the disk on the Mac was not changed.", "success", 7000);
        } catch (err) {
          showToast(`Could not discard the saved changes: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "attach-writable-volume": {
        const path = target.dataset.volume;
        if (id && path) await attachWritableVolume(id, path);
        return true;
      }

      case "detach-writable-volume": {
        const path = target.dataset.volume;
        if (id && path) await detachWritableVolume(id, path);
        return true;
      }

      case "forget-writable-volume": {
        const path = target.dataset.volume;
        if (!id || !path) return true;
        const label = volumeLabelFor(id, path);
        const forget = forgetVolumePlan(await showForgetVolumeModal(label, target));
        if (forget.action === "tell") {
          showToast(forget.message, "info", 4000);
          return true;
        }
        try {
          await withStorageBusy(
            id,
            forget.deleteImage ? `Deleting "${label}"…` : `Removing "${label}"…`,
            async () => {
              const result = await invoke<VolumeActionResult>("forget_writable_volume", {
                id,
                path,
                deleteImage: forget.deleteImage,
              });
              announceVolumeAction(result, forget.success);
              store.vms = await loadVms();
              await refreshWritableVolumes(id);
              await emit("vm-updated", { id });
            },
            forget.deleteImage
              ? "Removing this disk from the Mac and deleting its image file."
              : "Disconnecting this disk from the Mac while keeping its image file.",
          );
        } catch (err) {
          showToast(`Could not disconnect that disk: ${errorMessage(err)}`, "error", 10000);
        }
        store.requestRender();
        return true;
      }

      case "eject-runtime-optical": {
        if (usesOs93SetupCd(store.vms.find((vm) => vm.id === id))) { showToast(OS93_DISC_GUIDANCE, "info"); return true; }
        if (!id) return true;
        const expectedPath = store.vms.find((vm) => vm.id === id)?.runtime_optical_media;
        if (!expectedPath) return true;
        try {
          const live = store.runningVmIds.has(id);
          const run = live
            ? (await invoke<Record<string, { runId: number }>>("get_vm_launch_times"))[id]
            : undefined;
          if (live && !run) throw new Error("The Mac stopped. Check the drive and try again.");
          if (live && !await confirmForceEject(target)) return true;
          await invoke("eject_runtime_optical", { id, expectedPath, expectedRunId: run?.runId });
          store.vms = await loadVms();
          await emit("vm-updated", { id });
          showToast("Disc ejected", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not eject disc: ${errorMessage(err)}`, "error", 10000);
        }
        return true;
      }

      default:
        return false;
  }
}

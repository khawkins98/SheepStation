import {
  DEBUG_ENV_KEYS,
  VM_DEBUG_ENV_UPDATED_EVENT,
  debugEnvStorageKey,
  filterDebugEnvVars,
  readStoredDebugEnvRecord,
  writeDebugEnvVars,
  type DebugEnvUpdatedPayload,
} from "./shared/debug-env";
import { invoke } from "@tauri-apps/api/core";
import { listen, emit } from "@tauri-apps/api/event";
import { openDialog } from "./native-dialog";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import { getCurrentWebview } from "@tauri-apps/api/webview";
import { open as openExternal } from "@tauri-apps/plugin-shell";
import {
  availableMonitors,
  getCurrentWindow,
  primaryMonitor,
} from "@tauri-apps/api/window";
import html2canvas from "html2canvas";
import {
  handleLibrarySamePidRestart,
  handleSettingsSamePidRestart,
  systemDiskLabel,
} from "./shared/console-resources.ts";
import {
  applyTextIfChanged,
  formatFrontAppDisplay,
  parseUiSnapshotFrontApp,
} from "./shared/front-app.ts";
import {
  decisionKeyAction,
  renderConsoleCloseDecision,
  renderConsolePowerDecision,
  type ConsoleCloseDecision,
  type ConsolePowerDecision,
} from "./shared/console-decisions.ts";
import { requestSoftwareCancellation } from "./shared/software-cancellation.ts";
import { nativeSystemTarget } from "./shared/native-system-target.ts";
import { RunningPoller } from "./shared/running-poll.ts";
import { NATIVE_NVRAM_RESET_CONFIRM, NATIVE_NVRAM_CONFIRM, NATIVE_NVRAM_DUPLICATE_NOTE, NATIVE_NVRAM_RESTORE_NOTE, NATIVE_NVRAM_LABEL, NATIVE_NVRAM_NOTE, nativeNvramConfirmFor, nativeNvramRequestValue, nativeNvramSettingState, nativeNvramUnavailableReason } from "./shared/native-nvram-choice.ts";
import { bindWizardSystemTarget, oldWorldTargetLabel } from "./shared/wizard-system-target.ts";
import { DEFAULT_WIZARD_TARGET, isWizardTargetReselect, wizardHasProgress } from "./shared/wizard-progress.ts";
import { workspaceIcon } from "./shared/workspace-icons.ts";

import {
  escapeAttr,
  escapeCssValue,
  escapeHtml,
} from "./shared/escape.ts";
import { engineWarning, renderEngineWarningBanner, renderQuarantineBanner } from "./shared/engine-warning.ts";
import {
  filterAndSortMacs,
  mergeProfileMediaHealth,
  renderLaunchRecoveryBanner,
  renderMediaHealthBadge,
  type LibrarySortOrder,
  type LibraryTargetFilter,
  type MediaHealthSummary,
} from "./shared/library-ux.ts";
import {
  displayResolution,
  fileName,
  formatElapsed,
  formatGiB,
  formatMb,
} from "./shared/format.ts";
import { showToast } from "./shared/toast.ts";
import {
  buildPrintSavedToastActions,
  renderPrintToHostModalBody,
  selectedCupsPrinterFromSelect,
} from "./shared/print-actions.ts";
import {
  guestToolsInsertedMessage,
  GuestToolsAfterInstall,
  offerGuestToolsAtFinish,
  offerUpdatesAtFinish,
  setupDiscChoices,
  type SetupDisc,
  guestToolsReadiness,
  shouldPromptGuestTools,
  type GuestToolsStatus,
} from "./shared/guest-tools.ts";
import {
  CLASSIC_SOFTWARE_ADDONS_NOTE,
  CLASSIC_SOFTWARE_INSERTED_TOAST,
  CLASSIC_SOFTWARE_LINKS_NOTE,
  CLASSIC_SOFTWARE_MODAL_NOTE,
  CLASSIC_SOFTWARE_MOUNTED_TOAST,
  CLASSIC_SOFTWARE_THEMES_NOTE,
  CLASSIC_SOFTWARE_VOLUME_NAME,
  SOFTWARE_LIBRARY_TABS,
  classicSoftwareItemBadges,
  classicSoftwareLinkOutBadge,
  classicSoftwareOccupiedNotice,
  classicSoftwarePrepareButtonLabel,
  classicSoftwareSelectionMatchesDefaults,
  classicSoftwareTabSelectionSummary,
  defaultClassicSoftwareSelection,
  groupClassicSoftwareEntries,
  identifyFailedClassicSoftwareItem,
  isOpticalDriveOccupiedError,
  isSelectableSoftwareTab,
  resolveInitialClassicSoftwareSelection,
  resolveInitialSoftwareLibraryTab,
  selectedClassicSoftwareIds,
  type ClassicSoftwareGroups,
  type FailedClassicSoftwareItem,
  type SoftwareLibraryTab,
} from "./shared/classic-software.ts";
import { ConsoleResizeCoordinator, ConsoleResizeSessions, resizeInProgress, mayRequestDisplayResize, parseDisplayResizeState, type DisplayResizeState, type DisplayResizeChoice } from "./shared/console-resize.ts";
import { GuestScreenObservations } from "./shared/guest-screen.ts";
import { renderDisclosure } from "./shared/disclosure.ts";
import { JIT_CACHE_NOTICE, shouldShowJitCacheNotice } from "./shared/jit-cache-notice.ts";
import {
  admissionTimeoutView,
  startCountdown,
  transportStatusView,
  type LaunchQueueState,
} from "./shared/console-status.ts";
import { pickFile, pickFiles, pickFolder } from "./shared/pick-file.ts";
import { chooseDropTargetVm } from "./shared/drop-target.ts";
import {
  classifyOpenedPath,
  dispatchSpecialOpenedPath,
  type MacPointerOpenResult,
  type SheepvmImportResult,
  type SheepvmInspectResult,
} from "./shared/open-dispatch.ts";
import {
  libraryWritableAvailability,
  needsWritablePersistencePrompt,
  strandedVolumeMessage,
  volumeActionToast,
  volumeIsStranded,
  volumeStateLabel,
  workDiskCreationToast,
  type VolumeActionResult,
  type WritableVolumesStatus,
} from "./shared/writable-volumes.ts";
import { catalogResolutionOutcome, type CatalogResolution } from "./shared/catalog-outcome.ts";
import {
  discTitleFor,
  rememberDiscTitle,
  titleFromFileName,
  volumeNameFor,
  type DiscTitleRecord,
} from "./shared/disc-titles.ts";
import { humanizeStageError } from "./shared/stage-error.ts";
import { describeMediaRefusal, INSTALLER_MEDIA_GUIDE_URL } from "./shared/media-refusal.ts";
import { projectFileUrl } from "./shared/project-links.ts";
import { renderInstallCallout } from "./shared/install-callouts.ts";
import {
  INITIALIZE_REVIEW_LINE,
  freshDiskReviewStatus,
} from "./shared/initialize-notice.ts";
import {
  ShutdownStallTracker,
  renderShutdownStallNotice,
  type ShutdownWatchView,
} from "./shared/shutdown-stall.ts";
import {
  HangWatchTracker,
  renderHangWatchNotice,
} from "./shared/hang-watch.ts";
import {
  cpuSpeedLabel,
  normalizeCpuSpeedPct,
} from "./settings/cpu-speed.ts";
import {
  DEFAULT_SYSTEM_DISK_GIB,
  FALLBACK_SYSTEM_DISK_GIB_CHOICES,
  acceptSystemDiskChoices,
  normalizeSystemDiskGiB,
  replaceCapacitySummary,
  systemDiskSizeNote,
  systemDiskSizeOptions,
} from "./shared/system-disk-size.ts";
import { bootMediaPrompt } from "./shared/boot-media-prompt.ts";
import {
  explainedErrorText,
  explainImportSettingsError,
  explainMediaError,
  explainStartError,
  startErrorBanner,
  startErrorDialog,
} from "./shared/action-errors.ts";

/**
 * Where to get the emulator this app drives. NewSheep's README, not a generic SheepShaver page:
 * the managed Mac OS 9.2.2 path (media-supplied ROM, native read-only installer, `sheep` runtime)
 * is built and tested only against NewSheep's own build, so sending a newcomer to an upstream
 * download pointed them at a binary nobody has qualified with this app.
 */
const EMULATOR_BUILD_GUIDE_URL = projectFileUrl("SheepStation/DEVELOPMENT.md#build-the-engine-and-development-app");
import { attemptModalClose, isModalCloseBlocked, type ModalCloseOrigin } from "./shared/modal-busy-guard.ts";
import {
  WORK_DISK_NAME_MAX,
  validateWorkDiskForm,
  workDiskLimits,
  workDiskPlan,
  type WorkDiskLimits,
  type WorkDiskRequest,
} from "./shared/work-disk-form.ts";
import { openModal, rememberOpener, wireModalChoice, type ModalShell } from "./shared/modal-shell.ts";
import {
  renderAcknowledgementsBody,
  renderAcknowledgementsPackagesHtml,
  renderAcknowledgementsSearchStatus,
  type ThirdPartyAcknowledgements,
} from "./shared/acknowledgements.ts";
import { resolutionPreview, colourLabel } from "./shared/resolution-preview.ts";
import {
  NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
  wizardDisplaySummary,
  wizardTargetSummary,
} from "./shared/graphics-start-choice.ts";
import { setPopupExpanded } from "./shared/opener.ts";
import { startBlockedAttributes } from "./shared/start-blocked.ts";
import { renderDropZone } from "./shared/drop-zone.ts";
import { offersUnclassic, wantsUnclassic, unclassicStep, type Kit } from "./shared/wizard-unclassic.ts";
import { attachUnclassicSettingsWindow, UNCLASSIC_PENDING_CLOSE_MESSAGE } from "./shared/unclassic-settings.ts";
import { renderWizardNav, setupStepOrder, setupStepMove, setupCanRevisit } from "./shared/wizard-chrome.ts";
import { REFUSALS } from "./shared/refusals.ts";
import { askConfirm, askText, renderConfirmActions } from "./shared/ask.ts";
import { offerCopy, renderOfferActions, runSoftwareUpdateOffers, type OfferAnswer, type ScheduleOffer } from "./shared/software-update-offer.ts";
import { canRestartMac, powerActions } from "./shared/power-actions.ts";
import { releaseChord } from "./shared/release-chord.ts";
import { lockButtonTitle } from "./shared/console-pointer-lock.ts";
import {
  buildRestoredConsoleWindowState,
  buildSdl3ChromePayload,
  formatSdl3CpuLabel,
  formatSdl3WindowTitle,
  parseSdl3CpuPercent,
  partitionSdl3DroppedPaths,
  planSdl3NoWorkDiskDrop,
  sdl3WindowFramePayload,
} from "./shared/sdl3-console.ts";
import { shouldResendMenuState } from "./shared/menu-sync.ts";
import { renameOutcome } from "./shared/rename.ts";
import { bindMatchDeviceDisplay, customScreenPreference } from "./settings/custom-resolution.ts";
import { normalizeCpuClockMhz } from "./settings/cpu-clock.ts";
import { normalizeDiskTransferMode } from "./settings/disk-transfer-mode.ts";
import { diskSummary, renderSheepAppsEntry, RUNTIME_STEPS, UPDATE_STEPS, type DiskService } from "./settings/guest-services.ts";
import { hardwareSummary, renderHardwarePage, unclassicSummary } from "./settings/hardware-pages.ts";
import { renderMacSettingsPanel } from "./settings/mac-settings-panel.ts";
import { settingsHelpContent } from "./settings/context-help.ts";
import { unclassicActions, unclassicSettings, type UnclassicRuntimeStatus } from "./settings/unclassic.ts";
import { formatCacheSize } from "./settings/app-settings.ts";
import { actionForMenuCommand, libraryMenuAction } from "./shared/menu-commands.ts";
import { parseGuestSettingsAction } from "./shared/guest-settings.ts";
import { deviceActivityText, deviceMenu, deviceMenuItems, deviceMenuMechanism, DEVICE_NAMES, renderDeviceMenuHtml, updateConsoleWorkDisk, type DeviceKind } from "./shared/device-menus.ts";
import { renderAppSettings, type AppSettingsContext, type EmulatorEngineStatus, type StagedCacheStatus } from "./settings/app-settings.ts";
import { bindRuntimeToggles } from "./settings/runtime-toggle.ts";
import {
  forgetVolumePlan,
  handOverPlan,
  writablePersistencePlan,
  type ForgetVolumeChoice,
  type WritablePersistenceChoice,
  type WritablePersistencePlan,
} from "./shared/volume-dialogs.ts";
import {
  renameOfferLines,
  renameOfferPlan,
  renameOfferSummary,
  renameReport,
  stagedRenameReport,
  type NameChange,
} from "./shared/hfs-names.ts";
import { GuestVmStatusCache } from "./shared/guest-vm-status-cache.ts";
import { measuredPercent, progressDetail, type StageProgress } from "./shared/stage-progress.ts";
import {
  parseStoredConsoleWindowState,
  logicalConsoleFrame,
  planConsoleWindowRestore,
  type StoredConsoleWindowState,
} from "./shared/console-window-state.ts";
import {
  getPref,
  loadVmPrefs,
  prefsLoadedFor,
  setPrefsLoadedFor,
} from "./settings/prefs-cache.ts";
import {
  machineTargetSummary,
  newWorldInstallPhase,
  opticalDeviceReadiness,
  startupInstallerPath,
} from "./shared/vm-state.ts";
import {
  normalizeAdbPollHz,
  normalizeMouseGrabScale,
  vdeHostStatusText,
  type VdeHostStatus,
} from "./settings/sections.ts";
import { renderInspectorWindow } from "./inspector/window.ts";
import { VdeLaunchNotice, type VdeLaunchReport } from "./shared/vde-launch-notice.ts";
import {
  NEW_CLASSIC_DELETE_CONFIRM,
  NEW_CLASSIC_REVERT_CONFIRM,
  NEW_CLASSIC_WARNING,
  currentSystemArchitecture,
  resolveSystemArchitectureChange,
  type SystemArchitecture,
} from "./settings/system-architecture.ts";
import { renderRunsWindow } from "./runs/window.ts";
import { OPEN_SHEEP_APPS_EVENT, renderHelpWindow } from "./help/window.ts";
import {
  guestVmChoice,
  planLegacyGuestVmMigration,
  resolveGuestVmChange,
  withoutGuestVmPair,
} from "./settings/guest-vm-choice.ts";
import {
  findActiveSuspendedSnapshot,
  formatSnapshotActionError,
  primaryLaunchButtonLabel,
  renderSnapshotsSection,
  runningSnapshotActions,
  snapshotDisplayTitle,
} from "./shared/snapshots.ts";
import type {
  BackupPlan,
  DiskBackup,
  EmulatorStatus,
  ExchangeDiskPlan,
  GuestVmRuntimeStatus,
  ImportPlan,
  MachineTypeStatus,
  RomInfo,
  ClassicSoftwareEntry,
  Sdl3ConsoleEventEnvelope,
  SnapshotSummary,
  SystemDiskPreformatCheck,
  TargetSupport,
  HostMediaDevicesSnapshot,
  MediaCaptureStatus,
  VmProfile,
  WindowFrame,
} from "./shared/ipc-types.ts";

/** Keep activity hooks on the wrapper: the class reflects measured disk activity. */
function consoleDeviceIcon(kind: "disk" | "optical"): string {
  return `<span class="console-device-status__icon" aria-hidden="true">${workspaceIcon(kind === "disk" ? "system-disk" : "optical", 20)}</span>`;
}

const ALL_SETTINGS_SECTIONS = [
  ["general", "Mac Name", "⌂", "This Mac"],
  ["memory", "Mac Memory", "▥", "Hardware"],
  ["system-disk", "Drive 1 · System Disk", "▤", "Hardware"],
  ["work-disk", "Drive 2 · Work Disk", "▤", "Hardware"],
  ["optical", "CD/DVD", "◎", "Hardware"],
  ["guest-services", "Guest Services", "◇", "Connectivity"],
  ["shared-folder", "Shared Folders", "▱", "Connectivity"],
  ["input", "Mouse & Keyboard", "↖", "Hardware"],
  ["network", "Networking", "⇄", "Connectivity"],
  ["sound", "Sound", "♪", "Hardware"],
  ["display", "Display", "▣", "Hardware"],
  ["pram", "PRAM", "◇", "Hardware"],
  ["unclassic", "UnClassic", "▣", "Connectivity"],
  ["storage", "Storage & Recovery", "▤", "Support"],
  ["compatibility", "ROM & Compatibility", "◇", "Support"],
  ["advanced", "Advanced", "⚙", "Support"],
  ["debug", "Diagnostics", "◇", "Support"],
] as const;

/** The sections this user can reach. Diagnostics is developer-only. */
// Each configuration window is bound to one Mac. Ignore late replies from older polls.
let diskService: DiskService | null | undefined;
let diskRequest = 0;
async function refreshDiskService(id: string, action?: string, token?: string, folder?: string) {
  const request = ++diskRequest;
  let next: DiskService | null = null;
  try {
    if (runningVmIds.has(id)) {
      next = await invoke<DiskService | null>("guest_services_status", { id, action, token, folder });
      if (action === "save") showToast("Saved SheepDisk.txt", "success");
    }
  } catch (error) {
    if (action) {
      showToast(String(error), "error");
      return;
    }
  }
  if (request !== diskRequest || id !== selectedVmId || JSON.stringify(next) === JSON.stringify(diskService)) return;
  diskService = next;
  if (settingsSection === "guest-services") render();
  else {
    const label = document.querySelector('[data-section="guest-services"] small');
    if (label) label.textContent = diskSummary(next, runningVmIds.has(id));
  }
}

function settingsSections(): ReadonlyArray<readonly [string, string, string, string]> {
  return ALL_SETTINGS_SECTIONS.filter(([key]) => key !== "debug" || developerToolsEnabled);
}



const vmScreenshots: Map<string, string> = new Map();

type View = "library" | "wizard" | "settings" | "app-settings";

let currentView: View = "library";
let vms: VmProfile[] = [];
let selectedVmId: string | null = null;
let libraryQuery = "";
let libraryTargetFilter: LibraryTargetFilter = "all";
let librarySortOrder: LibrarySortOrder = "default";
const vmMediaHealth = new Map<string, MediaHealthSummary>();
const vmMediaHealthInFlight = new Set<string>();
let runningVmIds: Set<string> = new Set();
const sleepingVmIds: Set<string> = new Set();
const snapshotsByVm = new Map<string, SnapshotSummary[]>();
const snapshotsLoadedForVm = new Set<string>();
const snapshotBusyByVm = new Map<string, string>();
const snapshotRaiseLibraryOnError = new Set<string>();
const snapshotResyncRtcByVm = new Map<string, boolean>();
const sdl3HostAudioQuietByVm = new Map<string, boolean>();
const sdl3FullscreenByVm = new Map<string, boolean>();
const sdl3SeamlessByVm = new Map<string, boolean>();
const mediaCaptureByVm = new Map<string, MediaCaptureStatus>();
let hostMediaDevicesSnapshot: HostMediaDevicesSnapshot | null = null;
let hostMediaDevicesLoading = false;
let hostMediaDevicesLastFetchedAt = 0;
const sdl3ResolutionLocked = new Set<string>();
const sdl3MouseGrabbedByVm = new Map<string, boolean>();
const sdl3CpuPctByVm = new Map<string, number>();
const sdl3LastChromeJsonByVm = new Map<string, string>();
const sdl3WindowTitleByVm = new Map<string, string>();
const sdl3RestoredFrameVms = new Set<string>();
const sdl3ResizeSessions = new ConsoleResizeSessions();
const sdl3ResizeStateByVm = new Map<string, DisplayResizeState | null>();
const sdl3GuestScreens = new GuestScreenObservations();
const sdl3FrontAppInFlight = new Map<string, symbol>();
const sdl3ClosePendingVms = new Set<string>();
let isAssistantWindow = false;
let assistantCloseAuthorized = false;
let assistantInitialized = false;
/** Per-Mac launch-queue state from the supervisor (dogfood item 5); absent = not queued. */
const launchQueueByVm = new Map<string, LaunchQueueState>();
/** #3013: per-Mac pending Shut Down from the supervisor, and what this window last showed. */
const shutdownStalls = new ShutdownStallTracker();

/** #3013: the stall notice for `vmId` now, or "" (nothing pending, or not yet past the bound). */
function shutdownStallNoticeFor(vmId: string, name: string, placement: "console" | "library"): string {
  if (!runningVmIds.has(vmId)) return "";
  return renderShutdownStallNotice(vmId, shutdownStalls.view(vmId, name, Date.now()), placement);
}

/**
 * #3013: refresh `vmId`'s pending Shut Down; true when the window must re-render. The reply
 * belongs to the CURRENT run, so a same-PID Restart answers null and clears it.
 */
async function refreshShutdownWatch(vmId: string): Promise<boolean> {
  const watch = await invoke<ShutdownWatchView | null>("get_shutdown_watch", { id: vmId }).catch(() => undefined);
  if (watch === undefined) return false;
  const name = vms.find((vm) => vm.id === vmId)?.name ?? "This Mac";
  return shutdownStalls.update(vmId, name, watch, Date.now());
}

const hangWatches = new HangWatchTracker();

function hangWatchNoticeFor(vm: VmProfile, placement: "console" | "library"): string {
  if (!runningVmIds.has(vm.id) || sleepingVmIds.has(vm.id)) return "";
  return renderHangWatchNotice(vm.id, hangWatches.view(vm.id, canRestartMac(vm)), placement);
}
/**
 * #2979: Macs whose last start was refused because the bounded boot-admission wait ran out, with
 * the launcher's last report. Cleared by the next Start. The Console says "did not start" instead
 * of a plain "stopped"; the Library raises its launch-recovery banner.
 */
const admissionTimeoutByVm = new Map<string, LaunchQueueState>();
let uiTestLaunchFailuresRemaining = 0;
let wizardStep = 0;
let wizardBusy = false;
let wizardError = "";
let focusWizardHeading = false;
let pendingFocusSelector = "";
let closeActiveVmActionsMenu: ((restoreFocus: boolean) => void) | null = null;
let wizardState = {
  kit: "absent" as Kit,
  installUnclassic: true,
  machineTarget: "" as "" | "oldworld" | "newworld",
  targetReady: null as boolean | null,
  targetDetail: "",
  mediaReady: null as boolean | null,
  mediaDetail: "",
  preformatReady: null as boolean | null,
  // Fresh Install system disk size (GiB) and the host-space refusal for it, if any.
  systemDiskGiB: DEFAULT_SYSTEM_DISK_GIB,
  systemDiskSizeError: "",
  importPlan: null as ImportPlan | null,
  romPath: "",
  // Set when the user supplies their own New World ROM instead of the verified one.
  romOverride: false,
  romStatus: "" as "" | "verified" | "accepted" | "error",
  romName: "",
  diskPath: "",
  diskMode: "create" as "create" | "existing",
  diskSizeGb: 2,
  cdPath: "",
  // Persistent-target request, NewWorld only. "none" preserves
  // today's plain-media behavior exactly.
  targetDiskMode: "none" as "none" | "create" | "existing",
  targetDiskPath: "",
  targetDiskSizeGb: 2,
  vmName: "My Mac",
  ramMb: 256,
  screen: "win/800/600",
  osTarget: "",
  // Whether the "Advanced: older Mac OS releases" fold on step 1 is open. render() rebuilds
  // #app from strings, so a <details> the user opened would otherwise snap shut on the next
  // repaint (for example when the New World support check answers).
  advancedTargetsOpen: false,
  // #2681: Remember PRAM settings. Ticked by default; sent only where it is offered.
  nativeNvram: true,
};

let settingsMediaCheck: {
  vmId: string;
  state: "checking" | "valid" | "error";
  detail: string;
} | null = null;

/**
 * This Mac's writable volumes (#1012), as the last `get_writable_volumes` answered.
 *
 * Polled rather than pushed, and the poll is what makes the feature converge: only one
 * volume rides in on the launch environment, the rest are presented by the backend when
 * it sees the `.Disk` driver open, and a volume Mac OS has not mounted yet simply shows
 * as still arriving at the next poll. Nothing here runs a fixed step sequence against
 * the guest.
 */
const writableVolumesByVm = new Map<string, WritableVolumesStatus>();

/**
 * When each disk was first seen occupying a drive Mac OS had not mounted, per path.
 *
 * Kept here rather than in the backend because the check has to be FREE: it runs on a
 * poll, and a backend that blocked on the guest to answer it would reintroduce the freeze
 * the borrowed-client change removed.
 */
const volumeUnmountedSince = new Map<string, number>();

/**
 * Take back a disk Mac OS accepted onto a drive and then never mounted.
 *
 * Measured twice on separate boots: the volume never gets a VCB, the shipped mount
 * producer spends its three per-drive attempts, Mac OS raises its unreadable-disk dialog,
 * and the Finder goes modal for the rest of the session. Leaving the drive occupied by a
 * medium Mac OS has already refused is what keeps that dialog coming, so the disk is
 * taken away again and the user is told plainly -- rather than being left with a Mac that
 * looks broken and a disk that never appears.
 */
async function recoverStrandedVolumes(id: string, status: WritableVolumesStatus): Promise<void> {
  const now = Date.now();
  const live = new Set(status.volumes.map((volume) => volume.path));
  for (const path of [...volumeUnmountedSince.keys()]) {
    if (!live.has(path)) volumeUnmountedSince.delete(path);
  }
  for (const volume of status.volumes) {
    const unmounted = status.measured && volume.present && volume.mountState === "not-mounted";
    if (!unmounted) {
      volumeUnmountedSince.delete(volume.path);
      continue;
    }
    const since = volumeUnmountedSince.get(volume.path) ?? now;
    volumeUnmountedSince.set(volume.path, since);
    if (!volumeIsStranded(volume, status, since, now)) continue;
    volumeUnmountedSince.delete(volume.path);
    let recovered = false;
    try {
      const result = await invoke<VolumeActionResult>("detach_writable_volume", {
        id, path: volume.path,
      });
      recovered = result.ok;
    } catch {
      recovered = false;
    }
    showToast(strandedVolumeMessage(volume.label, recovered), "error", 15000);
    await refreshWritableVolumes(id);
  }
}

async function refreshWritableVolumes(id: string): Promise<WritableVolumesStatus | null> {
  try {
    const status = await invoke<WritableVolumesStatus>("get_writable_volumes", { id });
    writableVolumesByVm.set(id, status);
    return status;
  } catch {
    // A Mac that is mid-launch has no RPC socket yet. That is "not measured", and the
    // pane already says so rather than claiming anything about the disks themselves.
    return writableVolumesByVm.get(id) ?? null;
  }
}

/** Refresh and repaint the Disks & CDs pane if it is what is on screen. */
async function refreshWritableVolumesAndRender(id: string): Promise<void> {
  const status = await refreshWritableVolumes(id);
  if (status) await recoverStrandedVolumes(id, status);
  render();
}

function writableVolumesFor(id: string | null): WritableVolumesStatus | null {
  return id ? writableVolumesByVm.get(id) ?? null : null;
}

let writableVolumesCounter = 0;
let openWorkDiskMenu: { vmId: string; html: () => string; refresh: (html: string) => boolean } | null = null;

/** This Mac's Work Disk, as the last poll saw it. There is at most one. */
function workDiskVolume(id: string | null) {
  return writableVolumesFor(id)?.volumes.find((volume) => volume.kind === "work-disk") ?? null;
}

/**
 * Console statusbar label for the Work Disk slot.
 *
 * Uses `volumeStateLabel` rather than raw `present` so attaching is never collapsed with
 * mounting, handed-over disks report `On this computer`, and unmeasured runs stay honest.
 */
function workDiskStatusText(vm: VmProfile, isRunning: boolean): string {
  const status = writableVolumesFor(vm.id);
  const workDisk = workDiskVolume(vm.id);
  if (workDisk) {
    const label = volumeStateLabel(workDisk, {
      running: isRunning,
      measured: status?.measured ?? false,
    });
    return label.charAt(0).toUpperCase() + label.slice(1);
  }
  const manifestWorkDisk = vm.writable_volumes?.find((volume) => volume.kind === "work-disk");
  if (!status && manifestWorkDisk) {
    const label = volumeStateLabel(
      {
        path: manifestWorkDisk.path,
        kind: manifestWorkDisk.kind,
        label: manifestWorkDisk.label,
        readOnly: manifestWorkDisk.read_only,
        attachAtStart: manifestWorkDisk.attach_at_start,
        handedOver: Boolean(manifestWorkDisk.handover_dir),
        handoverDir: manifestWorkDisk.handover_dir ?? null,
        retainedHandoverDir: manifestWorkDisk.retained_handover_dir ?? null,
        bytes: manifestWorkDisk.bytes,
        present: false,
        mountState: "unknown",
        hostWindow: false,
        drive: 0,
        volumeName: manifestWorkDisk.label,
      },
      { running: isRunning, measured: false },
    );
    return label.charAt(0).toUpperCase() + label.slice(1);
  }
  if (status && !status.supported) return "Unavailable";
  return "Not created";
}

/**
 * What to call a disk in a dialog about it. The row already shows this label, so naming the disk
 * in the question is what makes a dialog about "this disk" answerable when several are listed.
 */
function volumeLabelFor(id: string, path: string): string {
  return writableVolumesFor(id)?.volumes.find((volume) => volume.path === path)?.label
    ?? "this disk";
}

/**
 * Ask for a Work Disk's name and size, in one in-app dialog.
 *
 * Replaces two `window.prompt()` calls that could never have run -- see modal-shell.ts for the
 * measurement and the reason no native dialog works in this webview. The old handler's first
 * line was `if (name === null) break;`, so "Create Work Disk…" was inert from the day it shipped.
 *
 * One dialog, not two in sequence: the prompt flow made you commit to a name before it would
 * even tell you the size range, and cancelling the second box threw the first answer away.
 *
 * Resolves with what to create, or `null` if it was dismissed. Both endings are decisions the
 * caller must act on; see `workDiskPlan`.
 */
function showWorkDiskModal(vmId: string, opener: HTMLElement | null): Promise<WorkDiskRequest | null> {
  const limits = workDiskLimits(writableVolumesFor(vmId));
  return openModal<WorkDiskRequest | null>({
    id: "work-disk-modal",
    title: "Create a Work Disk",
    cancelValue: null,
    opener,
    busy: () => storageBusy,
    body: `
      <p class="ss-text-muted">A Work Disk is a second hard drive for this Mac. It keeps what you
        put on it, and it works at the same time as an inserted disc.</p>
      <div class="form-group">
        <label for="work-disk-name">Name on the Mac's desktop</label>
        <input class="input" id="work-disk-name" type="text" value="Work Disk"
          maxlength="${WORK_DISK_NAME_MAX}" autocomplete="off" spellcheck="false"
          aria-describedby="work-disk-name-hint">
        <p class="ss-text-muted" id="work-disk-name-hint">Up to ${WORK_DISK_NAME_MAX} characters -- the longest name Mac OS accepts for a disk.</p>
      </div>
      <div class="form-group">
        <label for="work-disk-size">Size in MB</label>
        <input class="input" id="work-disk-size" type="text" inputmode="numeric"
          value="${escapeAttr(String(limits.defaultMb))}" autocomplete="off"
          aria-describedby="work-disk-size-hint">
        <p class="ss-text-muted" id="work-disk-size-hint">Between ${formatMb(limits.minMb)} MB and ${formatMb(limits.maxMb)} MB. The space is taken from this computer's disk as the Mac uses it.</p>
      </div>
      <p class="modal-panel__error" role="alert" hidden></p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="create">Create Work Disk</button>
      </div>`,
    onSubmit: (shell) => submitWorkDiskForm(shell, limits),
    wire: (shell) => {
      // Not wireModalChoice: that finishes with a value decided up front, and this button's
      // value is not known until the fields validate. It may also legitimately do nothing (leave
      // the dialog up with an error), which no plain choice button ever does.
      shell.query<HTMLElement>('[data-modal="create"]')!.addEventListener("click", () => {
        if (shell.isBlocked()) return;
        submitWorkDiskForm(shell, limits);
      });
      for (const field of ["#work-disk-name", "#work-disk-size"]) {
        // Clear a rejection as soon as the person starts addressing it, so the message describes
        // the field as it is now rather than as it was one keystroke ago.
        shell.query<HTMLInputElement>(field)?.addEventListener("input", () => {
          const error = shell.query<HTMLElement>(".modal-panel__error");
          if (error) error.hidden = true;
        });
      }
      return shell.query<HTMLInputElement>("#work-disk-name");
    },
  });
}

/**
 * Validate and either finish the dialog or report back into it.
 *
 * The dialog stays up with what was typed still in it. Reporting a bad size only after the box
 * had gone -- and making you retype the name to try again -- is what the prompt flow did.
 */
function submitWorkDiskForm(shell: ModalShell<WorkDiskRequest | null>, limits: WorkDiskLimits): void {
  const nameField = shell.query<HTMLInputElement>("#work-disk-name")!;
  const sizeField = shell.query<HTMLInputElement>("#work-disk-size")!;
  const errorEl = shell.query<HTMLElement>(".modal-panel__error")!;
  const result = validateWorkDiskForm(nameField.value, sizeField.value, limits);
  if (!result.ok) {
    errorEl.textContent = result.message;
    errorEl.hidden = false;
    // shell.focus, not field.focus(): this runs from the Create button's click handler, and
    // WebKit re-focuses that button once the handler returns. Measured -- a direct call left the
    // caret on Create with the rejected field untouched.
    shell.focus(result.field === "name" ? nameField : sizeField);
    return;
  }
  errorEl.hidden = true;
  shell.resolveWith(result.request);
}

/**
 * Confirm taking a disk off the Mac and opening it here.
 *
 * Replaces a `window.confirm()` that always returned false, so `if (!confirm(...)) break;` made
 * "Open on This Mac…" do nothing at all -- the same silent no-op as the Work Disk button, in one
 * of the two host-access modes this feature ships. The wording is the confirm's, unchanged.
 */
/**
 * Rename a Mac.
 *
 * A first-class operation in every peer app, and this one had it buried inside a disclosure
 * in Configuration until the IA work pulled it out. Sending the menu item to a settings field
 * would put it straight back behind two clicks and undercut the point, so it is its own
 * dialog -- reachable from the Machine menu and the actions menu.
 */
// Only fresh starts ask about hardware. Guest Restart keeps its existing PCI
// topology; remembering this choice never suppresses resolution confirmation.
const pendingStarts = new Set<string>();

/** Shared start path keeps install completion subject to the normal launch guards and recovery UI. */
async function restoreSnapshotAndMarkRunning(
  id: string,
  snapshotId: string,
  busyLabel: string,
  successToast: string,
): Promise<void> {
  const resyncRtc = snapshotResyncRtcByVm.get(id) ?? false;
  snapshotBusyByVm.set(id, busyLabel);
  render();
  try {
    await invoke("restore_vm_snapshot", {
      id,
      snapshotId,
      resyncRtc,
      macOverride: null,
      cloneDisks: true,
    });
    vms = await loadVms();
    await emit("vm-updated", { id });
    guestVmRuntimeStatusByVm.clear(id);
    runningVmIds.add(id);
    vmLaunchTimestamps.set(id, Date.now());
    await emit("vm-running-state", { id, running: true });
    emulatorUnavailable = false;
    errorBanner = null;
    errorBannerVmId = null;
    await refreshSnapshotsForVm(id, false);
    const restoredVm = vms.find((vm) => vm.id === id);
    mediaCaptureByVm.set(id, {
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
    snapshotBusyByVm.delete(id);
  }
}

async function startMac(id: string, insertAfterInstall?: SetupDisc): Promise<void> {
  if (id) admissionTimeoutByVm.delete(id);
  if (id && !pendingStarts.has(id) && !snapshotBusyByVm.has(id)) {
    pendingStarts.add(id);
    let resumingSuspended = false;
    try {
      if (!snapshotsLoadedForVm.has(id)) {
        await refreshSnapshotsForVm(id, false);
      }
      const suspended = findActiveSuspendedSnapshot(snapshotsByVm.get(id) ?? []);
      if (suspended) {
        resumingSuspended = true;
        await restoreSnapshotAndMarkRunning(
          id,
          suspended.id,
          "Resuming Mac…",
          "Mac resumed from suspended state.",
        );
        render();
        return;
      }
      vms = await loadVms();
      if (!vms.find((item) => item.id === id)) throw new Error("This Mac is no longer available.");
      const launchEnvVars = { ...getDebugEnvVars(id) };
      if (vms.find((vm) => vm.id === id)?.machine_target === "newworld") {
        delete launchEnvVars.NS_JIT_DIAG_LOG;
      }
      const envVars = Object.keys(launchEnvVars).length > 0 ? launchEnvVars : null;
      if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1" && uiTestLaunchFailuresRemaining > 0) {
        uiTestLaunchFailuresRemaining -= 1;
        await Promise.resolve();
        throw new Error("Injected asynchronous launch failure (UI acceptance)");
      }
      const selected = vms.find((vm) => vm.id === id);
      if (!insertAfterInstall && selected?.unclassic?.enabled && selected.newworld_boot_role === "installed" &&
          (selected.exchange_disk || selected.runtime_optical_media)) {
        showToast("Attached media uses the second disk slot, so the UnClassic volume is not mounted at startup. Shortcuts copied onto your Mac startup disk still launch UnClassic normally.", "info", 9000);
      }
      const runId = await invoke<number>("launch_vm", {
        id,
        envVars,
        skipUnclassicDisk: Boolean(insertAfterInstall),
      });
      if (insertAfterInstall) toolsAfterInstall.arm(id, runId, insertAfterInstall);
      // `spawn_vm` can mutate the persisted profile at launch (for example, forgetting a
      // Guest Tools disc left in the tray from the prior session so the ROM does not boot
      // from it). Reload `vms` before syncing chrome so the UI and SDL3 Drive menu reflect
      // the drive state the guest actually started with.
      vms = await loadVms();
      await emit("vm-updated", { id });
      // A receipt belongs to one launch only. Do not leave prior-run evidence visible while
      // this fresh guest waits for its own supervisor state.
      guestVmRuntimeStatusByVm.clear(id);
      runningVmIds.add(id);
      sdl3SeamlessByVm.set(id, Boolean(vms.find((vm) => vm.id === id)?.seamless));
      const launchedVm = vms.find((vm) => vm.id === id);
      mediaCaptureByVm.set(id, {
        mic_enabled: Boolean(launchedVm?.microphone_enabled),
        mic_active: false,
        mic_device: launchedVm?.microphone_device ?? "",
        camera_enabled: Boolean(launchedVm?.camera_enabled),
        camera_active: false,
        camera_device: launchedVm?.camera_device ?? "",
      });
      await refreshLaunchTimes();
      await emit("vm-running-state", { id, running: true });
      emulatorUnavailable = false;
      errorBanner = null;
      errorBannerVmId = null;
      void refreshGuestToolsStatus(id, false);
      void syncSdl3ChromeForVm(id, true);
      void restoreSdl3WindowFrame(id);
      void refreshWritableVolumes(id).then(() => {
        if (runningVmIds.has(id)) void syncSdl3ChromeForVm(id);
      });
      void refreshMediaCaptureStatus(id);
      void pollConsoleDeviceActivity(id);
      const hotkeyPref = prefsLoadedFor() === id
        ? getPref("hotkey")
        : await invoke<{ key: string; value: string }[]>("get_vm_prefs", { id })
            .then((entries) => entries.find((entry) => entry.key === "hotkey")?.value ?? "")
            .catch(() => "");
      showToast(`This Mac is starting. Click inside its display to use the mouse and keyboard; press ${releaseChord(hotkeyPref)} to give them back.`, "info", 8000);
      // No overlay here: the starting hints live in the Console's own connecting status, which
      // disappears with the running state. A Library-wide overlay outlived force-stopped queued
      // launches (dogfood item 6).
      render();
    } catch (err) {
      selectedVmId = id;
      emulatorUnavailable = String(err).includes("SheepShaver binary");
      const explained = explainStartError(
        resumingSuspended ? formatSnapshotActionError("restore", err) : err,
      );
      errorBanner = startErrorBanner(
        resumingSuspended ? "This Mac could not resume." : "This Mac could not start.",
        explained,
      );
      errorBannerVmId = id;
      vmMediaHealth.delete(id);
      pendingFocusSelector = "#launch-recovery";
      // The banner holds the backend's words in the Library; the Console has no banner, so
      // there the dialog carries them.
      showToast(
        startErrorDialog(
          resumingSuspended ? "Resume failed." : "Start failed.",
          explained,
          currentView !== "library",
        ),
        "error",
        15000,
      );
      render();
    } finally {
      pendingStarts.delete(id);
    }
  }
}

function showRenameModal(vm: VmProfile, opener: HTMLElement | null): Promise<string | null> {
  return openModal<string | null>({
    id: "rename-mac-modal",
    title: `Rename “${vm.name}”`,
    cancelValue: null,
    opener,
    busy: () => storageBusy,
    body: `
      <div class="form-group">
        <label for="rename-mac-name">Name</label>
        <input class="input" id="rename-mac-name" type="text" value="${escapeAttr(vm.name)}"
          autocomplete="off" spellcheck="false" aria-describedby="rename-mac-hint">
        <p class="ss-text-muted" id="rename-mac-hint">Only what you call this Mac here. It does
          not change anything inside Mac OS, or the name of any disk.</p>
      </div>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="rename">Rename</button>
      </div>`,
    onSubmit: (shell) => submitRename(shell),
    wire: (shell) => {
      const button = shell.query<HTMLElement>('[data-modal="rename"]');
      button?.addEventListener("click", () => submitRename(shell));
      return shell.query<HTMLInputElement>("#rename-mac-name");
    },
  });
}

/** Resolve the rename dialog, refusing a name that is blank or unchanged rather than saving it. */
function submitRename(shell: ModalShell<string | null>): void {
  if (shell.isBlocked()) return;
  const field = shell.query<HTMLInputElement>("#rename-mac-name");
  const name = (field?.value || "").trim();
  if (!name) {
    // Empty is the one answer that would leave a Mac with no name at all, so it is refused in
    // the dialog rather than accepted and reported afterwards.
    shell.focus(field);
    return;
  }
  shell.resolveWith(name);
}

function showHandOverModal(volumeLabel: string, opener: HTMLElement | null): Promise<boolean> {
  return openModal<boolean>({
    id: "hand-over-modal",
    title: "Open on This Mac",
    cancelValue: false,
    opener,
    busy: () => storageBusy,
    body: `
      <p>This takes <strong>${escapeHtml(volumeLabel)}</strong> off the Mac and opens its contents
        in a folder on this computer.</p>
      <p>While it is here it is NOT on the Mac -- like carrying a disk between two machines.
        Choose “Put Back on the Mac” when you are done.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="hand-over">Open on This Mac</button>
      </div>`,
    onSubmit: (shell) => shell.resolveWith(true),
    wire: (shell) => wireModalChoice(shell, "hand-over", true),
  });
}

/**
 * Ask what to do with a disk being taken off this Mac.
 *
 * Three buttons, because there are three outcomes and the `confirm()` this replaces could only
 * express two -- it spent its cancel on "do not delete" and so had no way at all to mean "do not
 * do this", disconnecting the disk whatever you clicked. See `forgetVolumePlan`.
 *
 * The safe choice is the default and gets focus; the destructive one is last, styled as
 * destructive, and is never what Enter does.
 */
function showForgetVolumeModal(volumeLabel: string, opener: HTMLElement | null): Promise<ForgetVolumeChoice> {
  return openModal<ForgetVolumeChoice>({
    id: "forget-volume-modal",
    title: "Remove This Disk",
    cancelValue: "cancel",
    opener,
    busy: () => storageBusy,
    body: `
      <p><strong>${escapeHtml(volumeLabel)}</strong> will be taken off this Mac.</p>
      <p class="ss-text-muted">Keeping the disk file leaves it on this computer, so you can
        connect it to this Mac again later. Deleting it removes the disk and everything on it
        permanently, and that cannot be undone.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="keep">Keep the Disk File</button>
        <button class="btn btn-secondary btn-danger-hover" data-modal="delete">Delete Permanently</button>
      </div>`,
    onSubmit: (shell) => shell.resolveWith("keep"),
    wire: (shell) => {
      wireModalChoice(shell, "delete", "delete");
      return wireModalChoice(shell, "keep", "keep");
    },
  });
}

function showWritablePersistenceModal(
  volumeLabel: string,
  opener: HTMLElement | null,
): Promise<WritablePersistenceChoice> {
  return openModal<WritablePersistenceChoice>({
    id: "writable-persistence-modal",
    title: "Keep This Disk After Shut Down?",
    cancelValue: "cancel",
    opener,
    busy: () => storageBusy,
    body: `
      <p><strong>${escapeHtml(volumeLabel)}</strong> can stay connected only until this Mac shuts down, or return every time this Mac starts.</p>
      <p class="ss-text-muted">SheepStation makes its own writable copy inside this Mac's folder so your original file is never changed.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-secondary" data-modal="session">Use for this session</button>
        <button class="btn btn-primary" data-modal="remember">Remember for future launches</button>
      </div>`,
    onSubmit: (shell) => shell.resolveWith("remember"),
    wire: (shell) => {
      wireModalChoice(shell, "session", "session");
      return wireModalChoice(shell, "remember", "remember");
    },
  });
}

async function resolveWritablePersistenceForAttach(
  vmId: string,
  incomingPath: string,
  volumeLabel: string,
  opener: HTMLElement | null,
  duringBusy: boolean,
): Promise<WritablePersistencePlan> {
  const status = await refreshWritableVolumes(vmId);
  if (!needsWritablePersistencePrompt(status, incomingPath)) {
    return { action: "attach", sessionOnly: false };
  }
  const savedBusy = duringBusy ? storageBusy : null;
  if (savedBusy) {
    storageBusy = null;
    renderStorageBusy();
  }
  try {
    const choice = await showWritablePersistenceModal(volumeLabel, opener?.isConnected ? opener : null);
    return writablePersistencePlan(choice);
  } finally {
    if (savedBusy) {
      storageBusy = savedBusy;
      renderStorageBusy();
    }
  }
}

/**
 * Offer to shorten filenames classic Mac OS will not take.
 *
 * The dead end this replaces: a Work Disk handed over, a screenshot dropped into the folder,
 * and a put-back that refused outright -- leaving the disk off the Mac with no way back
 * except renaming files by hand in the Finder. The 31-character limit is real and stays; what
 * changes is that there is now a way through it, offered rather than done silently.
 *
 * BOTH call sites use this one dialog, and the drop-time one matters most: it surfaces the
 * problem while the user is still thinking about these files, instead of letting it lie in
 * wait until the disk is already stranded.
 *
 * See `shared/hfs-names.ts` for the wording and `volumes.rs` for the arithmetic -- which is
 * also what does the renaming, so the dialog cannot promise a name the rename then misses.
 */
function showShortenNamesModal(
  changes: NameChange[],
  confirmLabel: string,
  opener: HTMLElement | null,
): Promise<boolean> {
  const lines = renameOfferLines(changes)
    .map((line) => `<li>${escapeHtml(line)}</li>`)
    .join("");
  return openModal<boolean>({
    id: "shorten-names-modal",
    title: "Rename for Mac OS?",
    cancelValue: false,
    opener,
    busy: () => storageBusy,
    body: `
      <p>${escapeHtml(renameOfferSummary(changes))}</p>
      <ul class="name-change-list">${lines}</ul>
      <p class="ss-text-muted">These names contain characters Mac OS reserves. Renaming keeps each
        file's extension and avoids existing names, so nothing is replaced. Valid long names
        are kept on HFS+ disks. Cancelling leaves the files as they are.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="shorten">${escapeHtml(confirmLabel)}</button>
      </div>`,
    onSubmit: (shell) => shell.resolveWith(true),
    wire: (shell) => wireModalChoice(shell, "shorten", true),
  });
}

/** The disk image path of the Disks & CDs row under a physical drop position. */
function volumeRowUnderPointer(position: { x: number; y: number }): string | null {
  // Tauri reports the drop in PHYSICAL pixels; elementFromPoint wants CSS pixels.
  const ratio = window.devicePixelRatio || 1;
  const element = document.elementFromPoint(position.x / ratio, position.y / ratio);
  const row = element?.closest<HTMLElement>("[data-volume-row]");
  return row?.dataset.volumeRow || null;
}

function highlightVolumeDropRow(path: string | null): void {
  document.querySelectorAll<HTMLElement>("[data-volume-row]").forEach((row) => {
    row.classList.toggle("writable-volume--drop", row.dataset.volumeRow === path);
  });
}

/**
 * The disc title the user actually picked, keyed by the cache path `stage_software` mounted --
 * see `shared/disc-titles.ts`. Persisted to `localStorage` (not just an in-memory Map) so a title
 * remembered in one session still shows up after the app restarts, since the cache path is a
 * content hash and is the same again the next time this exact file is staged.
 */
const DISC_TITLES_STORAGE_KEY = "siliconsheep.discTitles";

function loadDiscTitles(): DiscTitleRecord {
  try {
    const raw = localStorage.getItem(DISC_TITLES_STORAGE_KEY);
    return raw ? (JSON.parse(raw) as DiscTitleRecord) : {};
  } catch {
    return {};
  }
}

// ------------------------------------------------------------------ Guest Tools (#3757)

/** `guest_tools_status` per Mac: which components apply, and whether this build has the disc. */
const guestToolsStatusByVm = new Map<string, GuestToolsStatus>();
const guestToolsStatusSeq = new Map<string, number>();
const machineTypeStatusByVm = new Map<string, MachineTypeStatus>();
const machineTypeStatusSeq = new Map<string, number>();
const sdl3GuestToolsStatusPending = new Set<string>();
const guestToolsPromptedThisSession = new Set<string>();
const toolsAfterInstall = new GuestToolsAfterInstall();
let guestToolsPromptOpen = false;

function invalidateMachineTypeStatus(vmId: string): void {
  machineTypeStatusByVm.delete(vmId);
  if (currentView === "settings" && selectedVmId === vmId) {
    void refreshMachineTypeStatus(vmId);
  }
}

async function refreshMachineTypeStatus(vmId: string, rerender = true): Promise<MachineTypeStatus | null> {
  const seq = (machineTypeStatusSeq.get(vmId) ?? 0) + 1;
  machineTypeStatusSeq.set(vmId, seq);
  try {
    const status = await invoke<MachineTypeStatus>("get_machine_type_status", { id: vmId });
    if (machineTypeStatusSeq.get(vmId) !== seq) return machineTypeStatusByVm.get(vmId) ?? null;
    const before = JSON.stringify(machineTypeStatusByVm.get(vmId) ?? null);
    machineTypeStatusByVm.set(vmId, status);
    const changed = before !== JSON.stringify(status);
    if (rerender && changed) render();
    return status;
  } catch {
    return null;
  }
}

async function refreshHostMediaDevices(rerender = true): Promise<HostMediaDevicesSnapshot | null> {
  if (hostMediaDevicesLoading) return hostMediaDevicesSnapshot;
  hostMediaDevicesLoading = true;
  hostMediaDevicesLastFetchedAt = Date.now();
  try {
    const next = await invoke<HostMediaDevicesSnapshot>("list_host_media_devices");
    const changed = JSON.stringify(hostMediaDevicesSnapshot) !== JSON.stringify(next);
    hostMediaDevicesSnapshot = next;
    if (rerender && changed) render();
    return next;
  } catch {
    return null;
  } finally {
    hostMediaDevicesLoading = false;
  }
}

async function refreshMediaCaptureStatus(vmId: string): Promise<void> {
  if (!runningVmIds.has(vmId)) return;
  try {
    const status = await invoke<MediaCaptureStatus>("get_vm_media_capture", { id: vmId });
    const prev = mediaCaptureByVm.get(vmId);
    mediaCaptureByVm.set(vmId, status);
    if (JSON.stringify(prev) !== JSON.stringify(status) && currentView === "library" && selectedVmId === vmId) {
      render();
    }
  } catch {
    // RPC may still be coming up.
  }
}

/** Ask the backend once per Mac per render cycle that needs it; re-render when it answers. */
async function refreshGuestToolsStatus(vmId: string, rerender = true): Promise<GuestToolsStatus | null> {
  const seq = (guestToolsStatusSeq.get(vmId) ?? 0) + 1;
  guestToolsStatusSeq.set(vmId, seq);
  try {
    const status = await invoke<GuestToolsStatus>("guest_tools_status", { id: vmId });
    if (guestToolsStatusSeq.get(vmId) !== seq) return guestToolsStatusByVm.get(vmId) ?? null;
    const before = JSON.stringify(guestToolsStatusByVm.get(vmId) ?? null);
    guestToolsStatusByVm.set(vmId, status);
    const changed = before !== JSON.stringify(status);
    if (rerender && changed) render();
    if (changed && runningVmIds.has(vmId)) void syncSdl3ChromeForVm(vmId);
    maybePromptGuestTools(vmId);
    return status;
  } catch {
    return null;
  }
}

/**
 * Offer Guest Tools once per session when an installed Mac is running without ever having seen
 * the disc. Skipped in automated UI-test builds and whenever another modal or storage action is
 * already active so it never interrupts another dialog.
 */
function maybePromptGuestTools(vmId: string): void {
  if (toolsAfterInstall.pending(vmId)) return;
  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") return;
  if (isSettingsWindow || isAssistantWindow || currentView !== "library") return;
  if (guestToolsPromptOpen || storageBusy || document.querySelector(".modal-overlay")) return;
  const vm = vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const status = guestToolsStatusByVm.get(vmId);
  if (!shouldPromptGuestTools(vm, runningVmIds.has(vmId), status, guestToolsPromptedThisSession.has(vmId))) {
    return;
  }
  void showGuestToolsPrompt(vm);
}

async function showGuestToolsPrompt(vm: VmProfile): Promise<void> {
  guestToolsPromptOpen = true;
  const promptState: { checkbox: HTMLInputElement | null } = { checkbox: null };
  try {
    await bringLibraryWindowToFront();
    if (
      currentView !== "library"
      || !runningVmIds.has(vm.id)
      || storageBusy
      || document.querySelector(".modal-overlay")
    ) {
      return;
    }
    const currentVm = vms.find((v) => v.id === vm.id);
    const currentStatus = guestToolsStatusByVm.get(vm.id);
    if (!currentVm || !shouldPromptGuestTools(currentVm, true, currentStatus, false)) return;
    guestToolsPromptedThisSession.add(currentVm.id);
    const choice = await openModal<"insert" | "not-now">({
      id: "guest-tools-prompt-modal",
      title: `Set Up Guest Tools for ${currentVm.name}?`,
      describedBy: "guest-tools-prompt-desc",
      cancelValue: "not-now",
      busy: () => storageBusy,
      body: `
        <div id="guest-tools-prompt-desc">
          <p>Guest Tools installs the SheepStation certificate for <code>https://</code> browsing, syncs this Mac's time zone, and sets up your shared folder.</p>
          <p>It also includes Desktop Setup, System Preset, and Get Classic Software on one disc you can run inside Mac OS.</p>
        </div>
        <label class="guest-tools-prompt-remember"><input type="checkbox" id="guest-tools-dont-ask"> Don't ask again for this Mac</label>
        <div class="modal-panel__actions">
          <button class="btn btn-secondary" data-modal="cancel">Not Now</button>
          <button class="btn btn-primary" data-modal="insert">Insert Guest Tools</button>
        </div>`,
      wire: (shell) => {
        promptState.checkbox = shell.query<HTMLInputElement>("#guest-tools-dont-ask");
        return wireModalChoice(shell, "insert", "insert");
      },
    });
    if (promptState.checkbox?.checked) {
      try {
        await invoke("set_guest_tools_prompt_dismissed", { id: vm.id, dismissed: true });
        vms = await loadVms();
        await emit("vm-updated", { id: vm.id });
      } catch (err) {
        showToast(`Could not save your Guest Tools preference. ${String(err)}`, "error", 8000);
      }
    }
    if (choice === "insert") {
      await insertGuestTools(vm.id);
    }
  } finally {
    guestToolsPromptOpen = false;
  }
}

/** Drop any cached Guest Tools status and immediately re-warm it from the backend. */
function reloadGuestToolsStatus(vmId: string, rerender = true): Promise<GuestToolsStatus | null> {
  guestToolsStatusByVm.delete(vmId);
  return refreshGuestToolsStatus(vmId, rerender);
}

function guestToolsReadinessFor(vm: VmProfile) {
  const status = guestToolsStatusByVm.get(vm.id);
  const readiness = guestToolsReadiness(vm, runningVmIds.has(vm.id), status);
  return {
    ...readiness,
    ...(status?.available && status.updateAvailable ? { updateAvailable: true } : {}),
  };
}

/** Surface the UnClassic device-1 optical refusal when a running VM cannot swap optical media. */
function notifyIfUnclassicOpticalBlocked(id: string): boolean {
  if (!runningVmIds.has(id) || !unclassicDiskAttachedVmIds.has(id)) return false;
  showToast(REFUSALS.opticalUnclassicDiskHolds.consequence, "info", 8000);
  return true;
}

/**
 * Insert Guest Tools: the backend builds (or reuses) this host's disc and puts it in the running
 * Mac's drive through the same runtime insert the Software Library uses.
 */
async function insertGuestTools(id: string, expectedRunId?: number): Promise<void> {
  if (notifyIfUnclassicOpticalBlocked(id)) return;
  // A manual insertion supersedes any pending first-start request.
  toolsAfterInstall.clear(id);
  await withStorageBusy(id, "Inserting Guest Tools…", async () => {
    try {
      const updated = await invoke<VmProfile>("insert_guest_tools", { id, expectedRunId });
      const status = await reloadGuestToolsStatus(id, false) ?? guestToolsStatusByVm.get(id);
      if (updated.runtime_optical_media) {
        saveDiscTitle(updated.runtime_optical_media, status?.volumeName || "SheepStation Guest Tools");
      }
      vms = await loadVms();
      await emit("vm-updated", { id });
      showToast(expectedRunId && (status?.discVersion ?? 0) >= 9
        ? "Guest Tools inserted. If the wizard doesn’t open, double-click Setup Guest Tools on the disc."
        : guestToolsInsertedMessage(status), "success", 10000);
    } catch (err) {
      showToast(`Could not insert Guest Tools. ${err}`, "error", 10000);
    }
  }, "Preparing the Guest Tools disc for this Mac.");
}

// A host eject can leave the old volume mounted in Finder even after
// another image is inserted. Guest Services uses the same drive as CD/DVD.
function confirmForceEject(opener?: HTMLElement): Promise<boolean> {
  return askConfirm({
    id: "force-eject-confirm",
    title: "Force the Disc Out?",
    confirmLabel: "Force Eject",
    cancelLabel: "Keep Disc",
    destructive: true,
    opener,
    busy: () => storageBusy,
    body: `
      <p>Quit any app running from the CD. Select the CD in Finder and press
      <strong>Command-Y</strong> (Put Away). Wait for its icon to disappear
      before inserting another disc.</p>
      <p class="ss-text-muted">Use Force Eject only for a stuck disc.
      Mac OS may still show the old CD or report a read error.</p>`,
  });
}

async function changeSoftwareDisc(id: string, kind: "runtime" | "updates" | "depot", insert: boolean,
                                  token?: string, expectedRunId?: number, updateSource?: "download" | "cached"): Promise<void> {
  const name = { updates: "Sheep Updates", depot: "Sheep Depot", runtime: "runtime installer" }[kind];
  try {
    // First start runs in the Library, which has no Settings poll. Capture the
    // session before the picker so a restart invalidates the user's selection.
    if (!token) {
      const session = await invoke<DiskService | null>("guest_services_status", { id });
      if (!session?.ready) throw new Error("Check Guest Services in Mac Settings. Shared Folders must be disconnected.");
      token = session.token;
      // Choosing recommended apps at Finish Installation authorizes the
      // configured channel for this run. Other entry points specify their source.
      if (insert && kind === "updates" && expectedRunId !== undefined && session.private_updates) {
        updateSource = "download";
      }
    }
    const mac = vms.find(vm => vm.id === id);
    if (!mac) return;
    // The target witness confirms the version, but cannot identify the language.
    if (insert && kind === "runtime" && !await askConfirm({
      id: "runtime-media-confirm",
      title: `Is “${mac.name}” running English Mac OS 9.2.2?`,
      body: `<p>Choose your private <strong>System Profile</strong> or <strong>Sheep Workshop</strong> disc. Every application in this Mac can read it.</p>
        <p>Keep a backup made while the Mac was shut down. If you need one, cancel and use Guest Services later.</p>
        <p>Inserting the disc starts no installation. You decide whether to update CarbonLib or run Apple’s AppleScript installer, review its license and restart.</p>`,
      confirmLabel: "Yes, Choose Disc…",
      busy: () => storageBusy,
    })) return;
    const source = insert && !updateSource ? await openDialog({ title: `Choose a trusted ${name} disc for ${mac.name}`,
      multiple: false, filters: [{ name, extensions: ["dsk"] }] }) : null;
    if (insert && !updateSource && typeof source !== "string") return;
    if (!insert && !await confirmForceEject()) return;
    const changeDisc = () => invoke<void>("guest_depot", { id, kind, token, source, expectedRunId, updateSource });
    if (updateSource) {
      if (storageBusy) {
        if (expectedRunId === undefined) return;
        throw new Error("Wait for the current storage operation to finish.");
      }
      await withStorageBusy(id, updateSource === "download"
        ? "Downloading and verifying Sheep Updates…" : "Verifying cached Sheep Updates…",
        changeDisc, "The disc will be inserted after verification. Installation starts only when you choose it in Mac OS.");
    } else {
      await changeDisc();
    }
    await emit("vm-updated", { id });
    if (selectedVmId === id) await refreshDiskService(id);
    if (insert && kind === "runtime") showToast(RUNTIME_STEPS, "success", 25000);
    else if (insert && kind === "updates") showToast(UPDATE_STEPS, "success", 25000);
    else showToast(`${name} ${insert ? "inserted" : "ejected"}`, "success");
  } catch (error) {
    const recovery = updateSource === "download"
      ? " In Mac Settings → Guest Services, retry the download, insert a verified cached copy, or choose a local disc."
      : "";
    showToast(`Could not ${insert ? "insert" : "eject"} ${name}. ${error}${recovery}`, "error", 12000);
  }
}

function saveDiscTitle(path: string, title: string): void {
  try {
    const titles = rememberDiscTitle(loadDiscTitles(), path, title);
    localStorage.setItem(DISC_TITLES_STORAGE_KEY, JSON.stringify(titles));
  } catch {
    // Storage unavailable or full -- the disc still shows a filename fallback, just not the
    // remembered title. Not worth surfacing to the user over.
  }
}

/** The human label for a disc at `path` -- the remembered title, or the raw filename fallback. */
function discLabelFor(path: string): string {
  return discTitleFor(loadDiscTitles(), path, fileName(path));
}

async function loadVms(): Promise<VmProfile[]> {
  try {
    let profiles = (await invoke("list_vms")) as VmProfile[];
    // #2503: one-time move of the Virtual Memory switch from webview storage into the manifest.
    // Every window loads through here, so whichever opens first converges the library.
    if (await migrateLegacyGuestVmStore(profiles)) profiles = (await invoke("list_vms")) as VmProfile[];
    // Ask why it is empty before believing that it is. Zero Macs is the right answer for a new
    // install and also for a library whose manifest could not be parsed; only the backend can
    // tell those apart, and treating the second as the first is how profiles used to be lost.
    libraryLoadError = profiles.length === 0
      ? ((await invoke("library_load_error")) as string | null)
      : null;
    return profiles;
  } catch (err) {
    libraryLoadError = `Your Macs could not be read: ${String(err)}`;
    return [];
  }
}

/**
 * Pull launch times from the supervisor.
 *
 * A failure leaves the previous map in place: elapsed time is decoration, and blanking it because
 * one poll failed would be a worse answer than a slightly stale one.
 */
async function refreshLaunchTimes(): Promise<void> {
  try {
    const runs = (await invoke("get_vm_launch_times")) as Record<string, {
      launchedAtMs: number;
      runId: number;
      unclassicDiskAttached?: boolean;
    }>;
    vmLaunchTimestamps = new Map(Object.entries(runs).map(([id, run]) => [id, run.launchedAtMs]));
    unclassicDiskAttachedVmIds = new Set(
      Object.entries(runs)
        .filter(([, run]) => Boolean(run.unclassicDiskAttached))
        .map(([id]) => id),
    );
    for (const [id, run] of Object.entries(runs)) guestVmRuntimeStatusByVm.expectRun(id, run.runId);
  } catch {
    /* keep the last known times */
  }
}

/** The backend's running set, or null on a transient IPC failure. */
async function queryRunning(): Promise<Set<string> | null> {
  try {
    const ids = (await invoke("get_running_vms")) as string[];
    await refreshLaunchTimes();
    return new Set(ids);
  } catch {
    return null;
  }
}

async function checkRunning(): Promise<Set<string>> {
  // A transient IPC failure must not unlock hardware controls on a running Mac.
  return (await queryRunning()) ?? new Set(runningVmIds);
}

async function refreshGuestVmRuntimeStatus(vmId: string): Promise<boolean> {
  try {
    const epoch = guestVmRuntimeStatusByVm.requestEpoch(vmId);
    const before = JSON.stringify(guestVmRuntimeStatusByVm.value(vmId) ?? null);
    const status = await invoke<GuestVmRuntimeStatus | null>("get_guest_vm_runtime_status", { id: vmId });
    if (!guestVmRuntimeStatusByVm.apply(vmId, epoch, status)) return false;
    return before !== JSON.stringify(guestVmRuntimeStatusByVm.value(vmId) ?? null);
  } catch {
    // A failed read must not turn a real observed receipt into an invented negative.
    return false;
  }
}

interface CatalogEntry {
  id: string;
  title: string;
  source: string;
  url: string;
  notes: string;
}

/** How a catalogue entry's source is described in the picker -- not styling one as inferior. */
function catalogSourceLabel(source: string): string {
  switch (source) {
    case "internet-archive":
      return "Internet Archive · fetches automatically";
    case "macintosh-garden":
      return "Macintosh Garden · opens in your browser";
    default:
      return source;
  }
}

/**
 * The catalogue picker's action button used to say "Get" for every source, even the ones that
 * only open a web page -- so clicking felt like a lottery between an instant download and a
 * browser tab. Name the outcome instead: a source that fetches automatically still says "Get", a
 * source that only opens a page says so.
 */
function catalogActionLabel(source: string): string {
  return source === "macintosh-garden" ? "Open Page" : "Get";
}

/**
 * Unified Software Library modal (`#catalog-modal`) with category filter tabs:
 *   1. Apps & Utilities (`apps`) — auto-downloadable Classic Mac apps
 *   2. Themes (`themes`) — native Mac OS 9 Appearance Manager themes
 *   3. System Add-ons (`addons`) — opt-in Control Panels & Extensions
 *   4. Games (`games`) — classic games from `catalog-seed.json` (with writable-copy option)
 *   5. More Classics (`links`) — Macintosh Garden plain-HTTP link-outs
 *
 * Selections across Apps & Utilities, Themes, and System Add-ons share one `Set<string>` for the
 * whole modal session so switching tabs never drops checked items. `failure` reopens the modal
 * on the failing category (`games` for a game fetch failure, or the user's active selectable tab
 * with their selection intact for Classic Software staging) because the insert path closes the
 * modal before staging so the guest stays visible (#1007).
 */
interface ShowCatalogModalOptions {
  initialTab?: SoftwareLibraryTab;
  initialSelection?: string[];
  failure?: { title: string; headline: string; detail?: string };
}

async function showCatalogModal(
  vmId: string,
  options?: ShowCatalogModalOptions,
): Promise<void> {
  const existing = document.getElementById("catalog-modal");
  if (existing) return;
  if (notifyIfUnclassicOpticalBlocked(vmId)) return;

  let activeTab: SoftwareLibraryTab = resolveInitialSoftwareLibraryTab({
    initialTab: options?.initialTab,
    hasFailure: Boolean(options?.failure),
  });
  let pendingFailure: {
    tab: SoftwareLibraryTab;
    title: string;
    headline: string;
    detail?: string;
  } | null = options?.failure ? { tab: activeTab, ...options.failure } : null;

  const mountedPath = vms.find((item) => item.id === vmId)?.runtime_optical_media ?? null;
  const occupiedNotice = mountedPath
    ? classicSoftwareOccupiedNotice(discLabelFor(mountedPath) || null)
    : null;

  const overlay = document.createElement("div");
  overlay.id = "catalog-modal";
  overlay.className = "modal-overlay";
  overlay.setAttribute("role", "dialog");
  overlay.setAttribute("aria-modal", "true");
  overlay.setAttribute("aria-label", "Software Library");

  const tabsHtml = SOFTWARE_LIBRARY_TABS.map((tab) => {
    const selected = tab.id === activeTab;
    return `
      <button
        type="button"
        class="catalog-tab"
        role="tab"
        id="catalog-tab-${tab.id}"
        data-library-tab="${tab.id}"
        aria-selected="${selected ? "true" : "false"}"
        aria-controls="catalog-tabpanel"
        tabindex="${selected ? "0" : "-1"}"
      >
        <span class="catalog-tab__label">${escapeHtml(tab.label)}</span>
        <span class="catalog-tab__count" data-tab-count="${tab.id}" hidden></span>
      </button>`;
  }).join("");

  overlay.innerHTML = `
    <div class="modal-panel catalog-panel">
      <div class="modal-panel__header">
        <h2>Software Library</h2>
        <button type="button" class="btn-link modal-panel__close" data-action="close-catalog" aria-label="Close">✕</button>
      </div>
      <div class="catalog-tabs" role="tablist" aria-label="Software categories">
        ${tabsHtml}
      </div>
      ${occupiedNotice ? `<p class="classic-software-panel__occupied" data-occupied-notice role="status"${isSelectableSoftwareTab(activeTab) ? "" : " hidden"}>${escapeHtml(occupiedNotice)}</p>` : ""}
      <div
        class="modal-panel__body catalog-panel__body"
        id="catalog-tabpanel"
        role="tabpanel"
        aria-labelledby="catalog-tab-${activeTab}"
        tabindex="0"
      >Loading…</div>
      <div class="catalog-panel__footer" data-footer-selectable${isSelectableSoftwareTab(activeTab) ? "" : " hidden"}>
        <div class="catalog-panel__footer-meta">
          <span class="classic-software-panel__summary" data-classic-software-summary aria-live="polite">Loading…</span>
          <div class="catalog-panel__quick-actions">
            <button type="button" class="btn-link catalog-panel__quick-btn" data-action="classic-select-defaults" disabled>Select Recommended</button>
            <span class="catalog-panel__quick-sep" aria-hidden="true">·</span>
            <button type="button" class="btn-link catalog-panel__quick-btn" data-action="classic-clear-selection" disabled>Clear</button>
          </div>
        </div>
        <div class="classic-software-panel__actions">
          <button type="button" class="btn btn-secondary" data-action="close-catalog">Cancel</button>
          <button type="button" class="btn btn-primary" data-action="prepare-classic-software" disabled>Prepare &amp; Insert Disc</button>
        </div>
      </div>
      <div class="catalog-panel__footer catalog-panel__footer--simple" data-footer-simple${isSelectableSoftwareTab(activeTab) ? " hidden" : ""}>
        <span class="catalog-panel__footer-spacer"></span>
        <button type="button" class="btn btn-secondary" data-action="close-catalog">Close</button>
      </div>
    </div>
  `;
  document.body.appendChild(overlay);

  // An aria-modal claim needs a focus trap, rather than leaving keyboard users
  // to walk Tab straight into the obscured window behind it.
  const opener = document.activeElement as HTMLElement | null;
  // Gated here, at the single point every close path funnels through (Escape, the close
  // button's click handler, and clicking outside the panel all call close() with no args, i.e.
  // origin "user") -- see attemptModalClose's doc comment for why the busy overlay's z-index
  // alone does not stop the keyboard from reaching this, and ModalCloseOrigin's doc comment for
  // why "user" is the only origin the gate applies to. A no-op close while busy matches the
  // mouse: the overlay already makes the button uninteractable, this just makes that true for
  // the keyboard too. resolveCatalogEntry and stageAndInsertClassicSoftware call this same
  // function with origin "programmatic" to dismiss the modal from inside their own
  // withStorageBusy scope -- that call must always go through, which is exactly what
  // attemptModalClose (not a bare busy check) guarantees.
  const close = (origin: ModalCloseOrigin = "user") => {
    attemptModalClose(origin, storageBusy, () => {
      overlay.remove();
      document.removeEventListener("keydown", onKeyDown);
      if (opener?.isConnected) opener.focus();
    });
  };
  const onKeyDown = (e: KeyboardEvent) => {
    if (isModalCloseBlocked("user", storageBusy)) return;
    if (e.key === "Escape") {
      e.preventDefault();
      close();
      return;
    }
    if (e.key !== "Tab") return;
    const focusables = [...overlay.querySelectorAll<HTMLElement>(
      'button:not([disabled]):not([tabindex="-1"]), input:not([disabled]):not([tabindex="-1"]), a[href]:not([tabindex="-1"]), [tabindex]:not([tabindex="-1"])',
    )].filter((el) => !el.closest("[hidden]"));
    if (focusables.length === 0) return;
    const current = focusables.indexOf(document.activeElement as HTMLElement);
    const next = e.shiftKey
      ? (current <= 0 ? focusables.length - 1 : current - 1)
      : (current + 1) % focusables.length;
    e.preventDefault();
    focusables[next].focus();
  };
  document.addEventListener("keydown", onKeyDown);
  overlay.addEventListener("click", (e) => {
    if (e.target === overlay) close();
  });
  // Wrapped, not passed bare: close() takes an optional origin, and addEventListener would
  // otherwise call it with the MouseEvent as that argument -- silently defeating the busy gate,
  // since a MouseEvent is never === "user" (see isModalCloseBlocked).
  overlay.querySelectorAll<HTMLButtonElement>('[data-action="close-catalog"]').forEach((btn) => {
    btn.addEventListener("click", () => close());
  });

  const body = overlay.querySelector(".catalog-panel__body") as HTMLElement;
  const occupiedEl = overlay.querySelector<HTMLElement>("[data-occupied-notice]");
  const selectableFooter = overlay.querySelector<HTMLElement>("[data-footer-selectable]");
  const simpleFooter = overlay.querySelector<HTMLElement>("[data-footer-simple]");
  const summaryEl = overlay.querySelector<HTMLElement>("[data-classic-software-summary]");
  const prepareBtn = overlay.querySelector<HTMLButtonElement>('[data-action="prepare-classic-software"]');
  const defaultsBtn = overlay.querySelector<HTMLButtonElement>('[data-action="classic-select-defaults"]');
  const clearBtn = overlay.querySelector<HTMLButtonElement>('[data-action="classic-clear-selection"]');
  const tabButtons = [...overlay.querySelectorAll<HTMLButtonElement>("[data-library-tab]")];

  let loaded = false;
  let writableAvailability = libraryWritableAvailability({ supported: false, reason: null });
  let writableDriverOpen = false;
  let writableChecked = false;
  let classicEntries: ClassicSoftwareEntry[] = [];
  let classicGroups: ClassicSoftwareGroups = { apps: [], themes: [], addons: [], linkOuts: [] };
  let classicError: { headline: string; detail?: string } | null = null;
  let sheepAppsService: DiskService | null = null;
  let catalogEntries: CatalogEntry[] = [];
  let catalogError: { headline: string; detail?: string } | null = null;
  let selectedIds = new Set<string>();

  const wantsWritable = () => writableAvailability.available && writableChecked;
  const canMountClassicDirectly = () =>
    runningVmIds.has(vmId) && writableAvailability.available && writableDriverOpen;

  const setTabCount = (tab: SoftwareLibraryTab, count: number | null) => {
    const badge = overlay.querySelector<HTMLElement>(`[data-tab-count="${tab}"]`);
    if (!badge) return;
    if (count === null) {
      badge.textContent = "";
      badge.hidden = true;
    } else {
      badge.textContent = `(${count})`;
      badge.hidden = false;
    }
  };

  const updateFooter = () => {
    const selectable = isSelectableSoftwareTab(activeTab);
    const prepareMode = canMountClassicDirectly() ? "mount" : "disc";
    if (selectableFooter) selectableFooter.hidden = !selectable;
    if (simpleFooter) simpleFooter.hidden = selectable;
    if (occupiedEl) occupiedEl.hidden = !selectable || canMountClassicDirectly();

    if (!summaryEl || !prepareBtn || !defaultsBtn || !clearBtn) return;
    if (!loaded) {
      summaryEl.textContent = "Loading…";
      prepareBtn.textContent = classicSoftwarePrepareButtonLabel(0, prepareMode);
      prepareBtn.disabled = true;
      defaultsBtn.disabled = true;
      clearBtn.disabled = true;
      return;
    }
    if (classicError) {
      summaryEl.textContent = "Unavailable";
      prepareBtn.textContent = classicSoftwarePrepareButtonLabel(0, prepareMode);
      prepareBtn.disabled = true;
      defaultsBtn.disabled = true;
      clearBtn.disabled = true;
      return;
    }
    const chosen = selectedClassicSoftwareIds(classicEntries, selectedIds);
    const hasSelectableItems =
      classicGroups.apps.length + classicGroups.themes.length + classicGroups.addons.length > 0;
    summaryEl.textContent = hasSelectableItems
      ? classicSoftwareTabSelectionSummary(classicEntries, selectedIds)
      : "No items available";
    prepareBtn.textContent = classicSoftwarePrepareButtonLabel(chosen.length, prepareMode);
    prepareBtn.disabled = chosen.length === 0;
    defaultsBtn.disabled =
      !hasSelectableItems || classicSoftwareSelectionMatchesDefaults(classicEntries, selectedIds);
    clearBtn.disabled = chosen.length === 0;
  };

  const renderSelectableRow = (entry: ClassicSoftwareEntry): string => {
    const badges = classicSoftwareItemBadges(entry)
      .map((badge) => `<span class="classic-software-badge">${escapeHtml(badge)}</span>`)
      .join("");
    return `
      <li class="classic-software-item">
        <label class="classic-software-item__label">
          <input type="checkbox" class="classic-software-item__checkbox" data-classic-software-id="${escapeAttr(entry.id)}" ${selectedIds.has(entry.id) ? "checked" : ""}>
          <span class="classic-software-item__info">
            <span class="classic-software-item__headline">
              <strong>${escapeHtml(entry.title)}</strong>
              ${badges}
            </span>
            ${entry.credit ? `<span class="classic-software-item__credit">${escapeHtml(entry.credit)}</span>` : ""}
            ${entry.description ? `<span class="classic-software-item__desc">${escapeHtml(entry.description)}</span>` : ""}
          </span>
        </label>
      </li>`;
  };

  const renderLinkOutRow = (entry: ClassicSoftwareEntry): string => {
    const badge = classicSoftwareLinkOutBadge(entry);
    const showCredit = Boolean(entry.credit) && entry.credit.toLowerCase() !== "macintosh garden";
    return `
      <li class="classic-software-item classic-software-item--linkout">
        <div class="classic-software-item__info">
          <div class="classic-software-item__headline">
            <strong>${escapeHtml(entry.title)}</strong>
            <span class="classic-software-badge classic-software-badge--linkout">${escapeHtml(badge)}</span>
          </div>
          ${showCredit ? `<span class="classic-software-item__credit">${escapeHtml(entry.credit)}</span>` : ""}
          ${entry.description ? `<span class="classic-software-item__desc">${escapeHtml(entry.description)}</span>` : ""}
        </div>
        <button type="button" class="btn btn-secondary btn-sm" data-action="open-classic-software-link" data-entry-id="${escapeAttr(entry.id)}">Open Page</button>
      </li>`;
  };

  const wireSelectableCheckboxes = () => {
    body.querySelectorAll<HTMLInputElement>("[data-classic-software-id]").forEach((checkbox) => {
      checkbox.addEventListener("change", () => {
        const itemId = checkbox.dataset.classicSoftwareId;
        if (!itemId) return;
        if (checkbox.checked) selectedIds.add(itemId);
        else selectedIds.delete(itemId);
        updateFooter();
      });
    });
  };

  const prependFailureBannerIfNeeded = () => {
    if (!pendingFailure || pendingFailure.tab !== activeTab) return;
    const banner = document.createElement("div");
    banner.className = "setup-callout error";
    banner.setAttribute("role", "alert");
    banner.innerHTML = `<strong>${escapeHtml(pendingFailure.title)}</strong>
      <p>${escapeHtml(pendingFailure.headline)}</p>
      ${pendingFailure.detail ? `<p class="ss-text-muted">${escapeHtml(pendingFailure.detail)}</p>` : ""}`;
    body.prepend(banner);
  };

  const renderActiveTab = () => {
    body.setAttribute("aria-labelledby", `catalog-tab-${activeTab}`);
    for (const btn of tabButtons) {
      const selected = btn.dataset.libraryTab === activeTab;
      btn.setAttribute("aria-selected", selected ? "true" : "false");
      btn.tabIndex = selected ? 0 : -1;
    }
    updateFooter();

    if (!loaded) {
      body.innerHTML = `<p class="ss-text-muted">Loading…</p>`;
      return;
    }

    if (activeTab === "games") {
      if (catalogError) {
        body.innerHTML = `
          <p>Could not load Games. ${escapeHtml(catalogError.headline)}</p>
          ${catalogError.detail ? `<p class="ss-text-muted">${escapeHtml(catalogError.detail)}</p>` : ""}`;
        prependFailureBannerIfNeeded();
        return;
      }
      // Writable by DEFAULT: a title you cannot save from is a title you cannot finish. The
      // read-only option stays because some titles are copy-protected in ways that expect
      // read-only media, and because a pristine run is sometimes what the user wants.
      //
      // Copy-on-attach happens on the backend, so the content-addressed cache is never the
      // thing the guest writes to and "Get" twice always hands back the same bytes.
      const mountToggleHtml = `
        <div class="catalog-panel__mount">
          <label>
            <input type="checkbox" id="catalog-writable" ${writableAvailability.available ? (writableChecked ? "checked" : "") : "disabled"}>
            Keep what I do with these titles
          </label>
          <p class="ss-text-muted">${escapeHtml(writableAvailability.note)}</p>
        </div>`;
      const creditHtml = `
        <p class="catalog-panel__credit">Inspired by
          <a href="#" data-action="open-infinite-mac">infinite-mac</a> by Mihai Parparita -- no
          infinite-mac code is used here.</p>`;
      const listHtml = catalogEntries.length === 0
        ? `<p>No game entries are available.</p>`
        : `<ul class="catalog-list">${catalogEntries.map((entry) => `
            <li class="catalog-list__item">
              <div class="catalog-list__info">
                <strong>${escapeHtml(entry.title)}</strong>
                <span class="catalog-list__source">${escapeHtml(catalogSourceLabel(entry.source))}</span>
                ${entry.notes ? `<p class="catalog-list__notes">${escapeHtml(entry.notes)}</p>` : ""}
              </div>
              <button type="button" class="btn btn-secondary btn-sm" data-action="fetch-catalog-entry" data-entry-id="${escapeAttr(entry.id)}">${catalogActionLabel(entry.source)}</button>
            </li>`).join("")}</ul>`;
      body.innerHTML = `${mountToggleHtml}${listHtml}${creditHtml}`;
      body.querySelector<HTMLInputElement>("#catalog-writable")?.addEventListener("change", (event) => {
        writableChecked = (event.currentTarget as HTMLInputElement).checked;
      });
      body.querySelector('[data-action="open-infinite-mac"]')?.addEventListener("click", (e) => {
        e.preventDefault();
        void openExternal("https://github.com/mihaip/infinite-mac");
      });
      body.querySelectorAll<HTMLButtonElement>('[data-action="fetch-catalog-entry"]').forEach((btn) => {
        btn.addEventListener("click", () => {
          const entry = catalogEntries.find((candidate) => candidate.id === btn.dataset.entryId);
          if (entry) {
            void resolveCatalogEntry(vmId, entry, body, () => renderActiveTab(), close, wantsWritable());
          }
        });
      });
      prependFailureBannerIfNeeded();
      return;
    }

    const mac = vms.find((vm) => vm.id === vmId);
    const sheepAppsEntry = activeTab === "apps"
      ? renderSheepAppsEntry(sheepAppsService, runningVmIds.has(vmId), Boolean(mac?.runtime_optical_media || mac?.exchange_disk))
      : "";
    if (classicError) {
      body.innerHTML = `
        ${sheepAppsEntry}
        <p>Could not load Classic Software. ${escapeHtml(classicError.headline)}</p>
        ${classicError.detail ? `<p class="ss-text-muted">${escapeHtml(classicError.detail)}</p>` : ""}`;
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "apps") {
      const apps = classicGroups.apps.length === 0
        ? `<p>No Classic Applications are available.</p>`
        : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_MODAL_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.apps.map(renderSelectableRow).join("")}</ul>`;
      body.innerHTML = sheepAppsEntry + apps;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "themes") {
      body.innerHTML = classicGroups.themes.length === 0
        ? `<p>No Appearance Themes are available.</p>`
        : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_THEMES_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.themes.map(renderSelectableRow).join("")}</ul>`;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    if (activeTab === "addons") {
      body.innerHTML = classicGroups.addons.length === 0
        ? `<p>No System Add-ons are available.</p>`
        : `<p class="catalog-addons-warning" role="note">${escapeHtml(CLASSIC_SOFTWARE_ADDONS_NOTE)}</p>
           <ul class="classic-software-list">${classicGroups.addons.map(renderSelectableRow).join("")}</ul>`;
      wireSelectableCheckboxes();
      prependFailureBannerIfNeeded();
      return;
    }

    // activeTab === "links"
    body.innerHTML = classicGroups.linkOuts.length === 0
      ? `<p>No manual download links are available.</p>`
      : `<p class="catalog-tab-note">${escapeHtml(CLASSIC_SOFTWARE_LINKS_NOTE)}</p>
         <ul class="classic-software-list">${classicGroups.linkOuts.map(renderLinkOutRow).join("")}</ul>`;
    body.querySelectorAll<HTMLButtonElement>('[data-action="open-classic-software-link"]').forEach((btn) => {
      btn.addEventListener("click", () => {
        const entry = classicGroups.linkOuts.find((candidate) => candidate.id === btn.dataset.entryId);
        if (!entry?.url) return;
        void openExternal(entry.url)
          .then(() => showToast(`Opened "${entry.title}" in your browser.`, "info"))
          .catch((err) => showToast(`Could not open this page: ${String(err)}`, "error"));
      });
    });
    prependFailureBannerIfNeeded();
  };

  const selectTab = (tab: SoftwareLibraryTab, moveFocus = false) => {
    if (tab === activeTab && !moveFocus) return;
    activeTab = tab;
    if (pendingFailure && pendingFailure.tab !== tab) {
      pendingFailure = null;
    }
    renderActiveTab();
    body.scrollTop = 0;
    if (moveFocus) {
      overlay.querySelector<HTMLButtonElement>(`[data-library-tab="${tab}"]`)?.focus();
    }
  };

  for (const btn of tabButtons) {
    btn.addEventListener("click", () => {
      const tab = btn.dataset.libraryTab as SoftwareLibraryTab | undefined;
      if (tab) selectTab(tab);
    });
    btn.addEventListener("keydown", (e) => {
      const index = tabButtons.indexOf(btn);
      if (index === -1) return;
      let nextIndex: number | null = null;
      if (e.key === "ArrowRight") nextIndex = (index + 1) % tabButtons.length;
      else if (e.key === "ArrowLeft") nextIndex = (index - 1 + tabButtons.length) % tabButtons.length;
      else if (e.key === "Home") nextIndex = 0;
      else if (e.key === "End") nextIndex = tabButtons.length - 1;
      if (nextIndex === null) return;
      e.preventDefault();
      const targetTab = tabButtons[nextIndex].dataset.libraryTab as SoftwareLibraryTab | undefined;
      if (targetTab) selectTab(targetTab, true);
    });
  }

  defaultsBtn?.addEventListener("click", () => {
    selectedIds = defaultClassicSoftwareSelection(classicEntries);
    renderActiveTab();
  });

  clearBtn?.addEventListener("click", () => {
    selectedIds = new Set();
    renderActiveTab();
  });

  prepareBtn?.addEventListener("click", () => {
    const chosen = selectedClassicSoftwareIds(classicEntries, selectedIds);
    if (chosen.length === 0) return;
    void stageAndInsertClassicSoftware(vmId, chosen, close, activeTab, classicEntries);
  });

  body.addEventListener("click", (event) => {
    const button = (event.target as HTMLElement).closest<HTMLButtonElement>("[data-catalog-sheep-apps]");
    if (!button || storageBusy) return;
    if (button.dataset.catalogSheepApps === "settings") {
      close();
      void openMacSettings(vmId, "guest-services")
        .catch((err) => showToast(`Could not open Guest Services: ${err}`, "error"));
    } else if (button.dataset.catalogSheepApps === "download" && sheepAppsService?.ready) {
      close();
      void changeSoftwareDisc(vmId, "updates", true, sheepAppsService.token, undefined, "download");
    }
  });

  const [writableResult, classicResult, catalogResult, sheepAppsResult] = await Promise.allSettled([
    refreshWritableVolumes(vmId),
    invoke<ClassicSoftwareEntry[]>("list_classic_software"),
    invoke<CatalogEntry[]>("list_catalog"),
    runningVmIds.has(vmId) ? invoke<DiskService | null>("guest_services_status", { id: vmId }) : null,
  ]);

  if (!overlay.isConnected) return;
  if (sheepAppsResult.status === "fulfilled") sheepAppsService = sheepAppsResult.value;

  const writableState = writableResult.status === "fulfilled" ? writableResult.value : null;
  writableAvailability = libraryWritableAvailability(
    writableState ?? {
      supported: false,
      reason: null,
    },
  );
  writableDriverOpen = Boolean(writableState?.driverOpen);
  writableChecked = writableAvailability.available;

  if (classicResult.status === "fulfilled") {
    classicEntries = classicResult.value;
    classicGroups = groupClassicSoftwareEntries(classicEntries);
    selectedIds = resolveInitialClassicSoftwareSelection(classicEntries, options?.initialSelection);
    setTabCount("apps", classicGroups.apps.length);
    setTabCount("themes", classicGroups.themes.length);
    setTabCount("addons", classicGroups.addons.length);
    setTabCount("links", classicGroups.linkOuts.length);
  } else {
    classicError = humanizeStageError(String(classicResult.reason));
    setTabCount("apps", null);
    setTabCount("themes", null);
    setTabCount("addons", null);
    setTabCount("links", null);
  }

  if (catalogResult.status === "fulfilled") {
    catalogEntries = catalogResult.value;
    setTabCount("games", catalogEntries.length);
  } else {
    catalogError = humanizeStageError(String(catalogResult.reason));
    setTabCount("games", null);
  }

  loaded = true;
  renderActiveTab();
  body.focus();
}

async function resolveCatalogEntry(
  vmId: string,
  entry: CatalogEntry,
  body: HTMLElement,
  backToList: () => void,
  closeModal: (origin?: ModalCloseOrigin) => void,
  writable = false,
): Promise<void> {
  const operationId = crypto.randomUUID();
  body.innerHTML = `<p>Fetching "${escapeHtml(entry.title)}"…</p>`;
  // Internet Archive entries actually hit the network here (and can be multi-megabyte); a
  // Macintosh Garden entry never does (see catalogSourceLabel) -- name the real phase rather than
  // a generic "working" label. "Fetching" rather than "Downloading": resolve_catalog_entry can
  // also resolve to a checksum-verified cache hit with no network at all (see catalog.py's
  // Fetched.cached), and this label is chosen before that outcome is known.
  //
  // One continuous withStorageBusy scope covers fetch through stage through insert -- the
  // nested stageAndInsert call below passes skipBusy so it updates this same scope's label
  // (via setStorageBusyLabel) instead of opening and tearing down its own, which would flicker
  // the overlay off and back on between phases. The overlay's z-index sits above the catalogue
  // modal, so the close button stays genuinely unreachable (see isModalCloseBlocked) for the
  // whole span, not just the network part.
  //
  // A Macintosh Garden entry does no work here at all -- it only opens a browser tab a moment
  // later -- so its label says "Opening", never "Checking", which would claim the app is
  // inspecting a file that does not exist yet.
  const busyLabel = entry.source === "internet-archive"
    ? `Fetching "${entry.title}"…`
    : `Opening "${entry.title}"'s page…`;
  const busyDetail = entry.source === "internet-archive"
    ? "Downloading from the Internet Archive."
    : "This won't take long.";
  try {
    await withStorageBusy(vmId, busyLabel, () => withSoftwareProgress(operationId, async () => {
      const resolution = await invoke<CatalogResolution>("resolve_catalog_entry", { id: entry.id, operationId });
      const outcome = catalogResolutionOutcome(resolution);
      if (outcome.kind === "insert") {
        // "programmatic": this call runs from inside the withStorageBusy scope this very
        // function opened above, so the ordinary user-close gate must not apply here -- see
        // ModalCloseOrigin's doc comment for the regression this distinction exists to prevent.
        closeModal("programmatic");
        setStorageBusyLabel(`Preparing "${entry.title}"…`, "Unpacking and building a disc Mac OS can read.");
        await stageAndInsert(vmId, outcome.path, {
          title: entry.title,
          sourceCached: outcome.cached,
          skipBusy: true,
          writable,
          operationId,
          onFailure: (headline, detail) => {
            // Reopen the Games tab and say it there. The modal is already closed by this point --
            // deliberately, so the guest is visible while a title downloads -- so a toast was
            // the only report, arriving with nothing on screen tying it to what was asked for.
            void showCatalogModal(vmId, {
              initialTab: "games",
              failure: {
                title: `Could not get "${entry.title}"`,
                headline,
                detail,
              },
            });
          },
        });
        return;
      }
      // A link-out is a normal, deliberate outcome for this source, not an error -- deliberately
      // not a toast styled or worded like a failure. See catalogResolutionOutcome's doc comment.
      await closeSoftwareCancellation(operationId);
      if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
        window.dispatchEvent(new Event("ns-ui-test-linkout-noncancellable"));
      }
      await openExternal(outcome.url);
      body.innerHTML = `
        <div class="catalog-linkout">
          <p><strong>${escapeHtml(entry.title)}'s page is open in your browser.</strong></p>
          <p>${escapeHtml(outcome.message)}</p>
          ${outcome.reasonDetail ? renderDisclosure({ className: "catalog-linkout__why", summary: "Why does this one work differently?", body: `
            <p>${escapeHtml(outcome.reasonDetail)}</p>
          ` }) : ""}
          <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>
        </div>`;
      body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
    }), busyDetail);
  } catch (err) {
    if (String(err).includes("__SHEEP_CANCELLED__")) {
      showToast(`Cancelled getting "${entry.title}".`, "info");
      body.innerHTML = `<p>Getting "${escapeHtml(entry.title)}" was cancelled.</p>
        <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>`;
      body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
      return;
    }
    const { headline, detail } = humanizeStageError(String(err));
    body.innerHTML = `
      <p>Could not get "${escapeHtml(entry.title)}". ${escapeHtml(headline)}</p>
      ${detail ? `<p>${escapeHtml(detail)}</p>` : ""}
      <button type="button" class="btn btn-secondary btn-sm" data-action="catalog-back">Back to Library</button>`;
    body.querySelector('[data-action="catalog-back"]')?.addEventListener("click", backToList);
  }
}

interface StagedClassicSoftware {
  path: string;
  volume: string;
  cached: boolean;
  kind: string;
  renamed?: NameChange[];
}

async function finishClassicSoftwareInsert(
  vmId: string,
  staged: StagedClassicSoftware,
  beforeAnnounce?: () => void,
): Promise<void> {
  saveDiscTitle(staged.path, CLASSIC_SOFTWARE_VOLUME_NAME);
  vms = await loadVms();
  await emit("vm-updated", { id: vmId });
  beforeAnnounce?.();
  showToast(CLASSIC_SOFTWARE_INSERTED_TOAST, "success");
  reportStagedRenames(staged.renamed);
}

// Pending optical-swap triggers registered while `#classic-software-swap-modal` is open
// on the optical fallback path; fired automatically if Mac OS 9 ejects the blocking disc.
const pendingOpticalSwapRetryByVm = new Map<string, () => void>();

/**
 * Guide the user through swapping discs when the Classic Software image is already staged and
 * cached, but another disc (commonly SheepStation Guest Tools) still occupies the Mac's single
 * optical drive. Keeps `staged.path` in hand so retrying never re-downloads, and requires ejecting
 * inside Mac OS first so Finder unmounts the previous volume cleanly without error -50.
 */
async function showClassicSoftwareSwapModal(
  vmId: string,
  staged: StagedClassicSoftware,
): Promise<boolean> {
  vms = await loadVms();
  const currentDiscPath = vms.find((item) => item.id === vmId)?.runtime_optical_media ?? null;
  const currentDiscName = currentDiscPath ? discLabelFor(currentDiscPath) : null;
  const currentDiscHtml = currentDiscName
    ? `<strong>${escapeHtml(currentDiscName)}</strong>`
    : "the current disc";
  const mountedSubjectHtml = currentDiscName
    ? `<strong>${escapeHtml(currentDiscName)}</strong>`
    : "another disc";

  let inFlight = false;
  let retryQueued = false;
  let inserted = false;
  try {
    inserted = await openModal<boolean>({
      id: "classic-software-swap-modal",
      title: "Swap Disc to Insert Classic Software",
      cancelValue: false,
      describedBy: "classic-software-swap-desc",
      busy: () => storageBusy ?? (inFlight ? { vmId, label: "Inserting disc…" } : null),
      body: `
        <p id="classic-software-swap-desc">Your <strong>${escapeHtml(CLASSIC_SOFTWARE_VOLUME_NAME)}</strong> disc is ready, but ${mountedSubjectHtml} is currently in the optical drive.</p>
        <p class="ss-text-muted">Quit any open app from ${currentDiscHtml} (such as <strong>Get Classic Software</strong>), then eject it inside Mac OS 9 (select it on the desktop and press <strong>Command-Y</strong>, or drag it to the Trash). SheepStation will insert Classic Software automatically, or click <strong>Insert Disc</strong>.</p>
        <p class="modal-panel__error classic-software-swap__status" data-modal="status" role="alert" hidden></p>
        <div class="modal-panel__actions">
          <button type="button" class="btn btn-secondary" data-modal="cancel">Cancel</button>
          <button type="button" class="btn btn-primary" data-modal="insert-disc">Insert Disc</button>
        </div>`,
      onSubmit: (shell) => {
        shell.query<HTMLButtonElement>('[data-modal="insert-disc"]')?.click();
      },
      wire: (shell) => {
        const statusEl = shell.query<HTMLElement>('[data-modal="status"]');
        const cancelBtn = shell.query<HTMLButtonElement>('[data-modal="cancel"]');
        const insertBtn = shell.query<HTMLButtonElement>('[data-modal="insert-disc"]');

        const setWorking = (working: boolean) => {
          inFlight = working;
          if (cancelBtn) cancelBtn.disabled = working;
          if (insertBtn) {
            insertBtn.disabled = working;
            insertBtn.textContent = working ? "Inserting…" : "Insert Disc";
          }
        };

        const showStatus = (message: string) => {
          if (!statusEl) return;
          statusEl.textContent = message;
          statusEl.hidden = false;
        };

        const clearStatus = () => {
          if (!statusEl) return;
          statusEl.textContent = "";
          statusEl.hidden = true;
        };

        const attemptInsert = async () => {
          if (inFlight || shell.isBlocked()) return;
          retryQueued = false;
          clearStatus();
          setWorking(true);
          try {
            await invoke("insert_runtime_optical", { id: vmId, path: staged.path });
            await finishClassicSoftwareInsert(vmId, staged, () => {
              inFlight = false;
              shell.resolveWith(true);
            });
          } catch (err) {
            setWorking(false);
            if (isOpticalDriveOccupiedError(err)) {
              if (retryQueued) {
                retryQueued = false;
                void attemptInsert();
                return;
              }
              showStatus(
                "The previous disc is still mounted. Quit any app running from it (such as Get Classic Software), eject it in Mac OS 9 with Command-Y or the Trash, then click Insert Disc again.",
              );
              shell.focus(insertBtn);
            } else {
              const { headline, detail } = humanizeStageError(String(err));
              showStatus(detail ? `${headline} ${detail}` : headline);
              shell.focus(insertBtn);
            }
          }
        };

        pendingOpticalSwapRetryByVm.set(vmId, () => {
          if (inFlight) {
            retryQueued = true;
            return;
          }
          void attemptInsert();
        });
        insertBtn?.addEventListener("click", () => {
          void attemptInsert();
        });
        return insertBtn;
      },
    });
  } finally {
    pendingOpticalSwapRetryByVm.delete(vmId);
  }
  if (inserted) {
    render();
  }
  return inserted;
}

type PartialFailureDecision = "continue" | "back" | "cancel";

async function showClassicSoftwarePartialFailureModal(
  failed: FailedClassicSoftwareItem,
  remainingCount: number,
  humanized: { headline: string; detail?: string },
): Promise<PartialFailureDecision> {
  const remainingLabel = remainingCount === 1
    ? "the other selected item"
    : `the other ${remainingCount} selected items`;
  return openModal<PartialFailureDecision>({
    id: "classic-software-partial-failure-modal",
    title: `Could not prepare “${failed.entry.title}”`,
    cancelValue: "cancel",
    describedBy: "classic-software-partial-failure-desc",
    busy: () => storageBusy,
    body: `
      <p id="classic-software-partial-failure-desc">${escapeHtml(humanized.headline)}</p>
      ${humanized.detail ? `<p class="ss-text-muted">${escapeHtml(humanized.detail)}</p>` : ""}
      <p class="ss-text-muted">You can continue preparing ${escapeHtml(remainingLabel)} without <strong>${escapeHtml(failed.entry.title)}</strong>, or go back to change your selection.</p>
      <div class="modal-panel__actions">
        <button type="button" class="btn btn-secondary" data-modal="back">Back to Library</button>
        <button type="button" class="btn btn-primary" data-modal="continue">Continue Without ${escapeHtml(failed.entry.title)}</button>
      </div>`,
    onSubmit: (shell) => {
      shell.query<HTMLButtonElement>('[data-modal="continue"]')?.click();
    },
    wire: (shell) => {
      const continueBtn = shell.query<HTMLButtonElement>('[data-modal="continue"]');
      shell.query<HTMLButtonElement>('[data-modal="back"]')?.addEventListener("click", () => {
        if (!shell.isBlocked()) shell.resolveWith("back");
      });
      continueBtn?.addEventListener("click", () => {
        if (!shell.isBlocked()) shell.resolveWith("continue");
      });
      return continueBtn;
    },
  });
}

async function stageAndInsertClassicSoftware(
  vmId: string,
  ids: string[],
  closeModal: (origin?: ModalCloseOrigin) => void,
  returnTab: SoftwareLibraryTab = "apps",
  entries: readonly ClassicSoftwareEntry[] = [],
): Promise<void> {
  const operationId = crypto.randomUUID();
  let pendingSwap: StagedClassicSoftware | null = null;
  let mountedDirect = false;
  try {
    await withStorageBusy(
      vmId,
      "Preparing Classic Software…",
      () => withSoftwareProgress(operationId, async () => {
        closeModal("programmatic");
        const staged = await invoke<StagedClassicSoftware>("stage_classic_software", { operationId, ids });
        await closeSoftwareCancellation(operationId);
        saveDiscTitle(staged.path, CLASSIC_SOFTWARE_VOLUME_NAME);

        // Prefer read-only, session-only `#1012` volume attachment on running Macs where the
        // `.Disk` driver is open so Classic Software mounts right beside Guest Tools without
        // forcing a disc swap. Fall back to the optical drive when stopped or unavailable.
        let useDirectMount = false;
        if (runningVmIds.has(vmId)) {
          const wv = await refreshWritableVolumes(vmId);
          useDirectMount = Boolean(wv?.supported && wv.driverOpen);
        }

        if (useDirectMount) {
          setStorageBusyLabel(
            `Mounting "${CLASSIC_SOFTWARE_VOLUME_NAME}"…`,
            "Attaching the volume to your Mac.",
          );
          try {
            const result = await invoke<VolumeActionResult>("attach_classic_software_volume", {
              id: vmId,
              sourcePath: staged.path,
              label: CLASSIC_SOFTWARE_VOLUME_NAME,
            });
            if (result.ok) {
              vms = await loadVms();
              await refreshWritableVolumes(vmId);
              await emit("vm-updated", { id: vmId });
              mountedDirect = true;
              showToast(CLASSIC_SOFTWARE_MOUNTED_TOAST, "success", 8000);
              reportStagedRenames(staged.renamed);
              return;
            }
          } catch {
            // Fall through to the optical drive path below rather than discarding the
            // already-staged image with a misleading preparation error.
          }
        }

        setStorageBusyLabel(`Inserting "${CLASSIC_SOFTWARE_VOLUME_NAME}"…`, "Inserting the disc.");
        try {
          await invoke("insert_runtime_optical", { id: vmId, path: staged.path });
        } catch (insertErr) {
          if (isOpticalDriveOccupiedError(insertErr)) {
            // Let the busy overlay tear down cleanly before opening the interactive swap dialog
            // (openModal sits underneath #storage-busy-overlay and blocks clicks while busy).
            pendingSwap = staged;
            return;
          }
          throw insertErr;
        }
        await finishClassicSoftwareInsert(vmId, staged);
      }),
      "Downloading, verifying, and building a Classic Software volume.",
    );
  } catch (err) {
    if (String(err).includes("__SHEEP_CANCELLED__")) {
      showToast("Classic Software preparation was cancelled. Incomplete work was removed.", "info");
      return;
    }
    const humanized = humanizeStageError(String(err));
    const failedItem = identifyFailedClassicSoftwareItem(err, entries, ids);
    const remainingIds = failedItem ? ids.filter((id) => id !== failedItem.entry.id) : [];
    if (failedItem && remainingIds.length > 0) {
      const decision = await showClassicSoftwarePartialFailureModal(
        failedItem,
        remainingIds.length,
        humanized,
      );
      if (decision === "continue") {
        await stageAndInsertClassicSoftware(vmId, remainingIds, () => {}, returnTab, entries);
      } else if (decision === "back") {
        void showCatalogModal(vmId, {
          initialTab: isSelectableSoftwareTab(returnTab) ? returnTab : "apps",
          initialSelection: remainingIds,
          failure: {
            title: `Skipped ${failedItem.entry.title}`,
            headline: humanized.headline,
            detail: humanized.detail,
          },
        });
      }
      return;
    }
    void showCatalogModal(vmId, {
      initialTab: isSelectableSoftwareTab(returnTab) ? returnTab : "apps",
      initialSelection: ids,
      failure: {
        title: "Could not prepare Classic Software",
        headline: humanized.headline,
        detail: humanized.detail,
      },
    });
    return;
  }
  if (mountedDirect) {
    // Return focus to the Mac window so the user lands directly on the auto-loaded
    // Get Classic Software installer (or the newly mounted desktop volume).
    void invoke("show_vm_window", { id: vmId }).catch(() => {});
  }
  if (pendingSwap) {
    await showClassicSoftwareSwapModal(vmId, pendingSwap);
  }
}

/**
 * Say what `sheep stage` had to shorten, once the disc is actually on its way.
 *
 * AFTER, not before: the Library path shortens rather than offering (the user did not author
 * the filenames inside a downloaded archive and cannot change them, so there is no decision to
 * put in front of them -- see `stagedRenameReport`), and this is the only place they learn a
 * file is under a different name than the one the archive gave it. Its own toast rather than a
 * clause bolted onto the success line, because the success line is read as "done" and this is
 * read as "and here is what to know"; and a long one, because a list of names is something the
 * reader has to actually look at.
 */
function reportStagedRenames(changes: NameChange[] | undefined): void {
  const report = stagedRenameReport(changes ?? []);
  if (report) showToast(report, "info", 15000);
}

/**
 * The single shared path from "a host file" to "inserted in the guest" -- the picker, both
 * drag-drop sites, and the catalogue all call this, never their own copy of it.
 *
 * `stage_software` runs `unar` and native HFS+ staging (`native-hfsplus.py`) synchronously on
 * the Rust side (seconds to low minutes for a large title) with no phase callback, so there is nothing to show but a named,
 * indeterminate "working" state -- unlike `sourceCached`, which the catalogue path already knows
 * before calling in, there is no cheap way to get real byte-level progress out of that step
 * without restructuring the CLI into a streaming/polling protocol, which is disproportionate to
 * what this gap needs (see the progress-feedback report for the fuller reasoning).
 *
 * `withStorageBusy` covers the whole screen for the duration (see its doc comment) -- there is no
 * cancel here, and deliberately no button that looks like one; closing a modal behind the overlay
 * does not stop the work, so the overlay staying up while it is covered is the honest state to
 * show, not a bug to route around.
 *
 * `opts.skipBusy` lets a caller that is already inside its own `withStorageBusy` scope (the
 * catalogue path, mid-fetch) hand off to this function without the nested call tearing down the
 * outer scope's overlay early.
 */
async function stageAndInsert(
  id: string,
  sourcePath: string,
  opts?: {
    title?: string;
    sourceCached?: boolean;
    skipBusy?: boolean;
    writable?: boolean;
    operationId?: string;
    /** Stage a lone ordinary file as a one-file disc (`sheep stage --allow-file`). Only the
     *  Machine-window drop fallback sets this; every other caller keeps the refusal. */
    allowFile?: boolean;
    /** Handle the failure in context. When given, no toast is shown. */
    onFailure?: (headline: string, detail?: string) => void;
  },
): Promise<void> {
  const run = async () => {
    try {
      // `volumeNameFor` is the single place that decides what volume name a title resolves to
      // (truncation for HFS's 27-character limit, colon replacement) -- request exactly that
      // name from the backend, then remember/display that SAME name, so the disc's desktop icon
      // and every SheepStation surface never disagree about what to call it.
      const requestedVolumeName = opts?.title ? volumeNameFor(opts.title) : undefined;
      const staged = await invoke<{
        path: string; volume: string; cached: boolean; kind: string; renamed?: NameChange[];
      }>("stage_software", { path: sourcePath, volumeName: requestedVolumeName,
        operationId: opts?.operationId, allowFile: opts?.allowFile === true });
      await closeSoftwareCancellation(opts?.operationId);
      const displayName = requestedVolumeName ?? staged.volume;
      saveDiscTitle(staged.path, displayName);
      if (opts?.writable) {
        // COPY-ON-ATTACH: `attach_library_volume` materialises a working copy beside the
        // VM and attaches THAT. The staged cache file is never handed to the guest, which
        // writes through to whatever image it is given -- so a second "Get" still returns
        // the bytes the content hash names.
        const incomingPath = await invoke<string>("resolve_writable_volume_path", {
          id, sourcePath: staged.path, label: displayName,
        });
        const persistence = await resolveWritablePersistenceForAttach(
          id, incomingPath, displayName, null, true,
        );
        if (persistence.action === "tell") {
          showToast(persistence.message, "info", 4000);
          return;
        }
        setStorageBusyLabel(
          `Making a writable copy of "${displayName}"…`,
          "Copying so your saves are kept and the library copy stays untouched.",
        );
        const result = await invoke<VolumeActionResult>("attach_library_volume", {
          id, sourcePath: staged.path, label: displayName, readOnly: false,
          sessionOnly: persistence.sessionOnly,
        });
        vms = await loadVms();
        await refreshWritableVolumes(id);
        await emit("vm-updated", { id });
        announceVolumeAction(
          result,
          persistence.sessionOnly
            ? `"${displayName}" is on its way to the Mac for this session only.`
            : `"${displayName}" is on its way to the Mac -- anything you do with it is kept.`,
        );
        reportStagedRenames(staged.renamed);
        return;
      }
      setStorageBusyLabel(`Inserting "${displayName}"…`, "Inserting the disc.");
      await invoke("insert_runtime_optical", { id, path: staged.path });
      vms = await loadVms();
      await emit("vm-updated", { id });
      // opts.sourceCached (set only by the catalogue path) answers "did this need a network
      // fetch": whether the *next* click on this title will be instant. staged.cached answers a
      // different question -- whether the built disc image was reused -- and is what the picker
      // and drag-drop paths fall back to, since there is no download involved for a local file.
      const verb = opts?.sourceCached !== undefined
        ? (opts.sourceCached ? "Inserted" : "Downloaded and inserted")
        : "Inserted";
      showToast(`${verb} "${displayName}" -- look for it on the Mac's desktop.`, "success");
      reportStagedRenames(staged.renamed);
      // No render() here: `run` is always invoked from inside a `withStorageBusy` scope (either
      // this function's own, below, or the caller's when `opts.skipBusy` is set -- see
      // resolveCatalogEntry), and that scope's `finally` always renders once, unconditionally,
      // when it clears. A second render() here used to fire first, mid-scope, tearing down and
      // reconnecting the Console's RFB display a beat before the finally one did it again --
      // two avoidable flickers stacked on the one the finally render already causes.
    } catch (err) {
      if (String(err).includes("__SHEEP_CANCELLED__")) {
        showToast("Software preparation was cancelled. Incomplete work was removed.", "info");
        return;
      }
      const { headline, detail } = humanizeStageError(String(err));
      // A caller that can show the failure IN CONTEXT takes it instead of a toast. The
      // catalogue closes its modal before staging starts -- so the guest stays visible during
      // a long download -- and a bare toast then arrived with nothing on screen connecting it
      // to what had been asked for (#1007). It reopens the list with the error instead.
      if (opts?.onFailure) opts.onFailure(headline, detail);
      else showToast(`Could not add software. ${headline}${detail ? ` ${detail}` : ""}`, "error", 10000);
    }
  };
  if (opts?.skipBusy) {
    await run();
  } else {
    const label = opts?.title ? `Preparing "${opts.title}"…` : "Preparing disc…";
    const operationId = opts?.operationId ?? crypto.randomUUID();
    if (opts) opts.operationId = operationId;
    else opts = { operationId };
    await withStorageBusy(id, label, () => withSoftwareProgress(operationId, run),
      "Unpacking and building a disc Mac OS can read.");
  }
}

/**
 * Say what happened to a disk, in the register the outcome deserves.
 *
 * `refused-busy` is the case this exists for. The Finder's Desktop Manager writes to
 * these volumes constantly, so a refusal arrives at moments the user cannot predict --
 * it gets a plain sentence and an ordinary toast, never an error styling, never a
 * silent no-op, and never a retry that forces the unmount.
 */
function announceVolumeAction(result: VolumeActionResult, fallback = "Done."): void {
  const { message, tone, durationMs } = volumeActionToast({ ...result, message: result.message || (result.ok ? fallback : "") });
  showToast(message, tone, durationMs);
}

/**
 * Quick drop: copy host files onto a writable volume and give it straight back.
 *
 * ONE COHERENCE WINDOW PER DROP, not per file, and deliberately not a watched folder
 * that syncs on change: the volume has to leave the Mac and come back for each window,
 * so a watcher would unmount and re-present it every few hundred milliseconds -- visible
 * on the Mac's desktop, and colliding constantly with the busy refusal.
 */
async function copyFilesOntoVolume(
  id: string,
  path: string,
  files: string[],
  opener: HTMLElement | null = null,
): Promise<void> {
  // Asked BEFORE anything is staged, and before the coherence window opens. A drop whose
  // names the Mac cannot take used to be renamed silently -- and, worse, two long names that
  // truncated to the same thing landed on one file, with the second replacing the first. The
  // offer and the copy share one helper, so what is shown is what is written.
  let renamed: NameChange[] = [];
  try {
    renamed = await invoke<NameChange[]>("preview_drop_name_changes", { files });
  } catch (err) {
    showToast(`Could not check those filenames: ${err}`, "error", 10000);
    return;
  }
  if (renamed.length > 0) {
    const plan = renameOfferPlan(
      await showShortenNamesModal(renamed, "Rename and Copy", opener),
      renamed,
      "Nothing was copied. The files still have their full names on this computer.",
    );
    if (plan.action === "tell") {
      showToast(plan.message, "info", 5000);
      return;
    }
  }
  const label = files.length === 1 ? "Copying 1 file…" : `Copying ${files.length} files…`;
  try {
    await withStorageBusy(id, label, async () => {
      const result = await invoke<VolumeActionResult>("drop_files_on_volume", { id, path, files });
      announceVolumeAction(result, "The files are on the disk.");
      // Reported only once the copy worked, so the new name names something that exists.
      if (renamed.length > 0) showToast(renameReport(renamed), "info", 10000);
      await refreshWritableVolumes(id);
    }, "Putting the disk away for a moment, writing, and giving it straight back.");
  } catch (err) {
    showToast(`Could not copy onto that disk: ${err}`, "error", 10000);
  }
  render();
}

/** Host-space check for the chosen Fresh Install size (same rule as create_vm). */
async function recheckSystemDiskCapacity() {
  const gib = wizardState.systemDiskGiB;
  wizardState.systemDiskSizeError = "";
  render();
  try {
    const summary = await invoke<string>("check_native_system_disk_capacity", { gib });
    if (wizardState.systemDiskGiB !== gib) return;
    wizardState.mediaDetail = replaceCapacitySummary(wizardState.mediaDetail, summary);
  } catch (err) {
    if (wizardState.systemDiskGiB !== gib) return;
    wizardState.systemDiskSizeError = String(err);
  }
  render();
}

async function validateNewWorldMedia(path: string) {
  const romOverride = wizardState.romOverride ? wizardState.romPath : null;
  wizardState.mediaReady = null;
  wizardState.mediaDetail = "Checking media and launch prerequisites…";
  render();
  try {
    // The preflight checks room for the SMALLEST offered disk, so a host that cannot hold the
    // default still reaches the size menu; the chosen size is then checked on its own below.
    const detail = await invoke("preflight_newworld_media", { path, romOverride, systemDiskGib: Math.min(...nativeSystemDiskChoices) }) as string;
    if (wizardState.machineTarget !== "newworld" || wizardState.diskPath !== path || (wizardState.romOverride ? wizardState.romPath : null) !== romOverride) return;
    wizardState.mediaDetail = detail;
    wizardState.mediaReady = true;
    void recheckSystemDiskCapacity();
    // #2640: ask whether this installer can pre-format the new system disk. Never blocks: any
    // failure leaves the honest "(unformatted)" Review line and the Initialize guidance.
    wizardState.preformatReady = null;
    void invoke<SystemDiskPreformatCheck>("check_system_disk_preformat", { path })
      .then((check) => {
        if (wizardState.diskPath !== path) return;
        wizardState.preformatReady = check.ready;
        render();
      })
      .catch(() => {
        if (wizardState.diskPath === path) wizardState.preformatReady = false;
      });
  } catch (err) {
    if (wizardState.machineTarget !== "newworld" || wizardState.diskPath !== path || (wizardState.romOverride ? wizardState.romPath : null) !== romOverride) return;
    wizardState.mediaReady = false;
    wizardState.mediaDetail = String(err);
  }
  render();
}

async function validateNewWorldSystemDisk(path: string) {
  const romOverride = wizardState.romOverride ? wizardState.romPath : null;
  wizardState.mediaReady = null;
  wizardState.importPlan = null;
  wizardState.mediaDetail = "Inspecting the system disk and host capacity…";
  render();
  try {
    const plan = await invoke("preflight_newworld_system_disk", { path, romOverride }) as ImportPlan;
    if (wizardState.machineTarget !== "newworld" || wizardState.targetDiskPath !== path || (wizardState.romOverride ? wizardState.romPath : null) !== romOverride) return;
    wizardState.importPlan = plan;
    wizardState.mediaReady = plan.canCompleteSafely;
    wizardState.mediaDetail = plan.canCompleteSafely
      ? `Ready to import “${plan.volume}” into a managed copy. The original disk will never be attached or changed.`
      : `Import refused: ${formatGiB(plan.availableBytes)} is available, but the worst-case copy plus safety headroom requires ${formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes)}.`;
  } catch (err) {
    if (wizardState.machineTarget !== "newworld" || wizardState.targetDiskPath !== path || (wizardState.romOverride ? wizardState.romPath : null) !== romOverride) return;
    wizardState.mediaReady = false;
    wizardState.mediaDetail = String(err);
  }
  render();
}

async function revalidateWizardBootMedia() {
  if (wizardState.targetDiskMode === "existing" && wizardState.targetDiskPath) {
    await validateNewWorldSystemDisk(wizardState.targetDiskPath);
  } else if (wizardState.diskPath) {
    await validateNewWorldMedia(wizardState.diskPath);
  } else {
    wizardState.mediaReady = null;
  }
}

async function confirmNewWorldImport(): Promise<boolean> {
  if (wizardState.machineTarget !== "newworld" || wizardState.targetDiskMode !== "existing") return true;
  const plan = wizardState.importPlan;
  if (!plan || !plan.canCompleteSafely) return false;
  return askConfirm({
    id: "newworld-import-confirm",
    title: `Import ${plan.diskName} as a Managed System Disk?`,
    confirmLabel: "Import",
    busy: () => storageBusy,
    body: `
      ${plan.requiresLargeConfirmation
        ? `<p><strong>This disk is 20 GiB or larger.</strong> Confirm that you intend to create
             this managed copy.</p>`
        : ""}
      <dl class="plan-figures">
        <dt>Volume</dt><dd>${escapeHtml(plan.volume)}</dd>
        <dt>Logical size</dt><dd>${escapeHtml(formatGiB(plan.logicalBytes))}</dd>
        <dt>Filesystem-reported allocation</dt><dd>${escapeHtml(formatGiB(plan.allocatedBytes))}</dd>
        <dt>Available host space</dt><dd>${escapeHtml(formatGiB(plan.availableBytes))}</dd>
        <dt>Worst-case full copy</dt><dd>${escapeHtml(formatGiB(plan.worstCaseAdditionalBytes))}</dd>
        <dt>Safety headroom</dt><dd>${escapeHtml(formatGiB(plan.safetyHeadroomBytes))}</dd>
      </dl>
      <p class="ss-text-muted">SheepStation prefers a copy-on-write clone. This authorizes a full
        copy if cloning is unavailable. The original remains untouched.</p>`,
  });
}

/**
 * Choose the wizard's Mac OS target on step 1: by the user's click, or by the wizard itself when
 * it opens with Mac OS 9.2.2 preselected (#2530). Choosing a different target clears what the
 * previous one set up; re-choosing the selected card is a no-op unless its check failed (see
 * isWizardTargetReselect).
 */
async function selectWizardTarget(machineTarget: "oldworld" | "newworld") {
  if (isWizardTargetReselect(wizardState.machineTarget, wizardState.targetReady, machineTarget)) return;
  wizardState.machineTarget = machineTarget;
  wizardState.targetReady = machineTarget === "oldworld" ? true : null;
  wizardState.targetDetail = machineTarget === "newworld" ? "Checking that this computer is ready for Mac OS 9.2.2…" : "";
  wizardState.romPath = "";
  wizardState.romOverride = false;
  wizardState.romName = "";
  wizardState.romStatus = "";
  wizardState.diskPath = "";
  wizardState.cdPath = "";
  wizardState.mediaReady = null;
  wizardState.mediaDetail = "";
  wizardState.importPlan = null;
  wizardState.diskMode = machineTarget === "newworld" ? "existing" : "create";
  wizardState.targetDiskMode = machineTarget === "newworld" ? "create" : "none";
  wizardState.targetDiskPath = "";
  wizardState.osTarget = machineTarget === "newworld" ? "macos922" : "";
  wizardState.ramMb = 256;
  wizardState.screen = "win/800/600";
  render();
  if (machineTarget === "newworld") {
    await refreshNewWorldSupport();
  }
}

async function refreshNewWorldSupport() {
  wizardState.targetReady = null;
  wizardState.targetDetail = "Checking NewWorld support…";
  render();
  try {
    const support = await invoke("get_target_support", { target: "newworld" }) as TargetSupport;
    if (wizardState.machineTarget !== "newworld") return;
    wizardState.targetReady = support.available;
    wizardState.targetDetail = support.detail;
    // Do not clobber a ROM the user chose deliberately: this runs again whenever the step is
    // revisited, and the registry answer is only the default.
    if (!wizardState.romOverride) wizardState.romPath = support.romPath;
  } catch (err) {
    if (wizardState.machineTarget !== "newworld") return;
    wizardState.targetReady = false;
    wizardState.targetDetail = String(err);
  }
  render();
}

function renderVmRow(vm: VmProfile): string {
  const isRunning = runningVmIds.has(vm.id);
  const isSleeping = isRunning && sleepingVmIds.has(vm.id);
  const hasSuspended = !isRunning && Boolean(findActiveSuspendedSnapshot(snapshotsByVm.get(vm.id) ?? []));
  const isSelected = vm.id === selectedVmId;
  const screenshotSrc = vmScreenshots.get(vm.id);
  // Once the guest has reported its own version, that is strictly better than the generation this
  // Mac belongs to -- and printing both gave rows like "Mac OS 9.2 - Mac OS 9.2.1", which then
  // truncated to two identical-looking lines.
  const detected = vm.os_version ? escapeHtml(vm.os_version) : "";
  const targetLabel = detected || machineTargetSummary(vm);
  const launchTs = vmLaunchTimestamps.get(vm.id);
  const elapsed = isRunning && launchTs ? formatElapsed(launchTs) : "";
  const stateLabel = !isRunning
    ? (hasSuspended ? "Suspended" : "Stopped")
    : isSleeping
      ? `Sleeping${elapsed ? " · " + elapsed : ""}`
      : `Running${elapsed ? " · " + elapsed : ""}`;
  return `
    <div class="vm-row ${isRunning ? "vm-row--running" : ""} ${isSelected ? "vm-row--selected" : ""}"
         data-id="${escapeAttr(vm.id)}"
         data-name="${escapeAttr(vm.name)}"
         data-action="select-vm"
         role="option"
         aria-selected="${isSelected}"
         tabindex="0">
      <div class="vm-row__thumb">
        ${screenshotSrc
          ? `<img src="${screenshotSrc}" alt="" class="vm-row__thumb-img" />`
          : workspaceIcon("display")
        }
        ${isRunning ? '<span class="vm-row__live-dot"></span>' : ""}
      </div>
      <div class="vm-row__info">
        <span class="vm-row__name" title="${escapeAttr(vm.name)}">${escapeHtml(vm.name)}</span>
        <span class="vm-row__meta">${targetLabel}</span>
        <span class="vm-row__state">${stateLabel}</span>
      </div>
    </div>
  `;
}

/**
 * Shown when the library could not be read, in place of the invitation to create a Mac.
 *
 * The distinction is load-bearing rather than cosmetic. An unreadable manifest and a new install
 * both produce zero Macs, and offering "create your first Mac" over a damaged one is what led a
 * create to replace every existing profile record. The backend now refuses that write; this makes
 * the user's next action the right one instead of a refused one.
 */
function renderLibraryLoadError(detail: string): string {
  return `
    <div class="empty-state" role="alert">
      <div class="empty-icon" aria-hidden="true">⚠</div>
      <span class="empty-state__eyebrow">Library</span>
      <h2>Your Macs could not be loaded</h2>
      <p>Your Macs are still on disk. SheepStation will not change the library until it can read
         the existing one, so nothing has been lost by this error.</p>
      <pre class="empty-state__detail">${escapeHtml(detail)}</pre>
      <div class="empty-state__actions">
        <button class="btn btn-primary" data-action="reload-library">Try Again</button>
        <button class="btn btn-secondary" data-action="reveal-library">Show Library in Finder</button>
        <button class="btn btn-secondary" data-action="show-help">Help</button>
      </div>
    </div>
  `;
}

/**
 * Step zero: the app cannot run a Mac until it has an engine, so that is the whole screen.
 *
 * This replaces a first run that put a banner at the top, a DISABLED "New Mac" in the middle,
 * and the sentence explaining the disablement underneath it -- three places describing one
 * problem, with the action that actually unblocks the app in the one furthest from the eye.
 * Two independent reviewers led with that contradiction rather than with the missing engine.
 *
 * Help and Import Settings stay enabled and secondary: importing a preferences file genuinely
 * works without an engine, and an acceptance criterion satisfied by disabling it would be
 * satisfied by making the app worse. See the IA spec, section 3.5.
 */
function renderFirstRunSetup(): string {
  return `<div class="empty-state" role="region" aria-labelledby="first-run-heading">
    <h2 id="first-run-heading">Choose the emulator</h2>
    <p>Locate a SheepStation build of SheepShaver before creating a Mac.</p>
    <button class="btn btn-secondary" data-action="choose-emulator">Choose SheepShaver…</button>
    <a href="${EMULATOR_BUILD_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Build guide</a>
  </div>`;
}

function renderEmptyState(): string {
  return `<div class="empty-state"><h2>No Macs yet</h2>
    <p>Click New Mac to set up Mac OS 9.2.2.</p>
    <p class="ss-text-muted" data-first-run-needs>You supply a universal Mac OS 9.2.2 installer image or an installed system disk.</p>
    <a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Installer guide</a>
  </div>`;
}

/**
 * Why starting a Mac is unavailable, or null when it is available.
 *
 * One source for the banner and for every control that would start or create a Mac. They used to
 * be decided independently, so the app showed "cannot run a Mac" above an enabled Start button and
 * a fully walkable wizard -- and two user reviews independently led with that contradiction rather
 * than with the missing engine itself (#816).
 */
function macStartBlockedReason(): string | null {
  return emulatorUnavailable
    ? "SheepStation cannot find the SheepShaver emulator engine, so it cannot start a Mac yet."
    : null;
}

/** Attributes that disable a control and say why, for anything that would start or create a Mac. */
function blockedWhenNoEngine(): string {
  return startBlockedAttributes(macStartBlockedReason(), launchRecoveryRendered() ? "launch-recovery" : null);
}

/**
 * Whether this render puts `#launch-recovery` on the page (#2573). Mirrors renderLibrary():
 * the banner exists only in the Library, only while errorBanner is set, and not on the first-run
 * setup screen (no Macs and no engine), which replaces the banner with its own explanation.
 * If renderLibrary's branches change, change this with them, or disabled controls describe
 * themselves by an element that is not there.
 */
function launchRecoveryRendered(): boolean {
  if (currentView !== "library" || !errorBanner) return false;
  return !(vms.length === 0 && !libraryLoadError && emulatorUnavailable);
}

function refreshMediaHealthForVm(macId: string, force = false): void {
  if (runningVmIds.has(macId)) return;
  if (!force && vmMediaHealth.has(macId)) return;
  if (vmMediaHealthInFlight.has(macId)) return;
  vmMediaHealthInFlight.add(macId);
  void invoke<MediaHealthSummary>("get_vm_media_health", { id: macId })
    .then((summary) => {
      const prev = vmMediaHealth.get(macId);
      vmMediaHealth.set(macId, summary);
      if (
        currentView === "library"
        && selectedVmId === macId
        && JSON.stringify(prev) !== JSON.stringify(summary)
      ) {
        render();
      }
    })
    .catch(() => {
      // Transient metadata check failure; leave existing badge state alone.
    })
    .finally(() => {
      vmMediaHealthInFlight.delete(macId);
    });
}

function renderErrorBanner(): string {
  let html = renderLaunchRecoveryBanner({
    errorBanner,
    errorBannerVmId,
    errorMacName: errorBannerVmId ? vms.find((vm) => vm.id === errorBannerVmId)?.name : undefined,
    selectedVmId,
    emulatorUnavailable,
    buildGuideUrl: EMULATOR_BUILD_GUIDE_URL,
  });
  html += renderEngineWarningBanner(engineStatus);
  if (quarantineDetected) {
    html += renderQuarantineBanner();
  }
  return html;
}

function visibleLibraryMacs(): VmProfile[] {
  return filterAndSortMacs(vms, {
    query: libraryQuery,
    targetFilter: libraryTargetFilter,
    sortOrder: librarySortOrder,
    runningVmIds,
  });
}

// Opening a pointer or a Console command names a specific Mac. Do not let
// an old search silently redirect that explicit selection to the first match.
function revealLibraryMac(id: string) {
  if ((libraryQuery.trim() || libraryTargetFilter !== "all") && !visibleLibraryMacs().some((vm) => vm.id === id)) {
    libraryQuery = "";
    libraryTargetFilter = "all";
  }
  selectedVmId = id;
}

function renderLibrary(): string {
  const previewNotice = import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1"
    ? `<aside class="ui-preview-notice" role="note"><strong>UI preview build.</strong> File choosers are simulated here. Use the desktop build to select files.</aside>` : "";
  if (libraryLoadError) return `${previewNotice}${renderErrorBanner()}${renderLibraryLoadError(libraryLoadError)}`;
  const visibleVms = visibleLibraryMacs();
  const countLabel = visibleVms.length === vms.length ? `${vms.length}` : `${visibleVms.length} of ${vms.length}`;
  const hasActiveFilter = Boolean(libraryQuery.trim()) || libraryTargetFilter !== "all";
  // The detail pane and keyboard actions must never point outside the filtered list.
  const selected = visibleVms.find((vm) => vm.id === selectedVmId) ?? visibleVms[0];
  selectedVmId = selected?.id ?? null;
  ensurePrefsLoaded();
  // The chooser surfaces unfinished installation and recovery, not a permanent
  // success report. Installed-disk details and repair actions live in Settings.
  const recovery = selected?.machine_target === "newworld" && newWorldInstallPhase(selected) !== "installed" ? renderInstallCallout({
    phase: newWorldInstallPhase(selected), vmId: selected.id, running: runningVmIds.has(selected.id),
    imported: selected.system_disk_import != null, separateInstaller: selected.storage_topology === "native-separate-v1",
    failureDetail: selected.newworld_boot_detail,
  }) : "";
  return `
    ${previewNotice}
    ${vms.length === 0 && emulatorUnavailable ? "" : renderErrorBanner()}
    ${selected ? shutdownStallNoticeFor(selected.id, selected.name, "library") : ""}
    ${selected ? hangWatchNoticeFor(selected, "library") : ""}
    <div class="cc-master-detail">
      <div class="cc-sidebar">
        <div class="cc-sidebar__header"><strong>Macs</strong><span class="library-count">${countLabel}<span class="ss-sr-only"> Macs</span></span></div>
        ${vms.length ? `<div class="library-controls" role="search" aria-label="Filter and sort Macs">
          <label class="ss-sr-only" for="library-search">Search Macs</label>
          <input class="input library-controls__search" id="library-search" type="search" placeholder="Search Macs" value="${escapeAttr(libraryQuery)}" />
          <select class="input library-controls__select" id="library-filter" aria-label="Filter Macs">
            <option value="all" ${libraryTargetFilter === "all" ? "selected" : ""}>All</option>
            <option value="newworld" ${libraryTargetFilter === "newworld" ? "selected" : ""}>Mac OS 9.2.2</option>
            <option value="oldworld" ${libraryTargetFilter === "oldworld" ? "selected" : ""}>System 7–9.0.4</option>
            <option value="running" ${libraryTargetFilter === "running" ? "selected" : ""}>Running</option>
          </select>
          <select class="input library-controls__select" id="library-sort" aria-label="Sort Macs">
            <option value="default" ${librarySortOrder === "default" ? "selected" : ""}>Default Order</option>
            <option value="name-asc" ${librarySortOrder === "name-asc" ? "selected" : ""}>Name (A–Z)</option>
            <option value="name-desc" ${librarySortOrder === "name-desc" ? "selected" : ""}>Name (Z–A)</option>
            <option value="recent" ${librarySortOrder === "recent" ? "selected" : ""}>Last Started</option>
            <option value="running" ${librarySortOrder === "running" ? "selected" : ""}>Running First</option>
          </select>
        </div>` : ""}
        <div class="cc-list" ${visibleVms.length ? 'role="listbox" aria-label="Macs"' : 'aria-label="Empty Mac List"'}>
          ${visibleVms.length
            ? visibleVms.map(renderVmRow).join("")
            : hasActiveFilter
              ? `<div class="empty-state library-filter-empty" role="status"><p>No matching Macs.</p><button class="btn btn-secondary btn-sm" data-action="clear-library-filter">Clear Filter</button></div>`
              : emulatorUnavailable ? renderFirstRunSetup() : renderEmptyState()}
        </div>
        ${recovery.trim() ? `<div class="library-recovery">${recovery}</div>` : ""}
      </div>
      <div class="cc-detail${selected && runningVmIds.has(selected.id) ? " cc-detail--running" : ""}" data-scroll-key="${selected ? escapeAttr(selected.id) : ""}">
        <div class="cc-toolbar" role="toolbar" aria-label="Library tools"><button class="btn btn-secondary" data-action="wizard"${blockedWhenNoEngine()}>New Mac…</button></div>
        ${renderDetailPane()}
        <div class="library-utilities" role="toolbar" aria-label="Library utilities">
          ${developerToolsEnabled ? '<button class="btn btn-secondary" data-action="open-runs" title="Host-wide emulator diagnostics">Host Runs…</button>' : ""}
          <div class="library-utilities__row">
            ${selected ? `<button class="btn btn-secondary" data-action="vm-actions" data-id="${escapeAttr(selected.id)}" data-name="${escapeAttr(selected.name)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu">Actions<span class="menu-caret" aria-hidden="true"><svg viewBox="0 0 10 6" fill="none"><path d="m1 1 4 4 4-4" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg></span></button>` : ""}
            <button class="btn btn-secondary" data-action="show-help">Help</button>
          </div>
        </div>
      </div>
    </div>`;
}

async function refreshSnapshotsForVm(macId: string, shouldRender = true): Promise<void> {
  try {
    const list = await invoke<SnapshotSummary[]>("list_vm_snapshots", { id: macId });
    const prev = snapshotsByVm.get(macId);
    const wasLoaded = snapshotsLoadedForVm.has(macId);
    snapshotsByVm.set(macId, list);
    snapshotsLoadedForVm.add(macId);
    if (
      shouldRender &&
      currentView === "library" &&
      selectedVmId === macId &&
      (!wasLoaded || JSON.stringify(prev) !== JSON.stringify(list))
    ) {
      render();
    }
  } catch {
    snapshotsLoadedForVm.add(macId);
  }
}

function renderDetailPane(): string {
  const vm = vms.find((candidate) => candidate.id === selectedVmId);
  if (!vm) return `<div class="detail-header"><div class="detail-header__actions"><button class="btn btn-secondary" disabled>Mac Settings…</button><button class="btn btn-primary" disabled>Start Up</button></div></div>`;
  const id = escapeAttr(vm.id);
  const running = runningVmIds.has(vm.id);
  if (!snapshotsLoadedForVm.has(vm.id)) {
    void refreshSnapshotsForVm(vm.id);
  }
  const snapshotBusyLabel = snapshotBusyByVm.get(vm.id) ?? null;
  const snapshotBusy = Boolean(snapshotBusyLabel);
  const snapshotsHtml = renderSnapshotsSection({
    macId: vm.id,
    isRunning: running,
    isBusy: snapshotBusy,
    busyLabel: snapshotBusyLabel,
    snapshots: snapshotsByVm.get(vm.id) ?? [],
    resyncRtc: snapshotResyncRtcByVm.get(vm.id) ?? false,
    loaded: snapshotsLoadedForVm.has(vm.id),
  });
  if (!running) {
    refreshMediaHealthForVm(vm.id);
    const mediaHealthHtml = renderMediaHealthBadge(
      mergeProfileMediaHealth(vm, vmMediaHealth.get(vm.id) ?? null),
      vm.id,
    );
    const hasSuspended = Boolean(findActiveSuspendedSnapshot(snapshotsByVm.get(vm.id) ?? []));
    const launchLabel = escapeHtml(primaryLaunchButtonLabel(hasSuspended));
    const launchDisabled = snapshotBusy ? " disabled" : blockedWhenNoEngine();
    return `<div class="detail-header"><div class="detail-header__actions">
      <button class="btn btn-secondary detail-header__configure" data-action="settings" data-id="${id}">Mac Settings…</button>
      <button class="btn btn-primary" data-action="launch" data-id="${id}"${launchDisabled}>${launchLabel}</button>
    </div></div>${mediaHealthHtml}${snapshotsHtml}`;
  }
  const frontApp = formatFrontAppDisplay(consoleFrontAppByVm.get(vm.id));
  const quiet = sdl3HostAudioQuietByVm.get(vm.id) ?? false;
  const fullscreen = sdl3FullscreenByVm.get(vm.id) ?? false;
  const seamless = sdl3SeamlessByVm.get(vm.id) ?? false;
  const mediaCapture = mediaCaptureByVm.get(vm.id);
  const micLive = Boolean(mediaCapture?.mic_enabled || mediaCapture?.mic_active);
  const micBadgeLabel = mediaCapture?.mic_active
    ? `Microphone live${mediaCapture.mic_device ? `: ${mediaCapture.mic_device}` : ""}`
    : `Microphone ready${mediaCapture?.mic_device ? `: ${mediaCapture.mic_device}` : ""}`;
  const camLive = Boolean(mediaCapture?.camera_enabled || mediaCapture?.camera_active);
  const camDeviceLabel = mediaCapture?.camera_device === "__test_pattern__"
    ? "Test Pattern"
    : (mediaCapture?.camera_device || "");
  const camBadgeLabel = mediaCapture?.camera_active
    ? `Camera live${camDeviceLabel ? `: ${camDeviceLabel}` : ""}`
    : `Camera ready${camDeviceLabel ? `: ${camDeviceLabel}` : ""}`;
  const resLocked = sdl3ResolutionLocked.has(vm.id);
  const cpuLabel = formatSdl3CpuLabel(sdl3CpuPctByVm.get(vm.id));
  const hotkeyPref = prefsLoadedFor() === vm.id ? getPref("hotkey") : "";
  const unclassicDiskAttached = unclassicDiskAttachedVmIds.has(vm.id);
  const opticalReady = opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached;
  const hasDisc = Boolean(vm.runtime_optical_media);
  const canWorkDisk = Boolean(writableVolumesFor(vm.id)?.supported ?? false);
  const vdeNotice = vdeLaunchNoticeFor(vm.id).visible;
  const queue = launchQueueByVm.get(vm.id);
  const queueView = queue?.waiting ? transportStatusView("connecting", queue) : null;
  const snapshotButtons = runningSnapshotActions(snapshotBusy)
    .map((item) => `<button class="btn btn-secondary" data-action="${item.action}" data-id="${id}" title="${escapeAttr(item.title)}"${item.disabled ? " disabled" : ""}>${escapeHtml(item.label)}</button>`)
    .join("");
  return `
    <div class="detail-header"><div class="detail-header__actions">
      <button class="btn btn-secondary detail-header__configure" data-action="settings" data-id="${id}">Mac Settings…</button>
      <button class="btn btn-secondary" data-action="console-power" data-id="${id}">Power…</button>
      <button class="btn btn-primary" data-action="show-vm" data-id="${id}">Bring Display to Front</button>
    </div></div>
    <section class="sdl3-running-panel" aria-label="Running Mac controls">
      <div class="sdl3-running-panel__meta">
        <span>Active app: <strong data-sdl3-front-app>${escapeHtml(frontApp)}</strong></span>
        <span data-sdl3-cpu>${escapeHtml(cpuLabel)}</span>
        ${micLive ? `<span data-sdl3-mic-status><strong>${escapeHtml(micBadgeLabel)}</strong></span>` : ""}
        ${camLive ? `<span data-sdl3-camera-status><strong>${escapeHtml(camBadgeLabel)}</strong></span>` : ""}
        <span class="ss-text-muted">${escapeHtml(lockButtonTitle(false, hotkeyPref))}</span>
      </div>
      ${queueView ? `<div class="setup-callout" role="status" data-sdl3-admission-callout>
        <strong>${escapeHtml(queueView.heading)}</strong>
        <p>${escapeHtml(queueView.copy)}</p>
        ${queueView.cancel ? `<button class="btn btn-secondary" data-action="cancel-queued-start" data-id="${id}">Cancel Start</button>` : ""}
      </div>` : ""}
      ${vdeNotice?.detail ? `<div class="setup-callout error" role="status">
        <strong>Networking could not start</strong>
        <p>${escapeHtml(vdeNotice.detail)}</p>
        <button class="btn btn-secondary" data-action="dismiss-vde-launch-error" data-id="${id}" data-launch-id="${vdeNotice.launchId}">Dismiss</button>
      </div>` : ""}
      ${renderConsoleDeviceStatuses(vm, true)}
      <div class="sdl3-running-panel__controls">
        ${snapshotButtons}
        <button class="btn btn-secondary" data-action="toggle-sdl3-resolution-lock" data-id="${id}" aria-pressed="${resLocked ? "true" : "false"}">${resLocked ? "Unlock Resolution" : "Lock Resolution"}</button>
        <button class="btn btn-secondary" data-action="toggle-sdl3-fullscreen" data-id="${id}">${fullscreen ? "Exit Full Screen" : "Full Screen"}</button>
        <button class="btn btn-secondary" data-action="toggle-sdl3-seamless" data-id="${id}" aria-pressed="${seamless ? "true" : "false"}">${seamless ? "Exit Seamless" : "Seamless Mode"}</button>
        <button class="btn btn-secondary" data-action="toggle-sdl3-audio" data-id="${id}">${quiet ? "Unmute Sound" : "Mute Sound"}</button>
        ${micLive ? `<button class="btn btn-secondary" data-action="disconnect-sdl3-mic" data-id="${id}">Disconnect Microphone</button>` : ""}
        ${camLive ? `<button class="btn btn-secondary" data-action="disconnect-sdl3-camera" data-id="${id}">Disconnect Camera</button>` : ""}
        <button class="btn btn-secondary" data-action="open-display-settings" data-id="${id}">Display &amp; Color…</button>
        ${opticalReady
          ? (hasDisc
            ? `<button class="btn btn-secondary" data-action="eject-runtime-optical" data-id="${id}">Eject Disc</button>`
            : `<button class="btn btn-secondary" data-action="insert-runtime-optical" data-id="${id}">Insert Disc…</button>`)
          : ""}
        ${canWorkDisk ? `<button class="btn btn-secondary" data-action="work-disk-attach" data-id="${id}">Work Disk…</button>` : ""}
        <button class="btn btn-secondary" data-action="capture-sdl3-screenshot" data-id="${id}">Screenshot</button>
        ${opticalReady ? `<button class="btn btn-secondary" data-action="insert-software-folder" data-id="${id}">Insert Folder…</button>` : ""}
      </div>
    </section>
    ${snapshotsHtml}`;
}

/**
 * The Boot Media step's status line.
 *
 * Success and refusal both keep the backend's exact text: on success as a muted detail under a
 * plain lead, on refusal as the mechanism under describeMediaRefusal()'s headline and guidance.
 * The raw string stays in wizardState.mediaDetail untouched, so the acceptance specs that print
 * it on failure still print what the backend said.
 */
function renderBootMediaStatus(): string {
  const creating = wizardState.targetDiskMode === "create";
  if (!wizardState.mediaDetail) return bootMediaPrompt(creating);
  if (wizardState.mediaReady === false) {
    const refusal = describeMediaRefusal(wizardState.mediaDetail,
      wizardState.targetDiskMode === "existing" ? "import" : "installer");
    return `<strong>${escapeHtml(refusal.headline)}</strong>
      <p class="media-refusal__guidance">${escapeHtml(refusal.guidance)}${refusal.linkGuide
        ? ` <a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Which installer works?</a>`
        : ""}</p>
      <pre class="media-refusal__detail">${escapeHtml(refusal.mechanism)}</pre>`;
  }
  if (wizardState.mediaReady === true && creating) {
    return `<strong>✓ Mac OS 9.2.2 installer recognised.</strong>
      <span class="media-status__detail">${escapeHtml(wizardState.mediaDetail)}</span>`;
  }
  return `${wizardState.mediaReady === true ? "✓ " : ""}${escapeHtml(wizardState.mediaDetail)}`;
}

function renderWizardStep(): string {
  const oldWorldPath = wizardState.machineTarget === "oldworld";
  const order = setupStepOrder(oldWorldPath, offersUnclassic(wizardState));
  const nav = (options: Parameters<typeof renderWizardNav>[0]) => renderWizardNav({ ...options,
    progress: { current: order.indexOf(wizardStep) + 1, total: order.length },
  });

  let content = "";

  switch (wizardStep) {
    case 0:
      content = `<div class="wizard-section">
        <h2 id="wizard-step-title" tabindex="-1">Select a Setup Method</h2>
        <p>This assistant will guide you through creating and configuring a classic Mac.</p>
        <h3 class="assistant-question">How would you like to create your Mac?</h3>
        ${wizardState.machineTarget === "newworld" ? `
        <div class="assistant-methods" role="radiogroup" aria-label="New World setup method">
          <button class="assistant-method ${wizardState.targetDiskMode === "create" ? "selected" : ""}" data-action="target-disk-mode" data-mode="create" role="radio" aria-checked="${wizardState.targetDiskMode === "create"}">
            <strong>Install Mac OS onto a new Mac</strong><span>Use your universal Mac OS 9.2.2 install CD image. SheepStation creates a separate system disk.</span>
          </button>
          <button class="assistant-method ${wizardState.targetDiskMode === "existing" ? "selected" : ""}" data-action="target-disk-mode" data-mode="existing" role="radio" aria-checked="${wizardState.targetDiskMode === "existing"}">
            <strong>Use an existing Mac OS system disk</strong><span>Import a disk with Mac OS 9.2.2 already installed. SheepStation makes its own verified copy.</span>
          </button>
        </div>
        <p class="ss-text-muted">Mac OS 9.2.2 · Power Mac G4 · ATI Rage 128 graphics</p>` : '<p>An advanced Old World Mac uses a ROM file and disk or CD image you supply.</p>'}
        ${renderDisclosure({ className: "target-advanced", attrs: "data-wizard-advanced-targets", open: wizardState.machineTarget === "oldworld" || wizardState.advancedTargetsOpen, summary: "Advanced: older Mac OS releases (less tested)", body: `
          <div class="assistant-methods" role="radiogroup" aria-label="Mac OS to set up">
            <button class="target-card assistant-method ${wizardState.machineTarget === "newworld" ? "selected" : ""}" data-action="target-system" data-target="newworld" role="radio" aria-checked="${wizardState.machineTarget === "newworld"}"><strong>Mac OS 9.2.2 (recommended)</strong><span>New World Power Mac G4. The ROM comes from your boot media.</span></button>
            <button class="target-card assistant-method ${wizardState.machineTarget === "oldworld" ? "selected" : ""}" data-action="target-system" data-target="oldworld" role="radio" aria-checked="${wizardState.machineTarget === "oldworld"}"><strong>System 7.5 to Mac OS 9.0.4</strong><span>Old World Power Macintosh. Needs a separate ROM file; less tested.</span></button>
          </div>` })}
        ${wizardState.machineTarget === "newworld" && wizardState.targetReady !== true ? `<div class="setup-callout ${wizardState.targetReady === false ? "error" : ""}" role="status">${wizardState.targetReady === false ? escapeHtml(wizardState.targetDetail) : "Checking that this computer is ready for Mac OS 9.2.2…"}</div>` : ""}
        ${nav({ back: false, primary: `<button class="btn btn-primary" data-action="wizard-next" ${!wizardState.machineTarget || wizardState.targetReady !== true ? "disabled" : ""}>Continue</button>` })}
      </div>`;
      break;

    case 1:
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">Macintosh ROM File</h2>
          <p>A ROM is a copy of the firmware from a Power Macintosh — the one piece SheepStation cannot supply, because it is Apple's software. It is normally a 4 MB file.</p>
          ${renderDropZone({ action: "pick-rom", icon: "📁", chooseLabel: wizardState.romPath ? "Choose Another…" : undefined, inner: `
            <div class="drop-text">
              ${wizardState.romPath
                ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.romPath))}</span>`
                : "Click to browse for your ROM file"
              }
            </div>
            ${wizardState.romStatus === "verified" ? `<div class="rom-badge verified">✓ ${escapeHtml(wizardState.romName)} — compatible</div>` : ""}
            ${wizardState.romStatus === "accepted" ? '<div class="rom-badge accepted">⚠ ROM file accepted (unverified)</div>' : ""}
            ${wizardState.romStatus === "error" ? '<div class="rom-badge error">⚠ File doesn\'t look like a Mac ROM (unexpected size). <button class="btn-link" data-action="force-accept-rom">Proceed anyway</button></div>' : ""}` })}
          ${renderDisclosure({ summary: `Where do I find a ROM file?`, body: `
            <p>A ROM is a copy of the firmware from a real Power Macintosh — the part SheepStation
               cannot supply for you, because it is Apple's software. You can read it from a Mac you
               own, or ask in one of these communities:</p>
            <ul>
              <li><a href="https://www.emaculation.com/doku.php/sheepshaver" target="_blank" rel="noopener noreferrer">E-Maculation setup guide</a></li>
              <li><a href="https://www.emaculation.com/forum/" target="_blank" rel="noopener noreferrer">E-Maculation forum</a></li>
              <li><a href="https://68kmla.org" target="_blank" rel="noopener noreferrer">68k Macintosh Liberation Army</a></li>
            </ul>
          ` })}
          ${!wizardState.romPath
            ? `<p class="wizard-hint" id="wizard-step1-hint">Choose a ROM file to continue.</p>`
            : ""}
          ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${!wizardState.romPath ? 'disabled aria-describedby="wizard-step1-hint"' : ""}>${wizardState.romStatus === "error" ? "Continue (proceed anyway)" : "Continue"}</button>` })}
        </div>
      `;
      break;

    case 2:
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">${wizardState.machineTarget === "newworld" ? (wizardState.targetDiskMode === "existing" ? "Choose an Existing System Disk" : "Choose Your Mac OS Installer") : "Choose a Disk Image"}</h2>
          ${wizardState.machineTarget === "newworld" ? `

            <p class="assistant-choice">${wizardState.targetDiskMode === "existing" ? "Import Existing System Disk" : "Fresh Install"} <button class="btn-link" data-action="wizard-goto" data-step="0">Change…</button></p>
            ${wizardState.targetDiskMode === "create" ? `
              <p>Choose a universal Mac OS 9.2.2 installer ISO. SheepStation reads its ROM automatically, keeps the ISO read-only and creates a separate system disk for the installation.</p>
              ${renderDropZone({ action: "pick-disk", icon: "💿", chooseLabel: wizardState.diskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">${wizardState.diskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.diskPath))}</span>`
                  : "Choose a Mac OS 9.2.2 installer ISO"}</div>` })}
            ` : `
              <p>Choose a hard-disk image with Mac OS 9.2.2 already installed. SheepStation copies it into this Mac; the original file is never used or changed.</p>
              ${renderDropZone({ action: "pick-target-disk", icon: "💾", chooseLabel: wizardState.targetDiskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">${wizardState.targetDiskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.targetDiskPath))}</span>`
                  : "Choose a Mac OS 9.2.2 hard-disk image"}</div>` })}
            `}
            <div class="setup-callout ${wizardState.mediaReady === true ? "success" : wizardState.mediaReady === false ? "error" : ""}" ${wizardState.mediaReady === false ? 'role="alert"' : 'role="status" aria-live="polite"'} ${wizardState.mediaReady === null && wizardState.diskPath ? 'aria-busy="true"' : ""}>
              ${renderBootMediaStatus()}
            </div>
            ${wizardState.mediaReady === true && wizardState.targetDiskMode === "create" ? `
            <div class="form-group install-target-picker">
              <span class="form-label">Installation target</span>
              <p class="ss-text-muted"><strong>New ${wizardState.systemDiskGiB} GiB standalone disk.</strong> SheepStation checks host free space before creating it. ${wizardState.preformatReady ? "It is prepared from your installer, so it is ready to install onto." : "Before installing, initialize it with Drive Setup (on the Mac OS 9.2.2 CD, in Utilities)."}</p>
              <label class="form-label" for="system-disk-size">Disk size</label>
              <select class="input-inline" id="system-disk-size" aria-describedby="system-disk-size-note${wizardState.systemDiskSizeError ? " system-disk-size-error" : ""}">
                ${systemDiskSizeOptions(nativeSystemDiskChoices, wizardState.systemDiskGiB)}
              </select>
              <p class="ss-text-muted" id="system-disk-size-note">${escapeHtml(systemDiskSizeNote(nativeSystemDiskChoices))}</p>
              ${wizardState.systemDiskSizeError ? `<p class="setup-callout error" id="system-disk-size-error" role="alert">${escapeHtml(wizardState.systemDiskSizeError)}</p>` : ""}
            </div>
            ` : ""}
            ${wizardState.mediaReady === true && wizardState.importPlan ? `
            <div class="form-group install-target-picker">
              <span class="form-label">Managed import plan</span>
              <p class="ss-text-muted"><strong>${escapeHtml(wizardState.importPlan.volume)}</strong> · ${formatGiB(wizardState.importPlan.logicalBytes)} logical · ${formatGiB(wizardState.importPlan.allocatedBytes)} allocated · ${formatGiB(wizardState.importPlan.availableBytes)} host space available.</p>
              <p class="ss-text-muted">Worst case: ${formatGiB(wizardState.importPlan.worstCaseAdditionalBytes)} copy plus ${formatGiB(wizardState.importPlan.safetyHeadroomBytes)} safety headroom.${wizardState.importPlan.requiresLargeConfirmation ? " This large disk receives an extra confirmation." : ""}</p>
            </div>
            ` : ""}
            ${renderDisclosure({ open: wizardState.romOverride, summary: wizardState.romOverride ? "Advanced: using your own ROM" : "Advanced: use a different ROM (optional)", body: `
              <p>Mac OS 9.2.1 media is available as a less-tested option. Existing system disks must be writable ATA images with an Apple partition map.</p>
              <p>${wizardState.romOverride
                ? `Using ${escapeHtml(fileName(wizardState.romPath))}. <button class="btn-link" data-action="clear-rom-override">Use the boot media's ROM</button>`
                : "Use this only to override the ROM supplied by your boot media. The file must pass SheepStation's identity checks; other OS/ROM pairings are less tested, so your mileage may vary."}</p>
              <button class="btn btn-secondary btn-sm" data-action="pick-rom-override">Choose my own ROM file…</button>
            ` })}
            ${/*
               First-run guidance for the one thing SheepStation cannot supply. Placed AFTER the ROM
               fold on purpose: smoke.spec.ts opens the ROM override with the first
               `.wizard-section details > summary`, so a disclosure above it would capture that click.
               Content mirrors docs/INSTALLER-MEDIA.md (which links no download); keep the two in step.
            */""}
            ${wizardState.targetDiskMode === "create" ? renderDisclosure({ className: "installer-help", attrs: "data-installer-help", open: wizardState.mediaReady === false, summary: `Don't have a Mac OS 9.2.2 installer?`, body: `
              <p>SheepStation needs the <strong>universal Mac OS 9.2.2 install CD</strong> as a disc image. Apple no
                 longer offers it, and SheepStation cannot include it. No separate ROM file is needed.</p>
              <ul>
                <li><strong>Own the CD?</strong> In Disk Utility, choose File → New Image → Image from the CD,
                   with Format set to "DVD/CD master", then choose the resulting <code>.cdr</code> file here.</li>
                <li><strong>Downloading a copy?</strong> Software-preservation archives often carry it as
                   "Mac OS 9.2.2 Universal" (extract any <code>.zip</code> or <code>.7z</code> download first).
                   The universal 9.2.2 CD is the gold standard; other admitted 9.2.2 discs (such as MacOS9Lives
                   Unsupported G4s) can also boot, while unrecognized or machine-specific builds with unsupported
                   ROMs are refused.</li>
                <li>You are responsible for having the right to use the software you supply.</li>
              </ul>
              <p><a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Installer guide: which image works and how to check it</a></p>
            ` }) : ""}
          ` : `
          <div class="disk-mode-toggle" role="radiogroup" aria-label="Disk source">
            <button class="btn ${wizardState.diskMode === "create" ? "btn-primary" : "btn-secondary"}"
                    data-action="disk-mode" data-mode="create" role="radio" aria-checked="${wizardState.diskMode === "create"}">Create New Disk</button>
            <button class="btn ${wizardState.diskMode === "existing" ? "btn-primary" : "btn-secondary"}"
                    data-action="disk-mode" data-mode="existing" role="radio" aria-checked="${wizardState.diskMode === "existing"}">Use Existing</button>
          </div>
          ${wizardState.diskMode === "create" ? `
            <div class="form-group">
              <span class="form-label" id="wizard-disk-size-label">Disk Size</span>
              <div class="size-picker" role="group" aria-labelledby="wizard-disk-size-label">
                ${[0.5, 1, 2, 4]
                  .map(
                    (s) => `
                  <button class="size-btn ${wizardState.diskSizeGb === s ? "active" : ""}"
                          data-action="disk-size" data-size="${s}">${s < 1 ? "500 MB" : s + " GB"}</button>
                `
                  )
                  .join("")}
              </div>
            </div>
          ` : `
            ${renderDropZone({ action: "pick-disk", icon: "💾", chooseLabel: wizardState.diskPath ? "Choose Another…" : undefined, inner: `<div class="drop-text">
                ${wizardState.diskPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.diskPath))}</span>`
                  : "Click to browse for a disk image"
                }
              </div>` })}
            <p class="ss-text-muted file-safety">
              SheepStation attaches your disk image where it is. It never copies, moves, resizes or
              renames the file. Mac OS does write to it once this Mac starts, exactly as SheepShaver
              does — so use a copy if the contents are irreplaceable.
            </p>
            ${!wizardState.diskPath
              ? `<p class="wizard-hint" id="wizard-needs-disk">Choose a disk image to continue.</p>`
              : ""}
          `}
          <div class="form-group">
            <span class="form-label">Mac OS Install CD ${wizardState.diskMode === "create"
              ? '<span class="required">(needed to install Mac OS)</span>'
              : '<span class="optional">(optional)</span>'}</span>
            ${renderDropZone({ action: "pick-cd", small: true, inner: `<div class="drop-text">
                ${wizardState.cdPath
                  ? `<span class="file-chosen">${escapeHtml(fileName(wizardState.cdPath))}</span>`
                  : "Click to attach a CD image (.iso, .toast, .cdr, .dmg)"
                }
              </div>` })}
            ${wizardState.diskMode === "create" && !wizardState.cdPath
              ? `<p class="wizard-hint" id="wizard-needs-install-media">A new disk is empty. Without an
                 install CD this Mac has no operating system and will not start up. Attach one, or go
                 back and choose <strong>Use Existing</strong> if you already have a Mac OS disk.</p>`
              : ""}
          </div>
          `}
          ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${
              wizardState.machineTarget === "newworld"
                ? (wizardState.mediaReady !== true || (wizardState.targetDiskMode === "create" && wizardState.systemDiskSizeError) ? "disabled" : "")
                : wizardState.diskMode === "create" && !wizardState.cdPath
                  ? 'disabled aria-describedby="wizard-needs-install-media"'
                  // Same class of gap on the other path: Use Existing with nothing chosen would
                  // have produced a Mac with no disk at all.
                  : wizardState.diskMode === "existing" && !wizardState.diskPath
                    ? 'disabled aria-describedby="wizard-needs-disk"'
                    : ""
            }>Continue</button>` })}
        </div>
      `;
      break;

    case 4:
      content = `<div class="wizard-section">
        <h2 id="wizard-step-title" tabindex="-1">Select a Mac Name</h2>
        <p>Give your Mac a name. This is how it appears in the Mac List.</p>
        <div class="assistant-name">${workspaceIcon("display", 40)}<div class="form-group"><label for="vm-name">Mac Name</label><input class="input" id="vm-name" value="${escapeAttr(wizardState.vmName)}" maxlength="120" /></div></div>
        <div class="form-group">${wizardState.machineTarget === "newworld"
          ? '<span class="form-label">Mac Memory</span><p>256 MB (default)</p>'
          : `<label for="ram-select">Mac Memory</label><select class="input" id="ram-select">${[64, 128, 256, 512].map(m => `<option value="${m}" ${wizardState.ramMb === m ? "selected" : ""}>${m} MB</option>`).join("")}</select><p class="ss-text-muted">Memory is reserved for this Mac when it starts.</p>`}</div>
            <div class="form-group">
              ${wizardState.machineTarget === "newworld"
                ? '<span class="form-label">Target Mac OS Version</span>'
                : '<label for="vm-os-target">Target Mac OS Version</label>'}
              ${wizardState.machineTarget === "newworld"
                ? `<p id="wizard-target-version">${nativeSystemTarget(wizardState.osTarget).name}</p>
                   ${renderDisclosure({ attrs: "data-native-target-choice", summary: `Advanced: using Mac OS 9.2.1 media? (less tested)`, body: `
                     <label for="vm-os-target">Version on your selected boot media</label>
                     <select class="input" id="vm-os-target">
                       <option value="macos922" ${wizardState.osTarget !== "macos921" ? "selected" : ""}>Mac OS 9.2.2</option>
                       <option value="macos921" ${wizardState.osTarget === "macos921" ? "selected" : ""}>Mac OS 9.2.1 (less tested)</option>
                     </select>
                     <p>The ROM does not establish the installed OS version. SheepStation checks the actual guest version before accepting this disk.</p>
                   ` })}`
                : `<select class="input" id="vm-os-target">
                     <option value="" ${!wizardState.osTarget ? "selected" : ""}>Auto-detect on boot</option>
                     <option value="system7" ${wizardState.osTarget === "system7" ? "selected" : ""}>System 7 (64 MB RAM, 640×480)</option>
                     <option value="macos8" ${wizardState.osTarget === "macos8" ? "selected" : ""}>Mac OS 8 (128 MB RAM, 800×600)</option>
                     <option value="macos86" ${wizardState.osTarget === "macos86" ? "selected" : ""}>Mac OS 8.6 (256 MB RAM, 1024×768)</option>
                     <option value="macos9" ${wizardState.osTarget === "macos9" ? "selected" : ""}>Mac OS 9.0–9.0.4 (256 MB RAM, 1024×768)</option>
                   </select>`}
              ${/* #2531: plain consequence only. The mechanism (managed copy, target validation before the
                 installed role is committed, Rage128Ps fixed modes) is documented in the README and
                 shown in Configure; the Review step is a newcomer's last screen before starting. */""}
              <p class="ss-text-muted">${wizardState.machineTarget === "newworld" ? `${wizardState.targetDiskMode === "existing" ? `SheepStation copies your disk into this Mac, then checks that ${nativeSystemTarget(wizardState.osTarget).name} starts up from the copy before accepting it.` : `SheepStation checks that ${nativeSystemTarget(wizardState.osTarget).name} starts from the new disk before marking it installed.`} You can change graphics later in Mac Settings → Display.` : "Sets recommended RAM and display defaults. You can change these later."}</p>
            </div>
              ${wizardState.machineTarget === "newworld" ? (() => {
                // #2681: always visible for a New World Mac. Unavailable states say why rather
                // than hide, so a user who picked a custom ROM learns what they gave up.
                const unavailable = nativeNvramUnavailableReason(wizardState);
                return `
              <div class="form-group" data-native-nvram-row>
                <span class="form-label">PRAM</span>
                <span class="review-value">
                  <label><input type="checkbox" id="native-nvram" aria-describedby="native-nvram-note" ${unavailable ? "disabled" : wizardState.nativeNvram ? "checked" : ""}> ${escapeHtml(NATIVE_NVRAM_LABEL)}</label>
                </span>
                <span class="review-note ss-text-muted" id="native-nvram-note">${escapeHtml(unavailable ? `Unavailable for this Mac. ${unavailable}` : NATIVE_NVRAM_NOTE)}</span>
              </div>`;
              })() : ""}
        ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next" ${wizardState.vmName.trim() ? "" : "disabled"}>Continue</button>` })}
      </div>`;
      break;

    case 5:
      content = `<div class="wizard-section">
        ${unclassicStep(wizardState)}
        ${nav({ back: true, primary: `<button class="btn btn-primary" data-action="wizard-next">Continue</button>` })}
      </div>`;
      break;

    case 3:
      content = `
        <div class="wizard-section">
          <h2 id="wizard-step-title" tabindex="-1">Review Your Mac</h2>
          ${/* #2531: the two create buttons differed only by a word; say what each does. Placed under
               the heading, not beside the buttons: at the 640 x 560 minimum the review card
               scrolls, and a hint after it was below the fold. */""}
          <p class="wizard-hint wizard-hint--lead" id="wizard-create-hint"><strong>Create &amp; Start</strong> ${wizardState.machineTarget === "newworld" && wizardState.targetDiskMode !== "existing" ? "starts the Mac OS installer right away" : "starts this Mac right away"}. <strong>Create</strong> only adds it to your library, to start later.</p>
          <div class="review-card">
            <div class="review-item"><span class="review-label">Mac Name</span><strong class="review-value">${escapeHtml(wizardState.vmName)}</strong></div>
            <div class="review-grid">
              <div class="review-item">
                <span class="review-label">Target</span>
                <span class="review-value">${wizardState.machineTarget === "newworld" ? wizardTargetSummary(nativeSystemTarget(wizardState.osTarget).name, NEW_MAC_DEFAULT_GRAPHICS_ADAPTER) : oldWorldTargetLabel(wizardState.osTarget)}</span>
              </div>
              <div class="review-item">
                <span class="review-label">ROM</span>
                <span class="review-value">${wizardState.machineTarget === "newworld" && !wizardState.romOverride ? "Read from your selected boot media" : escapeHtml(fileName(wizardState.romPath) || "—")}</span>
              </div>
              <div class="review-item">
                <span class="review-label">Disk</span>
                <span class="review-value">${
                  wizardState.machineTarget === "newworld"
                    ? wizardState.targetDiskMode === "existing"
                      ? `Import source: ${escapeHtml(fileName(wizardState.targetDiskPath) || "—")}`
                      : `Read-only installer: ${escapeHtml(fileName(wizardState.diskPath) || "—")}`
                    : wizardState.diskMode === "create"
                    ? `New ${wizardState.diskSizeGb < 1 ? "500 MB" : wizardState.diskSizeGb + " GB"} disk (empty)`
                    : `${escapeHtml(fileName(wizardState.diskPath) || "—")} · attached in place, not copied`
                }</span>
              </div>
              ${wizardState.machineTarget !== "newworld" ? `
              <div class="review-item">
                <span class="review-label">Install CD</span>
                <span class="review-value">${wizardState.cdPath
                  ? escapeHtml(fileName(wizardState.cdPath))
                  : wizardState.diskMode === "create"
                    ? "None — this Mac has no operating system"
                    : "None"}</span>
              </div>
              ` : ""}
              ${wizardState.machineTarget === "newworld" ? `
              <div class="review-item">
                <span class="review-label">Install Target</span>
                <span class="review-value">${
                  wizardState.targetDiskMode === "existing"
                    ? `Managed copy of ${escapeHtml(wizardState.importPlan?.volume || fileName(wizardState.targetDiskPath) || "existing disk")}`
                    : `New ${wizardState.systemDiskGiB} GiB standalone disk ${freshDiskReviewStatus(wizardState.preformatReady)}`
                }</span>
                ${wizardState.targetDiskMode === "existing" || wizardState.preformatReady ? "" : `<span class="review-note ss-text-muted">${escapeHtml(INITIALIZE_REVIEW_LINE)}</span>`}
              </div>
              ` : ""}
              <div class="review-item">
                <span class="review-label" id="review-memory-label">Memory</span>
                <span class="review-value">
                  ${wizardState.ramMb} MB
                </span>
              </div>
              <div class="review-item">
                <span class="review-label">Display</span>
                <span class="review-value">${
                  // Render the startup size or adapter note per graphicsAdapterDisplayPolicy for
                  // NEW_MAC_DEFAULT_GRAPHICS_ADAPTER (SheepStation Display uses the startup size; Rage 128 does not, #2531).
                  wizardDisplaySummary(
                    wizardState.machineTarget,
                    escapeHtml(displayResolution(wizardState.screen)),
                    NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
                  )}</span>
              </div>
              <div class="review-item">
                <span class="review-label">Network</span>
                <span class="review-value">Internet (NAT)</span>
              </div>
              ${/*
                 #2503/#3451: a new Mac stores no Virtual Memory choice, which is Follow Mac OS: the
                 launch sends no Virtual Memory variable and the emulator's default applies (Mac OS's
                 own Memory control panel decides on the supported 9.2.2 setup). The per-Mac setting
                 lives in Settings → Mac Memory, so say where it is rather than offer it here.
              */""}
              ${wizardState.machineTarget === "newworld" ? `
              <div class="review-item">
                <span class="review-label">Virtual Memory</span>
                <span class="review-value">Follow Mac OS (default) · change later in Settings → Mac Memory</span>
              </div>
              ` : ""}
              ${offersUnclassic(wizardState) ? `<div class="review-item"><span class="review-label">UnClassic</span><span class="review-value">${wantsUnclassic(wizardState) ? "Install Linux apps" : "Skip installation"}</span></div>` : ""}
              ${wizardState.machineTarget === "newworld" ? `<div class="review-item" data-native-nvram-row><span class="review-label">PRAM</span><span class="review-value">${nativeNvramUnavailableReason(wizardState) ? "Unavailable for this Mac" : wizardState.nativeNvram ? "Remember settings" : "Off"}</span></div>` : ""}
            </div>
          </div>
          ${wizardBusy ? `<div class="setup-callout" id="wizard-create-status" role="status" aria-live="polite" aria-busy="true" tabindex="-1">${wizardState.targetDiskMode === "existing" ? "Copying, hashing, and validating the managed system disk…" : wantsUnclassic(wizardState) ? "Creating this Mac and verifying Linux apps…" : "Creating this Mac…"}</div>` : ""}
          ${wizardError ? `<div class="setup-callout error" id="wizard-error" role="alert" tabindex="-1"><strong>Could not finish creating this Mac.</strong><pre>${escapeHtml(wizardError)}</pre></div>` : ""}
          ${nav({ back: true, busy: wizardBusy, primary: `
            <button class="btn btn-secondary" data-action="wizard-create-only" aria-describedby="wizard-create-hint" title="Add this Mac to the library without starting it" ${wizardBusy ? "disabled" : ""}>${wizardBusy ? "Creating…" : "Create"}</button>
            <button class="btn btn-primary btn-lg" data-action="wizard-create" aria-describedby="wizard-create-hint" title="Add this Mac and start it now" ${wizardBusy ? "disabled" : ""}>${wizardBusy ? "Creating…" : "Create & Start"}</button>
          ` })}
        </div>
      `;
      break;
  }

  return `
    <div class="wizard">
      <div class="wizard-content">${content}</div>
    </div>
  `;
}

let settingsSection = "general";
// Safe configuration changes save immediately; structural operations remain transactional.
// DEBUG_ENV_KEYS is defined in ./shared/debug-env so filterDebugEnvVars() is unit-tested.
// Guest Virtual Memory's launch variable (once a pair, GUEST_VM_ENV_KEYS) is derived by the
// backend from the Mac's manifest (#2503, #3451). It stays out of DEBUG_ENV_KEYS so this store can
// never again be a launch input for it; the store only holds legacy pairs awaiting migration.
const debugEnvVarsByVm = new Map<string, Record<string, string>>();
let isSettingsWindow = false;
let pendingConfigurationSaveCount = 0;
let pendingConfigurationSaveWaiters: Array<() => void> = [];
// Launch times as reported by the Rust supervisor, refreshed alongside the running set.
//
// Not written by this window. Every window is a separate WebView with its own module state, so a
// map maintained locally recorded a Start performed in the Console into the *Console's* memory
// while the Library -- the only place elapsed time is displayed -- had no entry, and lost it
// entirely whenever the Library was reopened for an already-running Mac. The supervisor is the
// only participant that sees all three.
let vmLaunchTimestamps: Map<string, number> = new Map();
let unclassicDiskAttachedVmIds: Set<string> = new Set();
const sdl3WritableVolumesPending = new Set<string>();
// Per-run supervisor evidence, never persisted: a receipt from a stopped boot cannot describe a
// restarted guest. The backend independently resets this state on every spawn.
const guestVmRuntimeStatusByVm = new GuestVmStatusCache();
const vmBackups = new Map<string, DiskBackup[]>();


async function refreshVmBackups(vmId: string) {
  try {
    vmBackups.set(vmId, await invoke<DiskBackup[]>("list_vm_backups", { id: vmId }));
  } catch {
    vmBackups.set(vmId, []);
  }
}

function finishConfigurationSave() {
  pendingConfigurationSaveCount--;
  if (pendingConfigurationSaveCount !== 0) return;
  const waiters = pendingConfigurationSaveWaiters;
  pendingConfigurationSaveWaiters = [];
  waiters.forEach((resolve) => resolve());
}

function waitForConfigurationSaves(): Promise<void> {
  if (pendingConfigurationSaveCount === 0) return Promise.resolve();
  return new Promise((resolve) => pendingConfigurationSaveWaiters.push(resolve));
}


/** One settings window per Mac, independent of whether its display is open.
 * Keeping settings out of the Console prevents configuration from resizing or replacing the guest.
 */
async function openMacSettings(
  vmId: string,
  section = "general",
  options?: { activateHost?: boolean },
): Promise<void> {
  const label = `configuration-${vmId.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
  const existing = await WebviewWindow.getByLabel(label);
  if (existing) {
    await emit("show-configuration-section", { id: vmId, section });
    await existing.unminimize().catch(() => {});
    await existing.show();
    if (options?.activateHost) {
      await invoke("activate_host_app_macos").catch(() => {});
    }
    await existing.setFocus();
    return;
  }
  const vm = vms.find((candidate) => candidate.id === vmId);
  const win = new WebviewWindow(label, {
    url: `index.html?settings=${encodeURIComponent(vmId)}&section=${encodeURIComponent(section)}`,
    title: `Settings for “${vm?.name || "this Mac"}”`,
    // Allow for the native title bar (32 points on the measured macOS host)
    // so all ordinary 40-point rows fit without relying on a bare viewport. Smaller
    // windows retain independent scrollers instead of shrinking the controls.
    width: 780, height: 808, minWidth: 700, minHeight: 460,
    resizable: true, center: true,
  });
  void win.once("tauri://created", () => {
    void win.show().catch(() => {});
    if (options?.activateHost) {
      void invoke("activate_host_app_macos").catch(() => {});
    }
    void win.setFocus().catch(() => {});
  });
  void win.setFocus().catch(() => {});
  void win.once("tauri://error", (event) => showToast(`Could not open settings: ${String(event.payload)}`, "error"));
}

async function openSetupAssistant(): Promise<void> {
  const existing = await WebviewWindow.getByLabel("setup-assistant");
  if (existing) { await existing.show(); await existing.setFocus(); return; }
  const win = new WebviewWindow("setup-assistant", {
    url: "index.html?assistant=1", title: "New Mac Setup Assistant",
    width: 600, height: 660, minWidth: 560, minHeight: 540,
    resizable: true, center: true,
  });
  void win.once("tauri://error", (event) => showToast(`Could not open setup: ${String(event.payload)}`, "error"));
}

async function openMacList(vmId?: string): Promise<void> {
  let library = await WebviewWindow.getByLabel("main");
  if (!library) {
    library = new WebviewWindow("main", { url: `index.html${vmId ? `?selected=${encodeURIComponent(vmId)}` : ""}`, title: "SheepStation", width: 560, height: 440, minWidth: 520, minHeight: 320 });
  } else {
    await library.show(); await library.setFocus();
  }
}

async function finishSetupAssistant(vmId?: string): Promise<void> {
  if (!isAssistantWindow) { currentView = "library"; render(); return; }
  await openMacList(vmId);
  await emit("vm-updated", { id: vmId, created: Boolean(vmId), setupError: errorBanner });
  assistantCloseAuthorized = true;
  await getCurrentWindow().destroy();
}

type ConsoleWindowState = StoredConsoleWindowState;

const CONSOLE_MIN_WIDTH = 680;
const CONSOLE_MIN_HEIGHT = 520;

function consoleWindowStateKey(vmId: string): string {
  return `siliconsheep.console-window.${vmId}`;
}

function loadConsoleWindowState(vmId: string): ConsoleWindowState | null {
  return parseStoredConsoleWindowState(localStorage.getItem(consoleWindowStateKey(vmId)));
}

// VMs whose window state this WebView must never write again. Delete removes
// the key from the library window and only then closes the window, so any
// later snapshot cannot resurrect the key under an id that no longer exists.
const forgottenConsoleWindowStates = new Set<string>();

function forgetConsoleWindowState(vmId: string) {
  forgottenConsoleWindowStates.add(vmId);
  try {
    localStorage.removeItem(consoleWindowStateKey(vmId));
  } catch {
    // Window placement is convenience state; storage denial must not block Mac lifecycle.
  }
}

function saveConsoleWindowState(vmId: string, state: ConsoleWindowState) {
  if (forgottenConsoleWindowStates.has(vmId)) return;
  try {
    localStorage.setItem(consoleWindowStateKey(vmId), JSON.stringify(state));
  } catch {
    // Window placement is convenience state; storage denial must not block Mac lifecycle.
  }
}

function showConsoleResizeConfirmation(plan: DisplayResizeState, signal: AbortSignal): Promise<boolean | DisplayResizeChoice | "browse"> {
  // Focus preparation can finish after Restart disposed this owner. Do not let
  // an aborted modal replace a newer run's dialog with the same DOM id.
  if (signal.aborted) return Promise.resolve(false);
  const choices = plan.choices?.length ? plan.choices : [{ width: plan.targetWidth, height: plan.targetHeight, bits: plan.targetBits ?? 0 }];
  let selected = choices.find((c) => c.width === plan.targetWidth && c.height === plan.targetHeight) ?? choices[0];
  const submit = (shell: ModalShell<boolean | DisplayResizeChoice | "browse">) => {
    if (!shell.isBlocked()) shell.resolveWith(selected);
  };
  return openModal<boolean | DisplayResizeChoice | "browse">({
    id: "console-resize-confirm", title: "Change Mac resolution?", cancelValue: false,
    panelClass: "console-resize-confirm", busy: () => null,
    describedBy: "console-resize-description",
    body: `<p id="console-resize-description">Choose a desktop size. Mac OS will pause and redraw while applying a change; this can take several seconds.</p>
      <div class="resolution-preview">${resolutionPreview(plan, selected)}</div>
      ${plan.allChoices ? `<label for="resolution-choice">Available screen sizes</label>
        <select class="input" id="resolution-choice">${choices.map((c, i) => `<option value="${i}" ${c === selected ? "selected" : ""}>${c.width} × ${c.height} — ${colourLabel(c.bits)}${c.width === plan.targetWidth && c.height === plan.targetHeight ? " (nearest fit)" : ""}</option>`).join("")}</select>`
        : `<p>Nearest compatible size: <strong>${plan.targetWidth} × ${plan.targetHeight}</strong>.</p>
          <button class="btn btn-secondary" data-modal="browse">Choose another size…</button>`}
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Keep Current Resolution</button>
        <button class="btn btn-primary" data-modal="resize">${selected.width === plan.currentWidth && selected.height === plan.currentHeight ? "Keep Current Resolution" : "Change Resolution"}</button>
      </div>`,
    onSubmit: submit,
    wire: (shell) => {
      const abort = () => shell.resolveWith(false);
      if (signal.aborted) abort();
      else signal.addEventListener("abort", abort, { once: true });
      shell.query<HTMLElement>('[data-modal="resize"]')?.addEventListener("click", () => submit(shell));
      shell.query<HTMLElement>('[data-modal="browse"]')?.addEventListener("click", () => shell.resolveWith("browse"));
      shell.query<HTMLSelectElement>("#resolution-choice")?.addEventListener("change", (event) => {
        const choice = choices[Number((event.target as HTMLSelectElement).value)];
        if (!choice) return;
        selected = choice;
        const button = shell.query<HTMLElement>('[data-modal="resize"]');
        if (button) button.textContent = selected.width === plan.currentWidth && selected.height === plan.currentHeight
          ? "Keep Current Resolution" : "Change Resolution";
        const preview = shell.query<HTMLElement>(".resolution-preview");
        if (preview) preview.innerHTML = resolutionPreview(plan, selected);
      });
      return shell.query<HTMLElement>("#resolution-choice") ?? shell.query<HTMLElement>('[data-modal="resize"]');
    },
  });
}

function applyResizeStatusDom(parent: HTMLElement, state: DisplayResizeState | null, active: boolean) {
  let status = parent.querySelector<HTMLElement>(".console-resize-status");
  if (!state) { status?.remove(); return; }
  if (!status) {
    status = document.createElement("div");
    status.className = "console-resize-status";
    status.setAttribute("role", "status"); status.setAttribute("aria-live", "polite");
    parent.append(status);
  }
  if (status.dataset.phase === state.phase) return;
  status.dataset.phase = state.phase;
  status.classList.toggle("console-resize-status--planning", !active);
  const heading = state.phase === "planning" ? "Checking available screen resolutions…"
    : state.phase === "queued" ? "Waiting to change resolution…"
    : state.phase === "unknown" ? "Checking screen-change status…"
    : `Changing resolution to ${state.targetWidth} × ${state.targetHeight}…`;
  status.innerHTML = `<strong>${escapeHtml(heading)}</strong>${active
    ? `<p>${state.phase === "unknown" ? "The connection could not confirm whether Mac OS finished."
      : "Mac OS may pause and redraw its desktop. Please wait."}</p>` : ""}`;
}

function updateSdl3ResizePresentation(vmId: string, state: DisplayResizeState | null) {
  if (currentView !== "library" || selectedVmId !== vmId) return;
  const panel = document.querySelector<HTMLElement>(".sdl3-running-panel");
  if (!panel) return;
  const active = state !== null && resizeInProgress(state.phase);
  applyResizeStatusDom(panel, state, active);
}

async function computeConsoleRestorePlan(state: ConsoleWindowState | null) {
  if (!state) return null;
  try {
    const [monitors, primary] = await Promise.all([availableMonitors(), primaryMonitor()]);
    const toFrame = (monitor: (typeof monitors)[number]) => ({
      workArea: logicalConsoleFrame({
        x: monitor.workArea.position.x,
        y: monitor.workArea.position.y,
        width: monitor.workArea.size.width,
        height: monitor.workArea.size.height,
      }, monitor.scaleFactor),
    });
    return planConsoleWindowRestore(
      state,
      monitors.map(toFrame),
      primary ? toFrame(primary) : null,
      { width: CONSOLE_MIN_WIDTH, height: CONSOLE_MIN_HEIGHT },
    );
  } catch {
    return null;
  }
}

async function restoreSdl3WindowFrame(vmId: string): Promise<void> {
  if (sdl3RestoredFrameVms.has(vmId)) return;
  const savedState = loadConsoleWindowState(vmId);
  if (!savedState) {
    await captureSdl3WindowFrame(vmId);
    if (loadConsoleWindowState(vmId)) {
      sdl3RestoredFrameVms.add(vmId);
    }
    return;
  }
  const plan = await computeConsoleRestorePlan(savedState);
  if (!plan) return;
  const payload = sdl3WindowFramePayload(plan);
  try {
    await invoke("set_vm_window_frame", { id: vmId, ...payload });
    const persistedFullscreen = Boolean(savedState.fullscreen);
    if (persistedFullscreen) {
      await invoke("set_vm_fullscreen", { id: vmId, want: true });
      sdl3FullscreenByVm.set(vmId, true);
    }
    saveConsoleWindowState(
      vmId,
      buildRestoredConsoleWindowState(savedState, plan, persistedFullscreen),
    );
    sdl3RestoredFrameVms.add(vmId);
  } catch {
    // RPC socket may still be warming up right after launch; retry on poll or focus.
  }
}

async function captureSdl3WindowFrame(vmId: string): Promise<void> {
  if (forgottenConsoleWindowStates.has(vmId)) return;
  try {
    const frame = await invoke<WindowFrame>("get_vm_window_frame", { id: vmId });
    sdl3FullscreenByVm.set(vmId, frame.fullscreen);
    const prev = loadConsoleWindowState(vmId);
    const next: ConsoleWindowState = frame.fullscreen
      ? {
          version: 2,
          width: prev?.width ?? Math.max(frame.width, CONSOLE_MIN_WIDTH),
          height: prev?.height ?? Math.max(frame.height, CONSOLE_MIN_HEIGHT),
          x: prev?.x ?? (frame.position_valid ? frame.x : 0),
          y: prev?.y ?? (frame.position_valid ? frame.y : 0),
          fullscreen: true,
        }
      : {
          version: 2,
          width: frame.width,
          height: frame.height,
          x: frame.position_valid ? frame.x : (prev?.x ?? 0),
          y: frame.position_valid ? frame.y : (prev?.y ?? 0),
          fullscreen: false,
        };
    saveConsoleWindowState(vmId, next);
    try {
      const seamless = await invoke<boolean>("get_vm_seamless", { id: vmId });
      if ((sdl3SeamlessByVm.get(vmId) ?? false) !== seamless) {
        sdl3SeamlessByVm.set(vmId, seamless);
        void syncSdl3ChromeForVm(vmId);
        render();
      }
    } catch {
      // Seamless state stays unchanged if RPC is not ready yet.
    }
  } catch {
    // Window may already be closing or RPC not ready yet.
  }
}

async function pollSdl3FrontApp(vm: VmProfile): Promise<void> {
  if (!runningVmIds.has(vm.id)) return;
  const generation = sdl3GuestScreens.token(vm.id);
  if (sdl3FrontAppInFlight.get(vm.id) === generation) return;
  sdl3FrontAppInFlight.set(vm.id, generation);
  try {
    const raw = await invoke<string>("rpc_ui_snapshot", { id: vm.id });
    if (!runningVmIds.has(vm.id) || !sdl3GuestScreens.isCurrent(vm.id, generation)) return;
    sdl3GuestScreens.observe(vm.id, generation, raw);
    const frontApp = parseUiSnapshotFrontApp(raw);
    const prevFront = consoleFrontAppByVm.get(vm.id) ?? null;
    consoleFrontAppByVm.set(vm.id, frontApp);
    const nextTitle = formatSdl3WindowTitle(vm, frontApp, true);
    if (sdl3WindowTitleByVm.get(vm.id) !== nextTitle) {
      await invoke("set_vm_window_title", { id: vm.id, title: nextTitle });
      sdl3WindowTitleByVm.set(vm.id, nextTitle);
    }
    if (prevFront !== frontApp && currentView === "library" && selectedVmId === vm.id) {
      const frontEl = document.querySelector<HTMLElement>(".sdl3-running-panel [data-sdl3-front-app]");
      if (frontEl) applyTextIfChanged(frontEl, formatFrontAppDisplay(frontApp));
      else render();
    }
  } catch {
    // RPC may still be initializing or shutting down; retain safe state.
  } finally {
    if (sdl3FrontAppInFlight.get(vm.id) === generation) sdl3FrontAppInFlight.delete(vm.id);
  }
}

async function handleSdl3CloseRequested(vmId: string): Promise<void> {
  if (sdl3ClosePendingVms.has(vmId) || !runningVmIds.has(vmId)) return;
  sdl3ClosePendingVms.add(vmId);
  try {
    const vm = vms.find((candidate) => candidate.id === vmId);
    if (!vm) return;
    revealLibraryMac(vm.id);
    render();
    const thisWindow = getCurrentWindow();
    await thisWindow.show().catch(() => {});
    await thisWindow.unminimize().catch(() => {});
    await thisWindow.setFocus().catch(() => {});

    const decision = await showConsoleCloseDecision(vm, { canRestart: canRestartMac(vm) });
    if (decision === "cancel") return;
    if (decision === "restart") {
      await requestGuestRestart(vm.id);
      return;
    }
    if (decision === "suspend") {
      await captureSdl3WindowFrame(vm.id);
      if (!snapshotBusyByVm.has(vm.id)) {
        triggerVmAction("suspend-to-disk", vm.id);
      }
      return;
    }
    await captureSdl3WindowFrame(vm.id);
    if (decision === "keep-running") {
      await invoke("hide_vm_window", { id: vm.id }).catch(() => {});
      return;
    }
    if (decision === "shutdown") {
      await invoke("request_guest_shutdown", { id: vm.id });
      showToast("Shut down requested…", "info", 4000);
      return;
    }
    if (decision === "force-stop") {
      if (!await askConfirm({
        id: "console-force-stop-confirm",
        title: `Force Stop “${vm.name}”?`,
        confirmLabel: "Force Stop",
        destructive: true,
        busy: () => storageBusy,
        body: `
          <p>This immediately terminates the emulator. Anything the guest has not already
            saved <strong>will be lost</strong>.</p>`,
      })) return;
      await invoke("force_stop_vm", { id: vm.id });
    }
  } catch (err) {
    showToast(`Could not close the Mac window: ${String(err)}`, "error", 8000);
  } finally {
    sdl3ClosePendingVms.delete(vmId);
  }
}

async function syncSdl3ChromeForVm(vmId: string, force = false): Promise<void> {
  // Only the Library owns live writable-volumes & UnClassic slot state; auxiliary settings/wizard
  // windows start with empty caches and must never overwrite the native emulator chrome.
  if (isSettingsWindow || isAssistantWindow || currentView !== "library") return;
  if (!runningVmIds.has(vmId)) return;
  const vm = vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  // Native menus also need status when Settings and the parent device menu have
  // never been opened. Pending status uses the shared disabled/checking state.
  if (!writableVolumesByVm.has(vm.id) && !sdl3WritableVolumesPending.has(vm.id)) {
    sdl3WritableVolumesPending.add(vm.id);
    void refreshWritableVolumes(vm.id)
      .then(() => {
        if (currentView === "library" && selectedVmId === vm.id) render();
        if (runningVmIds.has(vm.id)) void syncSdl3ChromeForVm(vm.id);
      })
      .finally(() => sdl3WritableVolumesPending.delete(vm.id));
  }
  if (!guestToolsStatusByVm.has(vm.id) && !sdl3GuestToolsStatusPending.has(vm.id)) {
    // A slow status RPC must not be superseded by every chrome poll. A failed
    // lookup clears this marker so the next poll can try again.
    sdl3GuestToolsStatusPending.add(vm.id);
    void refreshGuestToolsStatus(vm.id, false).finally(() => sdl3GuestToolsStatusPending.delete(vm.id));
  } else if (guestToolsStatusByVm.has(vm.id)) {
    maybePromptGuestTools(vm.id);
  }
  const unclassicDiskAttached = unclassicDiskAttachedVmIds.has(vm.id);
  const guestTools = guestToolsReadinessFor(vm);
  const writableStatus = writableVolumesFor(vm.id);
  const writableSupported = writableStatus ? writableStatus.supported : opticalDeviceReadiness(vm).ready;
  const deviceView = {
    running: true,
    hasWorkDisk: writableStatus?.hasWorkDisk ?? false,
    workDiskOnTheMac: Boolean(workDiskVolume(vm.id)?.present),
    writableVolumesSupported: writableSupported,
    unclassicDiskAttached,
  };
  const reason = (kind: DeviceKind) =>
    deviceMenuItems(kind, vm, deviceView).find((item) => item.explanation)?.label ?? null;
  // Host viewport and resize proposal dimensions are not guest geometry. The
  // existing snapshot poll also follows changes made in guest Monitors directly.
  const resLabel = sdl3GuestScreens.label(vm.id);
  const openMacs = [...runningVmIds]
    .map((candidateId) => vms.find((candidate) => candidate.id === candidateId))
    .filter((candidate): candidate is VmProfile => Boolean(candidate))
    .map((candidate) => ({ id: candidate.id, name: candidate.name }));
  const stateJson = buildSdl3ChromePayload({
    vm_id: vm.id,
    mac_name: vm.name,
    resolution_locked: sdl3ResolutionLocked.has(vm.id),
    host_muted: sdl3HostAudioQuietByVm.get(vm.id) ?? false,
    mouse_grabbed: sdl3MouseGrabbedByVm.get(vm.id) ?? false,
    fullscreen: sdl3FullscreenByVm.get(vm.id) ?? false,
    seamless: sdl3SeamlessByVm.get(vm.id) ?? false,
    can_restart: canRestartMac(vm),
    snapshot_busy: snapshotBusyByVm.has(vm.id),
    can_use_optical: opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached,
    has_disc: Boolean(vm.runtime_optical_media),
    optical_label: vm.runtime_optical_media ? discLabelFor(vm.runtime_optical_media) : null,
    optical_reason: reason("optical"),
    guest_tools_enabled: guestTools.enabled,
    guest_tools_update_available: guestTools.updateAvailable ?? false,
    guest_tools_reason: guestTools.reason,
    can_use_writable_volumes: writableSupported,
    has_work_disk: writableStatus?.hasWorkDisk ?? false,
    work_disk_on_the_mac: Boolean(workDiskVolume(vm.id)?.present),
    work_disk_reason: reason("work-disk"),
    shared_folder_reason: reason("shared-folder"),
    resolution_label: resLabel,
    open_macs: openMacs,
  });
  if (!force && sdl3LastChromeJsonByVm.get(vm.id) === stateJson) return;
  try {
    await invoke("sync_vm_sdl3_chrome", { id: vm.id, stateJson });
    sdl3LastChromeJsonByVm.set(vm.id, stateJson);
  } catch {
    // RPC server may still be initializing; next poll retries automatically.
  }
}

async function handleSdl3ResizeRequested(vmId: string, width: number, height: number, browse = false): Promise<void> {
  if (!mayRequestDisplayResize(runningVmIds.has(vmId), sdl3ResolutionLocked.has(vmId), browse)) return;
  const existing = sdl3ResizeSessions.get(vmId);
  if (existing) { existing.request(width, height, browse); return; }
  // Bind once at coordinator creation, not on each physical drag. Restart
  // disposes this owner, so the next request must acquire a fresh run identity.
  const token = sdl3ResizeSessions.beginRequest(vmId);
  let runId: number;
  try {
    const runs = await invoke<Record<string, { runId: number }>>("get_vm_launch_times");
    runId = runs[vmId]?.runId;
  } catch { return; }
  if (!mayRequestDisplayResize(runningVmIds.has(vmId), sdl3ResolutionLocked.has(vmId), browse)) return;
  const controller = sdl3ResizeSessions.forRun(vmId, token, runId, () =>
    new ConsoleResizeCoordinator({
      rpc: async (action, ticket, w = 0, h = 0) =>
        parseDisplayResizeState(await invoke<string>("rpc_display_resize", { id: vmId, action, ticket, width: w, height: h })),
      unchanged: (state) => {
        if (state.viewportWidth === state.currentWidth && state.viewportHeight === state.currentHeight) return;
        showToast(
          `Mac resolution unchanged (${state.currentWidth} × ${state.currentHeight}). Use Display & Resolution to choose another size.`,
          "info",
          5000,
        );
      },
      current: () => runningVmIds.has(vmId) && sdl3ResizeSessions.isCurrent(vmId, runId),
      sleep: (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
      update: (state) => {
        if (state) sdl3ResizeStateByVm.set(vmId, state);
        else sdl3ResizeStateByVm.delete(vmId);
        updateSdl3ResizePresentation(vmId, state);
      },
      fail: (message) => showToast(message.replace(/^Error: /, ""), "error"),
      askApproval: async (plan, signal) => {
        revealLibraryMac(vmId);
        render();
        const thisWindow = getCurrentWindow();
        await thisWindow.show().catch(() => {});
        await thisWindow.unminimize().catch(() => {});
        await thisWindow.setFocus().catch(() => {});
        return showConsoleResizeConfirmation(plan, signal);
      },
    }));
  controller?.request(width, height, browse);
}

async function chooseSdl3Resolution(vmId: string): Promise<void> {
  if (!runningVmIds.has(vmId)) return;
  const generation = sdl3GuestScreens.token(vmId);
  try {
    // Viewport is proposal context only. Browse still requires a fresh driver
    // catalogue, explicit confirmation and authentic DMEnd completion.
    const frame = await invoke<WindowFrame>("get_vm_window_frame", { id: vmId });
    if (!runningVmIds.has(vmId) || !sdl3GuestScreens.isCurrent(vmId, generation)) return;
    await handleSdl3ResizeRequested(vmId, frame.width, frame.height, true);
  } catch {
    if (runningVmIds.has(vmId) && sdl3GuestScreens.isCurrent(vmId, generation)) {
      showToast("The Mac's display is not available yet. Try again after its desktop appears.", "error");
    }
  }
}

async function handleSdl3FilesDropped(vmId: string, paths: string[]): Promise<void> {
  if (!paths.length) return;
  const { stageable, volumeFiles } = partitionSdl3DroppedPaths(paths);
  for (const dropped of stageable) {
    await stageAndInsert(vmId, dropped, { title: titleFromFileName(fileName(dropped)) });
  }
  if (volumeFiles.length > 0) {
    await refreshWritableVolumes(vmId);
    const workVol = workDiskVolume(vmId)?.path
      ?? writableVolumesFor(vmId)?.volumes.find((vol) => !vol.readOnly)?.path;
    if (workVol) {
      await copyFilesOntoVolume(vmId, workVol, volumeFiles);
    } else {
      // No writable volume: one ordinary file (or folder) arrives as a disc holding it, forks
      // and type/creator kept. No title is passed, so `sheep stage` names the disc and the toast
      // shows what was stamped: a file from its full name, a folder from its stem, both with
      // colons turned into hyphens and a MacRoman-safe fallback (software_stage._safe_volume_name).
      const plan = planSdl3NoWorkDiskDrop(stageable, volumeFiles);
      if (plan.insert) await stageAndInsert(vmId, plan.insert, { allowFile: true });
      if (plan.skipped > 0) {
        showToast(
          `Without a Work Disk this Mac takes one dropped item at a time; ${plan.skipped} ` +
            `${plan.skipped === 1 ? "item was" : "items were"} not added. Add a Work Disk in ` +
            "Mac Settings to copy several files at once.",
          "info",
          8000,
        );
      }
    }
  }
}

async function bringLibraryWindowToFront(vmId?: string): Promise<void> {
  if (vmId) {
    revealLibraryMac(vmId);
    render();
  }
  const thisWindow = getCurrentWindow();
  await thisWindow.show().catch(() => {});
  await thisWindow.unminimize().catch(() => {});
  await thisWindow.setFocus().catch(() => {});
}

async function dispatchSdl3MenuCommand(vmId: string, command: string): Promise<void> {
  if (!command) return;
  if (command.startsWith("window.focus:")) {
    const focusId = command.slice("window.focus:".length);
    if (focusId) {
      await invoke("raise_vm_window", { id: focusId, activationToken: null }).catch((err) => {
        showToast(`Could not focus Mac window: ${String(err)}`, "error", 5000);
      });
    }
    return;
  }
  switch (command) {
    case "window.library":
      currentView = "library";
      if (vmId) revealLibraryMac(vmId);
      render();
      await bringLibraryWindowToFront();
      return;
    case "file.newmac":
      await bringLibraryWindowToFront();
      triggerVmAction("wizard", "");
      return;
    case "file.import":
      await bringLibraryWindowToFront();
      triggerVmAction("import-prefs", "");
      return;
    case "help.acknowledgements":
      await bringLibraryWindowToFront();
      triggerVmAction("show-acknowledgements", "");
      return;
    case "help.faq":
      await bringLibraryWindowToFront();
      triggerVmAction("show-help", "");
      return;
    case "help.bug_report":
    case "help.bugreport":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("bug-report", vmId);
      return;
    case "view.lock_resolution":
      triggerVmAction("toggle-sdl3-resolution-lock", vmId);
      return;
    case "view.resolution":
      await chooseSdl3Resolution(vmId);
      return;
    case "view.fullscreen":
    case "toggle_fullscreen":
      triggerVmAction("toggle-sdl3-fullscreen", vmId);
      return;
    case "view.seamless":
      triggerVmAction("toggle-sdl3-seamless", vmId);
      return;
    case "view.seamless_entered":
      sdl3SeamlessByVm.set(vmId, true);
      void syncSdl3ChromeForVm(vmId);
      render();
      return;
    case "view.seamless_exited":
      sdl3SeamlessByVm.set(vmId, false);
      void syncSdl3ChromeForVm(vmId);
      render();
      return;
    case "mac.mute":
      triggerVmAction("toggle-sdl3-audio", vmId);
      return;
    case "mac.pointer_grab":
      triggerVmAction("toggle-sdl3-pointer-grab", vmId);
      return;
    case "mac.screenshot":
      triggerVmAction("capture-sdl3-screenshot", vmId);
      return;
    case "mac.settings":
    case "mac.configure":
      await openMacSettings(vmId, "general");
      return;
    case "mac.shutdown":
      try {
        await invoke("request_guest_shutdown", { id: vmId });
        showToast("Shut down requested…", "info", 4000);
      } catch (err) {
        showToast(`Could not shut down this Mac: ${String(err)}`, "error", 8000);
      }
      return;
    case "mac.restart": {
      const targetVm = vms.find((candidate) => candidate.id === vmId);
      if (targetVm && !canRestartMac(targetVm)) {
        showToast("Restart is unavailable for this Mac configuration.", "info", 5000);
        return;
      }
      await requestGuestRestart(vmId);
      return;
    }
    case "mac.savesnapshot":
      snapshotRaiseLibraryOnError.add(vmId);
      triggerVmAction("save-snapshot", vmId);
      return;
    case "mac.suspend":
      snapshotRaiseLibraryOnError.add(vmId);
      triggerVmAction("suspend-to-disk", vmId);
      return;
    case "mac.forcestop": {
      const targetVm = vms.find((candidate) => candidate.id === vmId);
      if (!targetVm) return;
      await bringLibraryWindowToFront(vmId);
      if (!await askConfirm({
        id: "sdl3-force-stop-confirm",
        title: `Force Stop “${targetVm.name}”?`,
        confirmLabel: "Force Stop",
        destructive: true,
        busy: () => storageBusy,
        body: `
          <p>This immediately terminates the emulator. Anything the guest has not already
            saved <strong>will be lost</strong>.</p>`,
      })) return;
      await invoke("force_stop_vm", { id: vmId }).catch((err) => {
        showToast(`Could not force stop this Mac: ${String(err)}`, "error", 8000);
      });
      return;
    }
    case "devices.optical.insert":
    case "devices.insertdisc":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("insert-runtime-optical", vmId);
      return;
    case "devices.optical.eject":
    case "devices.ejectdisc":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("eject-runtime-optical", vmId);
      return;
    case "devices.optical.library":
    case "devices.softwarelibrary":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("show-catalog", vmId);
      return;
    case "devices.classicsoftware":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("show-classic-software", vmId);
      return;
    case "devices.optical.guesttools":
      await bringLibraryWindowToFront(vmId);
      await insertGuestTools(vmId);
      return;
    case "devices.stage":
    case "devices.insertfolder":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("insert-software-folder", vmId);
      return;
    case "devices.workdisk.open": {
      await bringLibraryWindowToFront(vmId);
      const workDisk = workDiskVolume(vmId);
      if (workDisk?.present) {
        const button = document.createElement("button");
        button.dataset.action = "hand-over-volume";
        button.dataset.id = vmId;
        button.dataset.volume = workDisk.path;
        void handleAction({ target: button } as unknown as Event);
      } else {
        await openMacSettings(vmId, "work-disk");
      }
      return;
    }
    case "devices.workdisk.attach":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("work-disk-attach", vmId);
      return;
    case "devices.workdisk.attachimage":
      await bringLibraryWindowToFront(vmId);
      triggerVmAction("attach-writable-disk-image", vmId);
      return;
    case "devices.workdisk.detach":
      triggerVmAction("work-disk-detach", vmId);
      return;
    case "devices.sharedfolder":
    case "devices.sharedfolder.open":
      await openMacSettings(vmId, "shared-folder");
      return;
    default: {
      if (dispatchLibraryMenuCommand(command)) return;
      const mapped = actionForMenuCommand(command);
      if (mapped) triggerVmAction(mapped, vmId);
    }
  }
}

async function handleGuestSettingsAction(
  vmId: string,
  event: { kind: string; target: string; value?: boolean | null; value_str?: string | null },
): Promise<void> {
  const parsed = parseGuestSettingsAction(event);
  if (!parsed) return;
  if (parsed.kind === "open_section") {
    await openMacSettings(vmId, parsed.section, { activateHost: true });
    return;
  }
  if (!runningVmIds.has(vmId)) return;
  switch (parsed.toggle) {
    case "audio_mute":
      try {
        await invoke("set_vm_host_audio_quiet", { id: vmId, quiet: parsed.value });
        sdl3HostAudioQuietByVm.set(vmId, parsed.value);
        sdl3LastChromeJsonByVm.delete(vmId);
        void syncSdl3ChromeForVm(vmId, true);
        render();
      } catch (err) {
        showToast(`Could not change host sound: ${String(err)}`, "error", 6000);
      }
      break;
    case "resolution_lock":
      if (parsed.value) {
        sdl3ResolutionLocked.add(vmId);
      } else {
        sdl3ResolutionLocked.delete(vmId);
      }
      sdl3LastChromeJsonByVm.delete(vmId);
      void syncSdl3ChromeForVm(vmId, true);
      render();
      break;
    case "printer_open_preview":
      try {
        await invoke("update_vm_setting", {
          id: vmId,
          key: "printer_open_preview",
          value: parsed.value ? "true" : "false",
        });
        const vm = vms.find((candidate) => candidate.id === vmId);
        if (vm) vm.printer_open_preview = parsed.value;
        sdl3LastChromeJsonByVm.delete(vmId);
        void syncSdl3ChromeForVm(vmId, true);
        render();
      } catch (err) {
        showToast(`Could not change Open in Preview: ${String(err)}`, "error", 6000);
      }
      break;
  }
}

async function handleSdl3ConsoleEvent(envelope: Sdl3ConsoleEventEnvelope): Promise<void> {
  const { id, event } = envelope;
  if (!id || !event) return;
  switch (event.event) {
    case "close_requested":
      await handleSdl3CloseRequested(id);
      break;
    case "resize_requested":
      await handleSdl3ResizeRequested(id, event.width, event.height);
      break;
    case "files_dropped":
      await handleSdl3FilesDropped(id, event.paths);
      break;
    case "focus_changed":
      if (event.focused) {
        await restoreSdl3WindowFrame(id);
        void syncMacMenu();
        void syncSdl3ChromeForVm(id);
      } else {
        await captureSdl3WindowFrame(id);
      }
      break;
    case "menu_action":
      await dispatchSdl3MenuCommand(id, event.action);
      break;
    case "guest_settings_action":
      await handleGuestSettingsAction(id, event);
      break;
    case "guest_tools_installed":
      void reloadGuestToolsStatus(id);
      break;
    case "hibernate_requested":
      if (!snapshotBusyByVm.has(id)) {
        snapshotRaiseLibraryOnError.add(id);
        triggerVmAction("suspend-to-disk", id);
      }
      break;
    case "sleep_state":
      if (hangWatches.setSleeping(id, event.sleeping) && currentView === "library" && selectedVmId === id) {
        render();
      }
      break;
    case "hang_state":
      if (hangWatches.setHangState(id, event.hanging, event.reason) && currentView === "library" && selectedVmId === id) {
        render();
      }
      break;
  }
}

async function openConsoleWindow(
  vmId: string, focus = true, settingsSectionToOpen?: string,
) {
  void restoreSdl3WindowFrame(vmId);
  void refreshWritableVolumes(vmId).then(() => void syncSdl3ChromeForVm(vmId));
  void syncSdl3ChromeForVm(vmId);
  if (settingsSectionToOpen) {
    await openMacSettings(vmId, settingsSectionToOpen);
  }
  if (focus) {
    try {
      await invoke("show_vm_window", { id: vmId });
    } catch (err) {
      showToast(String(err), "error", 5000);
    }
  }
}

function ensurePrefsLoaded() {
  if (selectedVmId && selectedVmId !== prefsLoadedFor()) {
    const targetId = selectedVmId;
    loadVmPrefs(targetId).then(() => {
      // Only apply if the selection hasn't changed during the async load (fixes race: bug 3)
      if (selectedVmId === targetId) {
        setPrefsLoadedFor(targetId);
        render();
      }
    });
  }
}


function renderSettings(): string {
  const vm = vms.find((candidate) => candidate.id === selectedVmId);
  // Fetched once per Mac; the answer re-renders. Refreshed after a start or stop (vm-updated).
  if (vm && !guestToolsStatusByVm.has(vm.id)) void refreshGuestToolsStatus(vm.id);
  if (vm && !machineTypeStatusByVm.has(vm.id)) void refreshMachineTypeStatus(vm.id);
  if (
    !hostMediaDevicesLoading &&
    (hostMediaDevicesSnapshot === null || (settingsSection === "sound" && Date.now() - hostMediaDevicesLastFetchedAt > 5000))
  ) {
    void refreshHostMediaDevices();
  }
  if (!vm) return `<main class="console-unavailable"><h1>Mac unavailable</h1><p>This Mac is no longer in your library.</p><button class="btn btn-secondary" data-action="back-to-library">Close</button></main>`;
  const runtimeAvailable = unclassic.view.status
    ? unclassic.view.status.available
    : settingsUnclassicRuntimeAvailable;
  return `<main class="configuration-window">
    ${renderMacSettingsPanel(runningVmIds.has(vm.id), {
      sections: settingsSections(), chosen: settingsSection,
      summary: (section) => section === "unclassic"
        ? unclassicSummary(vm, runtimeAvailable)
        : section === "guest-services"
          ? diskSummary(diskService, runningVmIds.has(vm.id))
          : section === "optical" && runningVmIds.has(vm.id) && !vm.runtime_optical_media && unclassicDiskAttachedVmIds.has(vm.id)
            ? "In use by UnClassic"
            : hardwareSummary(vm, section, discLabelFor),
      content: (section) => renderHardwarePage(vm, runningVmIds.has(vm.id), section, {
        diskService, developerTools: developerToolsEnabled, mediaCheck: settingsMediaCheck,
        backups: vmBackups, debugEnvVars: getDebugEnvVars, discLabelFor,
        writableVolumes: writableVolumesFor(vm.id), guestVmRuntimeStatus: guestVmRuntimeStatusByVm.value(vm.id),
        sheepsslEngine: engineStatus ? Boolean(engineStatus.found && engineStatus.sheepssl) : null,
        sheepsslAutomaticOn: Boolean(engineStatus?.found && engineStatus.sheepsslAutomaticOn),
        sheepsslSimplifyEngine: engineStatus ? Boolean(engineStatus.found && engineStatus.sheepsslSimplify) : null,
        sheepsslSimplifyAutomaticOn: Boolean(engineStatus?.found && engineStatus.sheepsslSimplifyAutomaticOn),
        printerEngine: engineStatus ? Boolean(engineStatus.found && engineStatus.printer) : null,
        ghostscriptAvailable: engineStatus ? Boolean(engineStatus.ghostscriptAvailable) : null,
        ghostscriptSource: engineStatus?.ghostscriptSource ?? null,
        ghostscriptManagedInstalled: Boolean(engineStatus?.ghostscriptManagedInstalled),
        ghostscriptInstallerAvailable: Boolean(engineStatus?.ghostscriptInstallerAvailable),
        ghostscriptVersion: engineStatus?.ghostscriptVersion,
        ghostscriptInstallerBytes: engineStatus?.ghostscriptInstallerBytes,
        pdfConverterBusy,
        defaultPrinterDir: engineStatus?.defaultPrinterDir,
        guestTools: guestToolsStatusByVm.get(vm.id) ?? null,
        machineType: machineTypeStatusByVm.get(vm.id) ?? null,
        hostMediaDevices: hostMediaDevicesSnapshot,
        unclassicRuntimeAvailable: runtimeAvailable,
        unclassicDiskAttached: unclassicDiskAttachedVmIds.has(vm.id),
        unclassicView: unclassic.view,
      }),
    })}
    <footer class="configuration-window__footer"><span>Changes save automatically.</span><button class="btn btn-primary" data-action="back-to-library">Done</button></footer>
  </main>`;
}

function refreshVdeHostStatus(): void {
  const status = document.getElementById("vde-host-status");
  if (!status || !selectedVmId) return;
  const displayed = getPref("ether");
  void invoke<VdeHostStatus | null>("get_vde_host_status", { id: selectedVmId, displayed }).then((detail) => {
    if (status.isConnected) status.textContent = detail
      ? vdeHostStatusText(detail, status.dataset.customEndpoint === "true")
      : "The saved connection differs from this view. Reopen Mac Settings for the latest settings.";
  }).catch(() => {
    if (status.isConnected) status.textContent = "SheepStation checks the connection at startup.";
  });
}

const vdeLaunchNoticesByVm = new Map<string, VdeLaunchNotice>();

function vdeLaunchNoticeFor(vmId: string): VdeLaunchNotice {
  let notice = vdeLaunchNoticesByVm.get(vmId);
  if (!notice) {
    notice = new VdeLaunchNotice();
    vdeLaunchNoticesByVm.set(vmId, notice);
  }
  return notice;
}

async function refreshVdeLaunchReport(id: string): Promise<void> {
  const report = await invoke<VdeLaunchReport | null>("get_vde_launch_report", { id }).catch(() => null);
  if (selectedVmId === id && report && vdeLaunchNoticeFor(id).observe(report)) render();
}

function renderConsoleDeviceStatuses(vm: VmProfile, isRunning: boolean): string {
  const unclassicHoldsOptical = isRunning && !vm.runtime_optical_media && unclassicDiskAttachedVmIds.has(vm.id);
  const installer = startupInstallerPath(vm);
  const discLabel = vm.runtime_optical_media
    ? discLabelFor(vm.runtime_optical_media)
    : installer
      ? `Startup disc · ${discLabelFor(installer)}`
      : unclassicHoldsOptical
        ? "In use by UnClassic"
        : "No disc inserted";
  const activityAttrs = (kind: "system" | "exchange" | "optical") => {
    const saved = consoleDeviceActivitySnapshot.get(`${vm.id}:${kind}`);
    const events = saved?.events ?? 0;
    const accentEvents = saved?.accentEvents ?? 0;
    const extra = [
      `data-device-activity="${kind}"`,
      `data-activity-events="${events}"`,
      accentEvents > 0 ? `data-activity-accent-events="${accentEvents}"` : "",
      saved?.lastOperation ? `data-activity-last-operation="${escapeAttr(saved.lastOperation)}"` : "",
      saved?.lastAccentColor ? `data-activity-last-accent-color="${escapeAttr(saved.lastAccentColor)}"` : "",
    ].filter(Boolean).join(" ");
    const active = Boolean(saved?.active);
    const label = saved ? deviceActivityText(active, saved.writing) : "Idle";
    return { extra, activeClass: active ? " console-device-status--active" : "", label };
  };
  const sys = vm.machine_target === "newworld" ? activityAttrs("system") : null;
  const exch = vm.exchange_disk ? activityAttrs("exchange") : null;
  const opt = vm.machine_target === "newworld" ? activityAttrs("optical") : null;
  return `<div class="console-device-statuses" role="group" aria-label="This Mac's devices" data-id="${escapeAttr(vm.id)}">
    <button class="console-device-status console-device-status--menu${sys?.activeClass ?? ""}" data-action="device-menu" data-device="system" title="System Disk: ${escapeAttr(systemDiskLabel(vm))}" data-id="${escapeAttr(vm.id)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu" ${sys?.extra ?? ""}>
      ${consoleDeviceIcon("disk")}
      <span class="console-device-status__copy"><strong>System Disk</strong><small>${escapeHtml(systemDiskLabel(vm))}${sys ? ` · <span data-activity-label>${escapeHtml(sys.label)}</span>` : ""}</small></span>
      <span class="console-device-status__chevron" aria-hidden="true">⌄</span>
    </button>
    ${/*
       Point at the object to act on it. These readouts were inert; each is now the way
       into that device's own menu, which is also where the reason lives when the device
       cannot be used. A real <button>, not a div with a click handler, so it is
       keyboard-reachable and announces itself.
    */""}
    <button class="console-device-status console-device-status--menu" data-action="device-menu" data-device="work-disk" title="Work Disk" data-id="${escapeAttr(vm.id)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu">
      ${consoleDeviceIcon("disk")}
      <span class="console-device-status__copy"><strong>Work Disk</strong><small data-console-work-disk-status>${escapeHtml(workDiskStatusText(vm, isRunning))}</small></span>
      <span class="console-device-status__chevron" aria-hidden="true">⌄</span>
    </button>
    ${exch ? `<button class="console-device-status console-device-status--menu${exch.activeClass}" data-action="device-menu" data-device="exchange" title="Removable Disk" data-id="${escapeAttr(vm.id)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu" ${exch.extra}>
      ${consoleDeviceIcon("disk")}
      <span class="console-device-status__copy"><strong>Removable Disk</strong><small>${escapeHtml(fileName(vm.exchange_disk!))} · <span data-activity-label>${escapeHtml(exch.label)}</span></small></span>
      <span class="console-device-status__chevron" aria-hidden="true">⌄</span>
    </button>` : ""}
    <button class="console-device-status console-device-status--menu${opt?.activeClass ?? ""}" data-action="device-menu" data-device="optical" title="CD/DVD: ${escapeAttr(discLabel)}" data-id="${escapeAttr(vm.id)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu" ${opt?.extra ?? ""}>
      ${consoleDeviceIcon("optical")}
      <span class="console-device-status__copy"><strong>CD/DVD</strong><small>${escapeHtml(discLabel)}${opt ? ` · <span data-activity-label>${escapeHtml(opt.label)}</span>` : ""}</small></span>
      <span class="console-device-status__chevron" aria-hidden="true">⌄</span>
    </button>
  </div>`;
}

interface ConsoleDeviceCounters {
  systemReads: number;
  systemWrites: number;
  exchangeReads: number;
  exchangeWrites: number;
  opticalReads: number;
  guestEjects: number;
}

const consoleActivityLastByVm = new Map<string, ConsoleDeviceCounters>();
const consoleDeviceActivitySnapshot = new Map<string, {
  events: number;
  accentEvents: number;
  lastOperation: string;
  lastAccentColor: string;
  active: boolean;
  writing: boolean;
}>();
let consoleActivityPollBusy = false;
const consoleFrontAppByVm = new Map<string, string | null>();
const CONSOLE_ACTIVITY_MIN_VISIBLE_MS = 750;
const consoleActivityHoldUntil: Record<"system" | "exchange" | "optical", number> = {
  system: 0,
  exchange: 0,
  optical: 0,
};

function parseConsoleDeviceCounters(stats: string): ConsoleDeviceCounters | null {
  const value = (key: string) => Number(stats.match(new RegExp(`(?:^| )${key}=(\\d+)`))?.[1]);
  const counters = {
    systemReads: value("system_reads"),
    systemWrites: value("system_writes"),
    exchangeReads: value("exchange_reads"),
    exchangeWrites: value("exchange_writes"),
    opticalReads: value("optical_reads"),
    guestEjects: value("guest_ejects"),
  };
  return Object.values(counters).every(Number.isFinite) ? counters : null;
}

function updateConsoleDeviceIndicator(vmId: string, kind: "system" | "exchange" | "optical", active: boolean, writing: boolean) {
  const indicator = document.querySelector<HTMLElement>(`[data-device-activity="${kind}"]`);
  if (!indicator) return;
  const icon = indicator.querySelector<HTMLElement>(".console-device-status__icon");
  indicator.dataset.activityAccentEvents ||= "0";
  const key = `${vmId}:${kind}`;
  if (active) {
    // WHY hold a measured pulse: a successful ATA burst can begin and finish
    // inside one 250 ms polling interval. Keep only a counter-created pulse
    // visible long enough for ordinary human perception and UI sampling;
    // unchanged polls may expire it but can never create or extend activity.
    consoleActivityHoldUntil[kind] = performance.now() + CONSOLE_ACTIVITY_MIN_VISIBLE_MS;
  } else if (performance.now() < consoleActivityHoldUntil[kind]) {
    return;
  }
  indicator.classList.toggle("console-device-status--active", active);
  const label = indicator.querySelector<HTMLElement>("[data-activity-label]");
  // The visible word is the text equivalent of the lamp's colour, and part of the button's
  // accessible name. No aria-label here: see deviceActivityText for what the old one broke.
  if (label) label.textContent = deviceActivityText(active, writing);
  const snapshot = consoleDeviceActivitySnapshot.get(key) ?? {
    events: Number(indicator.dataset.activityEvents || "0"),
    accentEvents: Number(indicator.dataset.activityAccentEvents || "0"),
    lastOperation: indicator.dataset.activityLastOperation || "",
    lastAccentColor: indicator.dataset.activityLastAccentColor || "",
    active: false,
    writing: false,
  };
  snapshot.active = active;
  snapshot.writing = writing;
  if (active) {
    snapshot.lastOperation = writing ? "Writing" : "Reading";
    indicator.dataset.activityLastOperation = snapshot.lastOperation;
    const events = Number(indicator.dataset.activityEvents || "0") + 1;
    snapshot.events = events;
    indicator.dataset.activityEvents = String(events);
    if (icon) {
      const probe = document.createElement("span");
      probe.style.color = "var(--ss-accent)";
      document.body.appendChild(probe);
      const activeColor = getComputedStyle(icon).color;
      const accentColor = getComputedStyle(probe).color;
      probe.remove();
      if (activeColor === accentColor) {
        // Durable acceptance history records the real computed snap endpoint.
        // This readback never participates in styling and cannot create or
        // extend an I/O event.
        const accentEvents = Number(indicator.dataset.activityAccentEvents || "0") + 1;
        snapshot.accentEvents = accentEvents;
        snapshot.lastAccentColor = activeColor;
        indicator.dataset.activityAccentEvents = String(accentEvents);
        indicator.dataset.activityLastAccentColor = activeColor;
      }
    }
  }
  consoleDeviceActivitySnapshot.set(key, snapshot);
}

async function pollConsoleDeviceActivity(vmId: string) {
  const sdl3LibraryActive = !isSettingsWindow
    && !isAssistantWindow
    && currentView === "library";
  const hasPendingSwap = pendingOpticalSwapRetryByVm.has(vmId);
  if (consoleActivityPollBusy || !sdl3LibraryActive || (selectedVmId !== vmId && !hasPendingSwap) || !runningVmIds.has(vmId)) return;
  consoleActivityPollBusy = true;
  try {
    const counters = parseConsoleDeviceCounters(await invoke("rpc_get_stats", { id: vmId }) as string);
    if (!counters) return;
    const previous = consoleActivityLastByVm.get(vmId) ?? null;
    consoleActivityLastByVm.set(vmId, counters);
    if (!previous) return; // historical totals establish a baseline; they are not current activity.
    const systemWriting = counters.systemWrites !== previous.systemWrites;
    const exchangeWriting = counters.exchangeWrites !== previous.exchangeWrites;
    updateConsoleDeviceIndicator(vmId, "system", systemWriting || counters.systemReads !== previous.systemReads, systemWriting);
    updateConsoleDeviceIndicator(vmId, "exchange", exchangeWriting || counters.exchangeReads !== previous.exchangeReads, exchangeWriting);
    updateConsoleDeviceIndicator(vmId, "optical", counters.opticalReads !== previous.opticalReads, false);
    if (counters.guestEjects > previous.guestEjects) {
      // Attribute the eject to the VM this poll is for (vmId), not "whichever VM
      // currently shows optical media" -- the counters are per-VM (this poll is
      // gated on selectedVmId === vmId above), but vms.find(...) would pick the
      // first VM with media loaded, which is wrong when more than one VM is
      // running with a disc inserted.
      void (async () => {
        try {
          await invoke("eject_runtime_optical", { id: vmId });
          vms = await loadVms();
          await emit("vm-updated", { id: vmId });
          const pendingSwapRetry = pendingOpticalSwapRetryByVm.get(vmId);
          if (pendingSwapRetry) {
            pendingSwapRetry();
          } else {
            showToast("Disc ejected in Mac OS; released", "success");
          }
          render();
        } catch (err) {
          showToast(`Mac OS ejected the disc but the host could not release it: ${err}. Use the Eject button to release it manually.`,
                    "error", 10000);
        }
      })();
    }
  } catch {
    // VM launch/exit can race one poll. The running-state poll owns lifecycle UI.
  } finally {
    consoleActivityPollBusy = false;
  }
}

/** #2979: refresh the waiting copy each second while this Mac is in a bounded wait. */
let stopAdmissionCountdown: (() => void) | null = null;
function updateLibraryAdmissionCountdown(): void {
  if (currentView !== "library" || !selectedVmId) return;
  const queue = launchQueueByVm.get(selectedVmId);
  const callout = document.querySelector<HTMLElement>("[data-sdl3-admission-callout]");
  if (!queue?.waiting || !callout) return;
  const view = transportStatusView("connecting", queue);
  applyTextIfChanged(callout.querySelector<HTMLElement>("strong"), view.heading);
  applyTextIfChanged(callout.querySelector<HTMLElement>("p"), view.copy);
}

function syncAdmissionCountdown() {
  const queue = selectedVmId && currentView === "library" && runningVmIds.has(selectedVmId)
    ? launchQueueByVm.get(selectedVmId)
    : undefined;
  const counting = Boolean(queue?.waiting && queue.boundS);
  if (counting && !stopAdmissionCountdown) {
    stopAdmissionCountdown = startCountdown(() => {
      updateLibraryAdmissionCountdown();
    });
  } else if (!counting && stopAdmissionCountdown) {
    stopAdmissionCountdown();
    stopAdmissionCountdown = null;
  }
}

/** Apply a supervisor launch-queue report for `vmId`; true when the copy changed. */
function applyLaunchQueue(vmId: string, queue: LaunchQueueState | null | undefined): boolean {
  const before = JSON.stringify(launchQueueByVm.get(vmId) ?? null);
  if (queue?.waiting) {
    launchQueueByVm.set(vmId, {
      waiting: true,
      purpose: queue.purpose ?? null,
      reason: queue.reason ?? null,
      boundS: queue.boundS ?? null,
      max: queue.max ?? null,
      waitingSinceMs: queue.waitingSinceMs ?? null,
    });
  }
  else launchQueueByVm.delete(vmId);
  const changed = before !== JSON.stringify(launchQueueByVm.get(vmId) ?? null);
  if (changed && selectedVmId === vmId) {
    syncAdmissionCountdown();
  }
  return changed;
}

function render() {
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
  // Polls rebuild Settings and the running Mac's long control column. Preserve each
  // independent scroller; reset when its selected section or Mac changes.
  // Restoring the old legacy .settings-content alone missed the new hardware pane.
  const scrollPositions = [".settings-content", ".console-settings__nav", ".console-settings__pane", ".cc-list", ".cc-detail"]
    .map((selector) => {
      const node = document.querySelector<HTMLElement>(selector);
      return { selector, top: node?.scrollTop ?? 0, section: node?.dataset.settingsSection,
        key: node?.dataset.scrollKey };
    });
  switch (currentView) {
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
      app.innerHTML = renderAppSettings(appSettingsContext());
      break;
  }
  bindEvents();
  // Before focus restore, so the focus() below (preventScroll) is not fighting a later jump.
  for (const saved of scrollPositions) {
    const pane = document.querySelector<HTMLElement>(saved.selector);
    if (pane && pane.dataset.settingsSection === saved.section && pane.dataset.scrollKey === saved.key) {
      pane.scrollTop = saved.top;
    }
  }
  void syncMacMenu();
  syncAdmissionCountdown();
  if (currentView === "library" && selectedVmId && runningVmIds.has(selectedVmId)) {
    updateSdl3ResizePresentation(selectedVmId, sdl3ResizeStateByVm.get(selectedVmId) ?? null);
  }
  let restore: HTMLElement | null = null;
  if (pendingFocusSelector) {
    restore = document.querySelector(pendingFocusSelector) as HTMLElement | null;
    pendingFocusSelector = "";
  } else if (focusWizardHeading) {
    restore = document.getElementById("wizard-step-title");
    focusWizardHeading = false;
  } else if (activeId) {
    restore = document.getElementById(activeId);
    if (!restore && activeAction === "unclassic") restore = document.getElementById("unclassic-primary");
  } else if (activeAction) {
    // Repeated rows share an action. Restoring the first match sends Enter to the wrong Mac.
    const macPart = activeMac ? `[data-id="${escapeCssValue(activeMac)}"]` : "";
    const targetPart = activeTarget ? `[data-target="${escapeCssValue(activeTarget)}"]` : "";
    const modePart = activeMode ? `[data-mode="${escapeCssValue(activeMode)}"]` : "";
    const sectionPart = activeSection ? `[data-section="${escapeCssValue(activeSection)}"]` : "";
    restore = document.querySelector(`[data-action="${escapeCssValue(activeAction)}"]${macPart}${targetPart}${modePart}${sectionPart}`);
  }
  restore?.focus({ preventScroll: true });
  if (activeSelection && restore instanceof HTMLInputElement) {
    try {
      restore.setSelectionRange(activeSelection.start, activeSelection.end);
    } catch { /* input type may disallow selection ranges on some engines */ }
  }
  if (activeSection) restore?.scrollIntoView({ block: "nearest", inline: "nearest" });
}

function bindEvents() {
  document.getElementById("library-search")?.addEventListener("input", (event) => {
    libraryQuery = (event.currentTarget as HTMLInputElement).value;
    render();
  });
  document.getElementById("library-filter")?.addEventListener("change", (event) => {
    libraryTargetFilter = (event.currentTarget as HTMLSelectElement).value as LibraryTargetFilter;
    render();
  });
  document.getElementById("library-sort")?.addEventListener("change", (event) => {
    librarySortOrder = (event.currentTarget as HTMLSelectElement).value as LibrarySortOrder;
    render();
  });
  document.getElementById("vm-name")?.addEventListener("input", (event) => {
    wizardState.vmName = (event.target as HTMLInputElement).value;
    const next = document.querySelector<HTMLButtonElement>('[data-action="wizard-next"]');
    if (next) next.disabled = !wizardState.vmName.trim();
  });
  document.querySelectorAll("[data-action]").forEach((el) => {
    // Skip rows of an open #context-menu. openContextMenu and the VM actions menu bind each of
    // their rows to a closure that closes the menu and calls handleAction itself. This query
    // covers the whole document, so a render() while a menu was open (startup refreshes do this)
    // gave a row a second handleAction listener, and one click then ran its action twice. For
    // Scale to Fit that toggled twice and left the scale unchanged (golden `return`, #2854:
    // three toggle toasts for two clicks). This does not cover other body-level overlays.
    if (el.closest("#context-menu")) return;
    el.addEventListener("click", handleAction);
  });

  document.querySelectorAll(".assistant-method[role=radio]").forEach((el) => {
    el.addEventListener("keydown", (event) => {
      const key = (event as KeyboardEvent).key;
      if (!["ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown"].includes(key)) return;
      event.preventDefault();
      // Only cards the user can see. The Old World card lives in a closed-by-default Advanced
      // fold (#2503); arrowing onto it would select a hidden option. With the fold closed there
      // is one visible card, and re-clicking it would only reset the wizard and re-run the New
      // World support check, so a lone card ignores the arrow keys.
      const cards = (Array.from(el.closest('[role="radiogroup"]')?.querySelectorAll('.assistant-method[role="radio"]') || []) as HTMLElement[])
        .filter((card) => !card.closest("details:not([open])"));
      if (cards.length < 2) return;
      const index = cards.indexOf(el as HTMLElement);
      const delta = key === "ArrowLeft" || key === "ArrowUp" ? -1 : 1;
      const next = cards[(index + delta + cards.length) % cards.length];
      next.focus();
      next.click();
    });
  });

  // Save immediately because Back and step navigation can leave without Continue.
  document.getElementById("ram-select")?.addEventListener("change", (event) => {
    wizardState.ramMb = Number((event.currentTarget as HTMLSelectElement).value);
  });
  const osTarget = document.querySelector<HTMLSelectElement>("#vm-os-target");
  if (osTarget) bindWizardSystemTarget(osTarget, wizardState, render);

  // Remember the Advanced fold's state without repainting: render() would otherwise rebuild it
  // closed. Recorded only, never acted on here, so this cannot loop with render().
  // Fresh Install disk size: re-check host space for the new size with the same rule create_vm
  // applies, so a size the Library cannot hold is refused here, not after Create.
  document.getElementById("system-disk-size")?.addEventListener("change", async (event) => {
    wizardState.systemDiskGiB = normalizeSystemDiskGiB((event.currentTarget as HTMLSelectElement).value, nativeSystemDiskChoices);
    pendingFocusSelector = "#system-disk-size";
    await recheckSystemDiskCapacity();
  });

  // Recorded only, never re-rendered: a repaint would rebuild the Review step (and its
  // Memory select) from state, and this choice has no other dependent markup.
  document.getElementById("wizard-unclassic")?.addEventListener("change", (event) => {
    wizardState.installUnclassic = (event.currentTarget as HTMLInputElement).checked;
  });
  document.getElementById("native-nvram")?.addEventListener("change", (event) => {
    wizardState.nativeNvram = (event.currentTarget as HTMLInputElement).checked;
  });

  document.querySelector("[data-wizard-advanced-targets]")?.addEventListener("toggle", (event) => {
    wizardState.advancedTargetsOpen = (event.currentTarget as HTMLDetailsElement).open;
  });

  // C2.0 RPC: instant runtime control via UDS (file-polling fallback retired)
  bindRuntimeToggles(
    document.querySelectorAll<HTMLSelectElement>("[data-action='runtime-toggle']"),
    {
      getSelectedVmId: () => selectedVmId,
      isRunning: (vmId) => runningVmIds.has(vmId),
      invoke,
      showToast,
      onRevertInputLockout: (vmId, previousValue) => {
        const next = { ...getDebugEnvVars(vmId) };
        if (previousValue) {
          next.NS_INPUT_LOCKOUT = previousValue;
        } else {
          delete next.NS_INPUT_LOCKOUT;
        }
        saveDebugEnvVars(vmId, next);
      },
    },
  );

  document.querySelectorAll<HTMLInputElement>("[data-snapshot-resync-rtc]").forEach((input) => {
    input.addEventListener("change", () => {
      const macId = input.dataset.snapshotResyncRtc;
      if (macId) {
        snapshotResyncRtcByVm.set(macId, input.checked);
      }
    });
  });

  document.querySelectorAll<HTMLElement>("[id^='debug-']").forEach((el) => {
    el.addEventListener("change", () => captureDebugEnvVars());
  });

  // Not in the prefs mapping below on purpose: Virtual Memory is a launch variable pair, not a
  // prefs key, so the generic handler finds no entry for this id and leaves it to this one.
  document.getElementById("setting-native-nvram")?.addEventListener("change", (ev) => {
    if (selectedVmId) void applyNativeNvramSetting(ev.currentTarget as HTMLSelectElement, selectedVmId);
  });
  document.getElementById("setting-guest-vm")?.addEventListener("change", (ev) => {
    if (selectedVmId) void applyGuestVmSetting(ev.currentTarget as HTMLSelectElement, selectedVmId);
  });
  // #2871: not in the prefs mapping below either; the Mac's manifest owns this choice.
  document.getElementById("setting-system-architecture")?.addEventListener("change", (ev) => {
    if (selectedVmId) void applySystemArchitectureSetting(ev.currentTarget as HTMLSelectElement, selectedVmId);
  });
  document.getElementById("setting-machine-type")?.addEventListener("change", (ev) => {
    if (selectedVmId) void applyMachineTypeSetting(ev.currentTarget as HTMLSelectElement, selectedVmId);
  });

  const mouseGrabScaleInput = document.getElementById("setting-mousegrabscale") as HTMLInputElement | null;
  const mouseGrabScaleOutput = document.getElementById("mousegrabscale-value") as HTMLOutputElement | null;
  mouseGrabScaleInput?.addEventListener("input", () => {
    const percent = normalizeMouseGrabScale(mouseGrabScaleInput.value);
    mouseGrabScaleInput.setAttribute("aria-valuetext", `${percent}%`);
    if (mouseGrabScaleOutput) mouseGrabScaleOutput.value = `${percent}%`;
  });

  // Safe per-Mac settings save on change in the modeless Configuration window.
  // App Settings has its own change binding: it is not a per-Mac Configuration pane, so it
  // does not sit inside .configuration-content and must not go through the prefs mapping.
  document.getElementById("app-setting-expert-mode")?.addEventListener("change", async (ev) => {
    const enabled = (ev.target as HTMLSelectElement).value === "on";
    try {
      await invoke("set_developer_tools", { enabled });
      developerToolsEnabled = enabled;
      // Every window holds its own copy and would otherwise keep rendering the old answer.
      await emit("developer-tools-changed", { enabled });
      render();
    } catch (err) {
      showToast(`Could not change expert mode: ${err}`, "error", 6000);
    }
  });

  document.querySelectorAll(".configuration-content input, .configuration-content select, .configuration-content textarea").forEach((el) => {
    el.addEventListener("change", async () => {
      if (!selectedVmId) return;
      const input = el as HTMLInputElement | HTMLSelectElement;
      const settingId = input.id;
      if (!settingId) return;
      // Choosing Custom only reveals the editor. Saving the unchanged preset
      // here would re-render immediately and hide the fields before any edit.
      if (settingId === "setting-screen-preset" && input.value === "custom") return;
      if (settingId === "setting-cpuclock-preset" && input.value === "custom") return;

      // Map DOM element IDs to pref keys + transform
      const mapping: Record<string, [string, (v: string) => string]> = {
        "setting-unclassic": ["unclassic", (v) => v],
        "setting-name": ["name", (v) => v],
        "setting-description": ["description", (v) => v],
        "setting-ram": ["ramsize", (v) => v + "M"],
        "setting-screen-preset": ["screen", (v) => v],
        // Both fields save one complete geometry. Host matching fills both before
        // emitting one change, so it cannot race two writes with partial sizes.
        "setting-screen-w": ["screen", () => customScreenPreference(
          (document.getElementById("setting-screen-w") as HTMLInputElement).value,
          (document.getElementById("setting-screen-h") as HTMLInputElement).value,
        )],
        "setting-screen-h": ["screen", () => customScreenPreference(
          (document.getElementById("setting-screen-w") as HTMLInputElement).value,
          (document.getElementById("setting-screen-h") as HTMLInputElement).value,
        )],
        "setting-frameskip": ["frameskip", (v) => v],
        "setting-cpuspeed": ["cpuspeed", (v) => String(normalizeCpuSpeedPct(v))],
        "setting-gfxaccel": ["gfxaccel", (v) => v],
        "setting-graphics-adapter": ["graphics_adapter", (v) => v],
        "setting-hosted-opengl": ["hosted_opengl", (v) => v],
        "setting-host-3d-backend": ["host_3d_backend", (v) => v === "cpu" ? "cpu" : "auto"],
        "setting-disk-transfer-mode": ["disk_transfer_mode", normalizeDiskTransferMode],
        "setting-auto_confirm_repair": ["auto_confirm_repair", (v) => v],
        "setting-init_grab": ["init_grab", (v) => v],
        "setting-mousewheelmode": ["mousewheelmode", (v) => v],
        "setting-mousewheellines": ["mousewheellines", (v) => v],
        "setting-mousegrabscale": ["mousegrabscale", (v) => String(normalizeMouseGrabScale(v))],
        "setting-mousegrabramp": ["mousegrabramp", (v) => v],
        "setting-mousebus": ["mousebus", (v) => v === "adb" || v === "usb" ? v : "auto"],
        // 0 = "use the device's own autopoll rate" (the default and authentic value).
        // The emulator clamps any nonzero value to the device rate, so this can only
        // ever slow polling down -- never overclock the emulated ADB bus.
        "setting-adbpollhz": ["adbpollhz", (v) => String(normalizeAdbPollHz(v))],
        "setting-swap_opt_cmd": ["swap_opt_cmd", (v) => v],
        "setting-hotkey": ["hotkey", (v) => v],
        "setting-keycodes": ["keycodes", (v) => v],
        "setting-scale_nearest": ["scale_nearest", (v) => v],
        "setting-scale_integer": ["scale_integer", (v) => v],
        "setting-seamless": ["seamless", (v) => (v === "true" ? "true" : "false")],
        "setting-dynamic_resize": ["dynamic_resize", (v) => v],
        "setting-video_mode_list": ["video_mode_list", (v) => v === "full" || v === "authentic" ? v : "legacy"],
        "setting-nosound": ["nosound", (v) => v],
        "setting-soundin": ["soundin", (v) => (v === "true" ? "true" : "false")],
        "setting-soundindevice": ["soundindevice", (v) => v],
        "setting-camera_enabled": ["camera_enabled", (v) => (v === "true" ? "true" : "false")],
        "setting-camera_device": ["camera_device", (v) => v],
        "setting-ethernet-adapter": ["ethernet_adapter", (v) => v],
        "setting-ether": ["ether", (v) => v],
        "setting-sheepssl": ["sheepssl", (v) => v === "on" || v === "off" ? v : "auto"],
        "setting-sheepssl-simplify": ["sheepssl_simplify", (v) => v === "on" || v === "off" ? v : "auto"],
        "setting-printer": ["printer", (v) => v === "off" ? "off" : "on"],
        "setting-printer_open_preview": ["printer_open_preview", (v) => v === "true" ? "true" : "false"],
        "setting-fastappletalk": ["fastappletalk", (v) => v],
        "setting-vncserver": ["vncserver", (v) => v],
        "setting-vncport": ["vncport", (v) => v],
        "setting-nocdrom": ["nocdrom", (v) => v],
        "setting-bootdriver": ["bootdriver", (v) => v],
        "setting-cpuclock-preset": ["cpuclock", (v) => v],
        "setting-cpuclock-mhz": ["cpuclock", (v) => String(normalizeCpuClockMhz(v))],
        "setting-jitcache": ["jitcachesize", (v) => v],
        "setting-ignoresegv": ["ignoresegv", (v) => v],
        "setting-ignoreillegal": ["ignoreillegal", (v) => v],
        "setting-idlewait": ["idlewait", (v) => v],
        "setting-altivec": ["altivec", (v) => v],
        "setting-noclipboard": ["noclipboard", (v) => v],
        "setting-hardcursor": ["hardcursor", (v) => v],
        "setting-seriala": ["seriala", (v) => v],
        "setting-serialb": ["serialb", (v) => v],
        "setting-keyboardtype": ["keyboardtype", (v) => v],
        "setting-sdlrender": ["sdlrender", (v) => v],
      };

      const entry = mapping[settingId];
      if (entry) {
        pendingConfigurationSaveCount++;
        const [key, transform] = entry;
        const rawValue = input instanceof HTMLInputElement && input.type === "checkbox"
          ? (input.checked ? "on" : "off")
          : input.value;
        const value = transform(rawValue);
        try {
          await invoke("update_vm_setting", { id: selectedVmId, key, value });
          // Reload VM list so sidebar/header reflect the change (e.g. name)
          vms = await loadVms();
          await loadVmPrefs(selectedVmId!);
          await emit("vm-updated", { id: selectedVmId });
          if (key === "name" && isSettingsWindow) {
            const updatedVm = vms.find((vm) => vm.id === selectedVmId);
            if (updatedVm) await getCurrentWindow().setTitle(`Settings for “${updatedVm.name}”`);
          }
          const isRunning = runningVmIds.has(selectedVmId!);
          const isMetadata = key === "name" || key === "description";
          let appliedLive = false;
          if (isRunning && key === "frameskip") {
            try {
              await invoke("rpc_set_frameskip", { id: selectedVmId, value: Number.parseInt(input.value, 10) });
              appliedLive = true;
            } catch {
              // The persisted value remains valid for the next start if live RPC is unavailable.
            }
          } else if (isRunning && key === "cpuspeed") {
            const pct = normalizeCpuSpeedPct(input.value);
            try {
              await invoke("rpc_set_cpu_speed", { id: selectedVmId, percent: pct });
              appliedLive = true;
            } catch (err) {
              showToast(`Saved for next start, could not update CPU speed live: ${String(err)}`, "error", 5000);
            }
          } else if (isRunning && key === "printer_open_preview") {
            appliedLive = true;
          }
          if (appliedLive) {
            showToast("Applied live", "success", 1600);
          } else if (isRunning && !isMetadata) {
            const label = key === "ramsize"
              ? "Mac Memory"
              : key === "seamless"
              ? "Start in Seamless Mode"
              : key === "soundin"
              ? "Microphone Input"
              : key === "soundindevice"
              ? "Microphone Device"
              : key === "camera_enabled"
              ? "Camera Input"
              : key === "camera_device"
              ? "Camera Device"
              : key;
            showToast(`${label} updated — takes effect on next restart`, "info", 3000);
          } else {
            showToast("Saved", "success", 1600);
          }
          render();
        } catch (err) {
          vms = await loadVms();
          await loadVmPrefs(selectedVmId);
          render();
          // `key` is in scope, so naming the setting that failed costs nothing and turns a
          // dead end into something the user can act on.
          showToast(`Could not save ${key}: ${err}. Your other settings were saved.`, "error", 6000);
        } finally {
          finishConfigurationSave();
        }
      }
    });
    // Text inputs: also commit on Return key (Mac OS 9 pattern: blur or Return commits)
    if (el.tagName === "INPUT" && (el as HTMLInputElement).type !== "number") {
      el.addEventListener("keydown", (e) => {
        if ((e as KeyboardEvent).key === "Enter") {
          (el as HTMLElement).blur();
        }
      });
    }
  });

  // Keyboard navigation: arrow keys in VM list, Return to boot
  document.querySelectorAll(".vm-row").forEach((el) => {
    el.addEventListener("keydown", (e) => {
      const ke = e as KeyboardEvent;
      const row = el as HTMLElement;
      if (ke.key === "ArrowDown" || ke.key === "ArrowUp") {
        ke.preventDefault();
        const rows = Array.from(document.querySelectorAll(".vm-row"));
        const idx = rows.indexOf(row);
        const next = ke.key === "ArrowDown" ? rows[idx + 1] : rows[idx - 1];
        if (next) {
          (next as HTMLElement).focus();
          (next as HTMLElement).click();
        }
      } else if (ke.key === "Enter") {
        ke.preventDefault();
        const vmId = row.dataset.id;
        if (vmId) triggerVmAction(runningVmIds.has(vmId) ? "show-vm" : "launch", vmId);
      }
    });
  });

  // P1.5: Double-click VM row to boot
  document.querySelectorAll(".vm-row").forEach((el) => {
    el.addEventListener("dblclick", (e) => {
      const row = (e.currentTarget as HTMLElement);
      const vmId = row.dataset.id;
      if (vmId) triggerVmAction(runningVmIds.has(vmId) ? "show-vm" : "launch", vmId);
    });
  });

  // P1.4: Right-click context menu
  document.querySelectorAll(".vm-row").forEach((el) => {
    el.addEventListener("contextmenu", (e) => {
      e.preventDefault();
      const row = el as HTMLElement;
      const vmId = row.dataset.id;
      const vmName = row.dataset.name;
      if (!vmId) return;
      showContextMenu(e as MouseEvent, vmId, vmName || "this Mac");
    });
  });

  // Custom resolution toggle
  const presetSelect = document.getElementById("setting-screen-preset") as HTMLSelectElement | null;
  if (presetSelect) {
    presetSelect.addEventListener("change", () => {
      const customGroup = document.getElementById("custom-res-group");
      if (customGroup) {
        customGroup.style.display = presetSelect.value === "custom" ? "" : "none";
      }
    });
  }

  // Custom reported CPU speed toggle
  const cpuClockPresetSelect = document.getElementById("setting-cpuclock-preset") as HTMLSelectElement | null;
  if (cpuClockPresetSelect) {
    cpuClockPresetSelect.addEventListener("change", () => {
      const customGroup = document.getElementById("custom-cpuclock-group");
      if (customGroup) {
        const showCustom = cpuClockPresetSelect.value === "custom";
        customGroup.style.display = showCustom ? "" : "none";
        if (showCustom) {
          (document.getElementById("setting-cpuclock-mhz") as HTMLInputElement | null)?.focus();
        }
      }
    });
  }

  const cpuSpeedSlider = document.getElementById("setting-cpuspeed") as HTMLInputElement | null;
  if (cpuSpeedSlider) {
    cpuSpeedSlider.addEventListener("input", () => {
      const label = document.getElementById("cpuspeed-value-label");
      if (label) label.textContent = cpuSpeedLabel(normalizeCpuSpeedPct(cpuSpeedSlider.value));
    });
  }

  const matchDeviceBtn = document.getElementById("btn-match-device-res");
  const screenWidthInput = document.getElementById("setting-screen-w") as HTMLInputElement | null;
  const screenHeightInput = document.getElementById("setting-screen-h") as HTMLInputElement | null;
  if (matchDeviceBtn && screenWidthInput && screenHeightInput) {
    bindMatchDeviceDisplay(matchDeviceBtn, screenWidthInput, screenHeightInput, window.screen);
  }
}

function getDebugEnvVars(vmId: string): Record<string, string> {
  const cached = debugEnvVarsByVm.get(vmId);
  if (cached) return cached;
  const parsed = readStoredDebugEnvRecord(vmId);
  if (!parsed) return {};
  // #2503: the Virtual Memory pair is NOT returned. The Mac's manifest owns that setting now
  // and the backend derives the pair from it at launch; a pair still sitting in this store is
  // legacy data waiting for migrateLegacyGuestVmStore(), never a launch input.
  const safe = filterDebugEnvVars(parsed);
  debugEnvVarsByVm.set(vmId, safe);
  return safe;
}

function saveDebugEnvVars(vmId: string, values: Record<string, string>) {
  const safe = writeDebugEnvVars(vmId, values);
  debugEnvVarsByVm.set(vmId, safe);
  void emit(VM_DEBUG_ENV_UPDATED_EVENT, { id: vmId, values: safe });
}

function applyDebugEnvUpdate(payload: DebugEnvUpdatedPayload | null | undefined): boolean {
  if (!payload?.id || !payload.values) return false;
  const next = filterDebugEnvVars(payload.values);
  const prev = debugEnvVarsByVm.get(payload.id);
  const changed = prev === undefined || JSON.stringify(prev) !== JSON.stringify(next);
  debugEnvVarsByVm.set(payload.id, next);
  return changed;
}

/**
 * #2503: move a Virtual Memory pair left in the old per-Mac webview store into each Mac's
 * manifest, once. The plan (and why it is idempotent) is planLegacyGuestVmMigration(). The store
 * is cleared only after the manifest write succeeds, so a failed write (for example the Mac is
 * running and the backend refuses the change) leaves the data for the next load to retry.
 * Returns whether any manifest changed, so the caller can re-read the library.
 */
async function migrateLegacyGuestVmStore(profiles: VmProfile[]): Promise<boolean> {
  let changed = false;
  for (const vm of profiles) {
    const stored = readStoredDebugEnvRecord(vm.id);
    const plan = planLegacyGuestVmMigration(stored, vm);
    if (plan === "none" || !stored) continue;
    if (plan === "set-on-then-clear") {
      try {
        await invoke("update_vm_setting", { id: vm.id, key: "guest_virtual_memory", value: "on" });
        changed = true;
      } catch {
        continue;
      }
    }
    try {
      localStorage.setItem(debugEnvStorageKey(vm.id), JSON.stringify(withoutGuestVmPair(stored)));
    } catch {
      // Harmless if it stays: the launcher scrubs the pair and the next load plans "clear".
    }
  }
  return changed;
}

function captureDebugEnvVars(vmId = selectedVmId) {
  if (!vmId) return;
  const next = { ...getDebugEnvVars(vmId) };
  for (const envKey of DEBUG_ENV_KEYS) {
    const el = document.getElementById(`debug-${envKey}`) as HTMLInputElement | HTMLSelectElement | null;
    if (el && el.value) {
      next[envKey] = el.value;
    } else if (el) {
      delete next[envKey];
    }
  }
  // The Virtual Memory pair is not captured here: the Mac's manifest owns it (#2503) and
  // applyGuestVmSetting() saves it from Overview or Mac Memory.
  saveDebugEnvVars(vmId, next);
}

async function applyMachineTypeSetting(select: HTMLSelectElement, vmId: string) {
  const vm = vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const value = select.value;
  pendingConfigurationSaveCount++;
  try {
    await invoke("update_vm_setting", { id: vmId, key: "machine_type", value });
    vms = await loadVms();
    await refreshMachineTypeStatus(vmId, false);
    await emit("vm-updated", { id: vmId });
    showToast(runningVmIds.has(vmId) ? "Saved (applies on next start)" : "Saved", "success", 2000);
  } catch (err) {
    showToast(`Could not save Machine type: ${err}`, "error", 6000);
  } finally { finishConfigurationSave(); }
  render();
}

/**
 * Advanced → System architecture (#2871). Saves to the Mac's manifest through update_vm_setting
 * (the backend refuses it while the Mac runs, and refuses New Classic for an ineligible Mac);
 * choosing New Classic asks first. Re-renders either way so a declined or refused change puts
 * the previous choice back.
 */
async function applySystemArchitectureSetting(select: HTMLSelectElement, vmId: string) {
  const vm = vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const requested = select.value as SystemArchitecture;
  const value = await resolveSystemArchitectureChange(currentSystemArchitecture(vm), requested, () => askConfirm({
    id: "new-classic-confirm",
    title: NEW_CLASSIC_WARNING.title,
    body: `<p>${escapeHtml(NEW_CLASSIC_WARNING.body)}</p>`,
    confirmLabel: NEW_CLASSIC_WARNING.confirmLabel,
    cancelLabel: NEW_CLASSIC_WARNING.cancelLabel,
    destructive: true,
    opener: select,
    busy: () => null,
  }));
  if (value) {
    pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "system_architecture", value });
      vms = await loadVms();
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not save System architecture: ${err}`, "error", 6000);
    } finally { finishConfigurationSave(); }
  }
  render();
}

/**
 * The Virtual Memory select (Overview and Mac Memory). Saves to the Mac's manifest through the
 * same command as every other per-Mac setting (the backend refuses it while the Mac runs). #3451
 * removed the "extremely experimental" confirmation: every choice saves directly.
 */
async function applyGuestVmSetting(select: HTMLSelectElement, vmId: string) {
  const vm = vms.find((candidate) => candidate.id === vmId);
  const value = resolveGuestVmChange(vm ? guestVmChoice(vm) : "auto", select.value);
  if (value) {
    pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "guest_virtual_memory", value });
      vms = await loadVms();
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not save Virtual Memory: ${err}`, "error", 6000);
    } finally { finishConfigurationSave(); }
  }
  // Re-render either way: a refused save must put the select back.
  render();
}

/**
 * #2681: Overview's Remember PRAM settings select. Each change says what it does before it is
 * saved; the backend refuses while the Mac runs and never deletes a saved PRAM store.
 */
async function applyNativeNvramSetting(select: HTMLSelectElement, vmId: string) {
  const requested = select.value === "on" ? "on" : "off";
  const vm = vms.find((candidate) => candidate.id === vmId);
  const confirm = vm ? nativeNvramConfirmFor(nativeNvramSettingState(vm), requested) : null;
  if (confirm && await askConfirm({
    id: "native-nvram-confirm",
    title: confirm.title,
    body: `<p>${escapeHtml(confirm.body)}</p>`,
    confirmLabel: confirm.confirmLabel,
    cancelLabel: NATIVE_NVRAM_CONFIRM.cancelLabel,
    opener: select,
    busy: () => null,
  })) {
    pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "native_nvram", value: requested });
      vms = await loadVms();
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not change Remember PRAM settings: ${err}`, "error", 8000);
    } finally { finishConfigurationSave(); }
  }
  // Re-render either way: a cancelled confirmation or a refused save puts the select back.
  render();
}

async function handleAction(e: Event) {
  const target = (e.target as HTMLElement).closest("[data-action]") as HTMLElement;
  if (!target) return;

  const action = target.dataset.action;
  const id = target.dataset.id;

  const tracksSave = isSettingsWindow && action !== "back-to-library";
  if (tracksSave) pendingConfigurationSaveCount++;
  try {
  switch (action) {
    case "reset-native-nvram": {
      if (!id || !await askConfirm({
        id: "native-nvram-reset-confirm",
        destructive: true,
        title: NATIVE_NVRAM_RESET_CONFIRM.title,
        body: `<p>${escapeHtml(NATIVE_NVRAM_RESET_CONFIRM.body)}</p><p>${escapeHtml(NATIVE_NVRAM_RESET_CONFIRM.diskNote)}</p>`,
        confirmLabel: NATIVE_NVRAM_RESET_CONFIRM.confirmLabel,
        cancelLabel: NATIVE_NVRAM_RESET_CONFIRM.cancelLabel,
        opener: target,
        busy: () => storageBusy,
      })) break;
      try {
        await withStorageBusy(id, "Resetting PRAM", () => invoke("reset_native_nvram", { id }));
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("PRAM reset. Previous settings are archived. Mac OS may reapply appearance from the disk.", "success", 8000);
      } catch (err) {
        showToast(`Could not reset PRAM: ${err}`, "error", 12000);
      }
      render();
      break;
    }

    case "browse-startup-chimes":
      try {
        // Open an exact fixed URL through Tauri's scoped shell permission.  Letting
        // page content supply this value would turn a helpful resource link into a
        // general URL launcher with a much larger trust boundary.
        await openExternal("https://galaxy4productions.com/resources/?dir=audio/The%20Ultimate%20OS%20Sound%20Collection/Mac%20OS");
      } catch (err) {
        showToast(`Could not open the startup-sound archive: ${String(err)}`, "error", 7000);
      }
      break;

    case "watch-startup-chime-history":
      try {
        // Keep historical context separate from the sample-source link: watching
        // a comparison does not imply that its audio is licensed for download or
        // redistribution, and the UI should never blur those two permissions.
        await openExternal("https://www.youtube.com/watch?v=eMe9C4W8fVM");
      } catch (err) {
        showToast(`Could not open the startup-chime history: ${String(err)}`, "error", 7000);
      }
      break;

    case "read-startup-chime-history":
      try {
        // Link to the sound designer's own account rather than paraphrasing a
        // third-party retelling; this is historical context, not sample permission.
        await openExternal("https://reekes.net/sosumi-story-mac-startup-sound/");
      } catch (err) {
        showToast(`Could not open the startup-chime story: ${String(err)}`, "error", 7000);
      }
      break;

    case "use-default-startup-sound": {
      const vmId = id || selectedVmId;
      if (!vmId) break;
      try {
        await invoke("use_default_startup_sound", { id: vmId });
        vms = await loadVms();
        showToast("Using the SheepStation startup chime", "success", 2500);
        render();
      } catch (err) {
        showToast(`Could not restore the SheepStation chime: ${String(err)}`, "error", 7000);
      }
      break;
    }

    case "choose-startup-sound": {
      const vmId = id || selectedVmId;
      if (!vmId) break;
      const path = await pickFile("Choose a Startup Chime", [
        { name: "WAV or AIFF Audio", extensions: ["wav", "wave", "aif", "aiff", "aifc"] },
      ]);
      if (path) {
        try {
          await invoke("set_startup_sound", { id: vmId, path });
          vms = await loadVms();
          showToast("Startup chime copied into this Mac", "success", 3000);
          render();
        } catch (err) {
          showToast(`Could not set startup chime: ${String(err)}`, "error", 7000);
        }
      }
      break;
    }

    case "clear-startup-sound": {
      const vmId = id || selectedVmId;
      if (!vmId) break;
      try {
        await invoke("set_startup_sound", { id: vmId, path: null });
        vms = await loadVms();
        showToast("Startup chime disabled for this Mac", "success", 2500);
        render();
      } catch (err) {
        showToast(`Could not remove startup chime: ${String(err)}`, "error", 7000);
      }
      break;
    }

    case "select-vm":
      if (id && id !== selectedVmId) {
        captureDebugEnvVars();
        selectedVmId = id;
        await loadVmPrefs(id);
        void refreshSnapshotsForVm(id);
        if (runningVmIds.has(id)) {
          void refreshWritableVolumes(id);
        }
        render();
      }
      break;

    case "vm-actions":
      if (id) {
        const rect = target.getBoundingClientRect();
        showVmActionsMenu(rect.right, rect.bottom + 4, id, target.dataset.name || "this Mac", false, true, target);
      }
      break;

    case "open-runs": {
      // #2207: one host-wide window; focus it if it is already open.
      try {
        const existing = await WebviewWindow.getByLabel("runs");
        if (existing) {
          await existing.setFocus();
          break;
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
        // Creation fails asynchronously; the catch below never sees it.
        runsWin.once("tauri://error", (event) => {
          showToast(`Failed to open Runs: ${String(event.payload)}`, "error");
        });
      } catch (err) {
        showToast(`Failed to open Runs: ${err}`, "error");
      }
      break;
    }

    case "open-inspector":
      if (id) {
        const slug = id.replace(/[^a-zA-Z0-9_-]/g, "-");
        const label = `inspector-${slug}-${shortLabelHash(id)}`;
        try {
          const existing = await WebviewWindow.getByLabel(label);
          if (existing) {
            await existing.unminimize().catch(() => {});
            await existing.show().catch(() => {});
            await existing.setFocus();
            break;
          }
        } catch { /* doesn't exist yet */ }

        const vmName = vms.find(v => v.id === id)?.name || "this Mac";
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
            showToast(`Failed to open Inspector: ${String(event.payload)}`, "error");
          });
        } catch (err) {
          showToast(`Failed to open Inspector: ${err}`, "error");
        }
      }
      break;

    case "show-recovery-mac":
      if (id) await selectLibraryMacWithoutBoot(id);
      break;

    case "clear-library-filter":
      libraryQuery = "";
      libraryTargetFilter = "all";
      render();
      break;

    case "bug-report":
      if (!id) {
        showToast("Select a Mac first to create a bug report.", "info", 4000);
        break;
      }
      if (id) {
        showToast("Generating bug report...", "info", 3000);
        try {
          // Capture UI screenshot from the web layer
          let uiScreenshot: string | null = null;
          try {
            const canvas = await html2canvas(document.getElementById("app")!, {
              scale: 1,
              useCORS: true,
              logging: false,
            });
            uiScreenshot = canvas.toDataURL("image/png");
          } catch {
            // html2canvas may fail in some contexts — proceed without
          }

          const zipPath = (await invoke("generate_bug_report", {
            id,
            uiScreenshotB64: uiScreenshot,
          })) as string;

          showToast(`Bug report saved to ${zipPath}`, "success", 10000);
        } catch (err) {
          showToast(`Failed to generate report: ${err}`, "error");
        }
      }
      break;

    case "show-acknowledgements":
      await showAcknowledgementsModal();
      break;

    case "show-help":
      await showHelpWindow();
      break;

    case "clear-quarantine":
      try {
        const msg = await invoke("clear_quarantine") as string;
        quarantineDetected = false;
        showToast(msg, "success");
        render();
      } catch (err) {
        showToast(
          `Could not clear the quarantine flag: ${err}\n\n` +
            "You can also clear it yourself in Terminal with: xattr -d com.apple.quarantine <path>",
          "error",
          9000,
        );
      }
      break;

    case "choose-emulator": {
      const path = await pickFile("Choose SheepShaver Binary");
      if (path) {
        try {
          const status = await invoke("set_emulator_binary_path", { path }) as EmulatorStatus;
          emulatorUnavailable = false;
          engineStatus = status;
          quarantineDetected = await invoke("check_quarantine") as boolean;
          // #2529: an unidentified build is accepted (warn, never refuse), but the user hears
          // why it may fail now, at the moment of choosing, rather than at a later boot.
          const warning = engineWarning(status);
          if (warning) showToast(`Using SheepShaver at ${status.path}. ${warning}`, "info", 15000);
          else showToast(`Using SheepShaver at ${status.path}`, "success", 10000);
          if (currentView === "wizard" && wizardState.machineTarget === "newworld") {
            await refreshNewWorldSupport();
          } else if (currentView === "app-settings") {
            // The Settings window renders from its own cached engine status; re-read it so the
            // path, source and "Use Built-in Engine" offer reflect the choice just made.
            await refreshAppSettings();
          } else {
            errorBanner = errorBannerVmId ? "SheepShaver is ready. Retry Start." : null;
            pendingFocusSelector = errorBannerVmId ? "#launch-recovery" : "";
            render();
          }
        } catch (err) {
          emulatorUnavailable = true;
          if (currentView === "wizard" && wizardState.machineTarget === "newworld") {
            wizardState.targetReady = false;
            wizardState.targetDetail = String(err);
            pendingFocusSelector = "#wizard-step-title";
          } else {
            errorBanner = String(err);
            pendingFocusSelector = "#launch-recovery";
          }
          render();
        }
      }
      break;
    }

    case "use-bundled-emulator": {
      // #2529: undo a Choose SheepShaver… override and go back to the engine inside the app.
      try {
        const status = await invoke("use_bundled_emulator") as EmulatorStatus;
        emulatorUnavailable = !status.found;
        engineStatus = status;
        quarantineDetected = status.found ? await invoke("check_quarantine") as boolean : false;
        showToast(status.detail, status.found ? "success" : "error", 8000);
      } catch (err) {
        showToast(`Could not switch to the built-in engine: ${err}`, "error", 9000);
      }
      if (currentView === "app-settings") await refreshAppSettings();
      else render();
      break;
    }

    case "reload-library": {
      // Re-read rather than reload the window: the backend caches the failure, and a fresh
      // list_vms is what clears it once the user has repaired the file.
      vms = await loadVms();
      if (libraryLoadError) showToast("Your Macs still could not be read", "error", 6000);
      else showToast("Library loaded", "success");
      render();
      return;
    }

    case "settings-help": {
      const help = settingsHelpContent(target.dataset.help || "");
      if (!help) break;
      await openModal<void>({
        id: "settings-help-modal", title: help.title, body: help.body,
        panelClass: "settings-help-panel", opener: target, cancelValue: undefined,
        // Reading help cannot alter the guest or an in-progress storage task.
        busy: () => null,
        wire: (shell) => {
          const body = shell.query<HTMLElement>(".modal-panel__body");
          body?.setAttribute("tabindex", "0");
          return body;
        },
      });
      break;
    }

    case "device-menu": {
      const kind = target.dataset.device as DeviceKind | undefined;
      if (kind && id) showDeviceMenu(kind, id, target);
      break;
    }

    case "rename": {
      const renameVm = vms.find((vm) => vm.id === id);
      if (!renameVm) break;
      const proposed = await showRenameModal(renameVm, target);
      if (proposed === null) break;
      const outcome = renameOutcome(renameVm.name, proposed);
      if (outcome.action !== "rename") break;
      const name = outcome.name;
      try {
        await invoke("update_vm_setting", { id, key: "name", value: name });
        vms = await loadVms();
        showToast("Renamed", "success", 2500);
        render();
      } catch (err) {
        showToast(`Could not rename this Mac: ${err}`, "error", 6000);
      }
      break;
    }

    case "reveal-staged-cache":
      await invoke("reveal_staged_cache").catch((err) =>
        showToast(`Could not open that folder: ${String(err)}`, "error", 6000));
      break;

    case "unclassic": {
      if (
        (currentView !== "app-settings" && currentView !== "settings")
        || target.getAttribute("aria-disabled") === "true"
        || (target as HTMLButtonElement).disabled
      ) break;
      if (e instanceof MouseEvent && e.detail > 1) break;
      const operation = unclassicActions.find((name) => name === target.dataset.unclassic);
      if (!operation) break;
      if (operation === "remove") {
        if (unclassic.view.status?.activeUnclassicMac) break;
        const confirmed = await askConfirm({
          id: "remove-unclassic-modal",
          title: "Remove UnClassic Linux Runtime?",
          body: `
            <p>SheepStation moves the runtime and saved Linux files into an UnClassic Recovery folder beside the runtime location. Your Mac startup disks and shortcuts stay in place.</p>
            <p class="ss-text-muted">The recovery folder still uses disk space. Reinstalling starts with a fresh Linux disk. It won’t restore your old files automatically.</p>`,
          confirmLabel: "Remove Runtime",
          destructive: true,
          opener: target,
          busy: () => storageBusy,
        });
        if (!confirmed) break;
      }
      await unclassic.run(operation);
      break;
    }

    case "clear-staged-cache": {
      const cache = appSettingsCache;
      if (!cache) break;
      const freeable = cache.entries - cache.inUse;
      const confirmed = await openModal<boolean>({
        id: "clear-cache-modal",
        title: "Empty downloaded software?",
        cancelValue: false,
        opener: target,
        busy: () => storageBusy,
        body: `
          <p>This deletes ${freeable} prepared item${freeable === 1 ? "" : "s"}, freeing about
            ${escapeHtml(formatCacheSize(cache.bytes))}.</p>
          ${cache.inUse > 0
            ? `<p class="ss-text-muted">${cache.inUse} item${cache.inUse === 1 ? " is" : "s are"}
               in a Mac's drive right now and will be kept.</p>`
            : ""}
          <p class="ss-text-muted">Nothing is lost for good -- anything you use again is
            downloaded and prepared again.</p>
          <div class="modal-panel__actions">
            <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
            <button class="btn btn-primary" data-modal="clear">Empty</button>
          </div>`,
        wire: (shell) => wireModalChoice(shell, "clear", true),
      });
      if (!confirmed) break;
      appSettingsClearing = true;
      render();
      try {
        appSettingsCache = await invoke<StagedCacheStatus>("clear_staged_cache");
        showToast("Emptied.", "success", 2500);
      } catch (err) {
        showToast(`Could not empty that folder: ${err}`, "error", 6000);
      } finally {
        appSettingsClearing = false;
        render();
      }
      break;
    }

    case "open-app-settings":
      await openAppSettingsWindow();
      break;

    case "reveal-library": {
      await invoke("reveal_vm_library").catch((err) =>
        showToast(`Could not open the folder holding your Macs: ${String(err)}`, "error", 6000),
      );
      return;
    }

    case "import-prefs": {
      const path = await pickFile("Create a Mac from SheepShaver Settings");
      if (path) {
        try {
          const name = path.split("/").pop()?.replace("_prefs", "").replace(".", " ") || "Imported Mac";
          await invoke("import_from_prefs", { prefsPath: path, name: `Imported: ${name}` });
          vms = await loadVms();
          showToast("Mac imported from prefs file", "success");
          render();
        } catch (err) {
          showToast(explainedErrorText("Import failed.", explainImportSettingsError(err)), "error");
        }
      }
      break;
    }

    case "wizard":
      if (!isAssistantWindow) { await openSetupAssistant(); break; }
      // File > New Mac must focus the in-progress assistant, never reset its choices.
      if (assistantInitialized) { await getCurrentWindow().setFocus(); break; }
      assistantInitialized = true;
      currentView = "wizard";
      wizardStep = 0;
      wizardBusy = false;
      wizardError = "";
      wizardState = {
        kit: await invoke<Kit>("unclassic_availability").catch(() => "absent" as const),
        installUnclassic: true,
        machineTarget: "",
        targetReady: null,
        targetDetail: "",
        mediaReady: null,
        mediaDetail: "",
        preformatReady: null,
        systemDiskGiB: DEFAULT_SYSTEM_DISK_GIB,
        systemDiskSizeError: "",
        importPlan: null,
        romPath: "",
        romOverride: false,
        romStatus: "",
        romName: "",
        diskPath: "",
        diskMode: "create",
        diskSizeGb: 2,
        cdPath: "",
        targetDiskMode: "none",
        targetDiskPath: "",
        targetDiskSizeGb: 2,
        vmName: "My Mac",
        ramMb: 256,
        screen: "win/800/600",
        osTarget: "",
        advancedTargetsOpen: false,
        nativeNvram: true,
      };
      // #2530: open with Mac OS 9.2.2 already chosen and its support check running, so a
      // newcomer's first action can be Next. Advanced (Old World) is unchanged, one click away.
      // cancelWizard's progress test ignores the ROM path this check records, so Escape on an
      // untouched wizard still leaves without asking.
      await selectWizardTarget(DEFAULT_WIZARD_TARGET);
      break;

    case "target-system": {
      await selectWizardTarget(target.dataset.target as "oldworld" | "newworld");
      break;
    }

    case "wizard-cancel":
      await cancelWizard();
      break;

    case "wizard-next": {
      if (wizardBusy) break;
      const name = document.getElementById("vm-name") as HTMLInputElement | null;
      const ram = document.getElementById("ram-select") as HTMLSelectElement | null;
      if (name) wizardState.vmName = name.value.trim();
      if (ram) wizardState.ramMb = Number(ram.value);
      if (wizardStep === 4 && !wizardState.vmName) break;
      const next = setupStepMove(wizardState.machineTarget === "oldworld", wizardStep, 1, offersUnclassic(wizardState));
      if (next !== null) { wizardStep = next; wizardError = ""; focusWizardHeading = true; render(); }
      break;
    }
    case "wizard-goto": {
      const step = Number(target.dataset.step);
      if (!wizardBusy && setupCanRevisit(wizardState.machineTarget === "oldworld", wizardStep, step, offersUnclassic(wizardState))) {
        wizardStep = step; wizardError = ""; focusWizardHeading = true; render();
      }
      break;
    }
    case "wizard-back": {
      if (wizardBusy) break;
      const name = document.getElementById("vm-name") as HTMLInputElement | null;
      if (name) wizardState.vmName = name.value;
      const previous = setupStepMove(wizardState.machineTarget === "oldworld", wizardStep, -1, offersUnclassic(wizardState));
      if (previous !== null) { wizardStep = previous; wizardError = ""; focusWizardHeading = true; render(); }
      break;
    }

    case "pick-rom-override": {
      const path = await pickFile("Select a New World ROM", [
        { name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] },
      ]);
      if (path) {
        wizardState.romPath = path;
        wizardState.romOverride = true;
        wizardState.mediaReady = null;
        wizardState.importPlan = null;
        // Size/name inspection is informative. The media preflight below binds the exact
        // supported identity and refuses unsupported overrides before enabling creation.
        wizardState.romStatus = "";
        wizardState.romName = "";
        render();
        try {
          const info = (await invoke("verify_rom", { path })) as RomInfo;
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = info.status as typeof wizardState.romStatus;
          wizardState.romName = info.name;
        } catch (err) {
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = "error";
          showToast(`Could not read that ROM: ${err}`, "error");
        }
        await revalidateWizardBootMedia();
        render();
      }
      break;
    }

    case "clear-rom-override": {
      wizardState.romOverride = false;
      wizardState.romPath = "";
      await revalidateWizardBootMedia();
      render();
      break;
    }

    case "pick-rom": {
      const path = await pickFile("Select ROM File", [{ name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] }]);
      if (path) {
        wizardState.romPath = path;
        try {
          const info = (await invoke("verify_rom", { path })) as RomInfo;
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = info.status as "" | "verified" | "accepted" | "error";
          wizardState.romName = info.name;
        } catch {
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = "accepted";
        }
        render();
      }
      break;
    }

    case "force-accept-rom":
      wizardState.romStatus = "accepted";
      render();
      break;

    case "pick-disk": {
      const newWorld = wizardState.machineTarget === "newworld";
      const path = await pickFile(newWorld ? "Select New World Boot Media" : "Select Disk Image", [
        {
          name: newWorld ? "Classic Mac Boot Media" : "Disk Images",
          extensions: newWorld
            ? ["iso", "toast", "cdr", "dmg"]
            : ["dsk", "img", "hfv", "image"],
        },
      ]);
      if (path) {
        wizardState.diskPath = path;
        if (wizardState.machineTarget === "newworld") {
          await validateNewWorldMedia(path);
        } else {
          render();
        }
      }
      break;
    }

    case "pick-cd": {
      const path = await pickFile("Select CD Image", [
        { name: "CD Images", extensions: ["iso", "toast", "cdr", "dmg"] },
      ]);
      if (path) {
        wizardState.cdPath = path;
        render();
      }
      break;
    }

    case "disk-mode":
      wizardState.diskMode = target.dataset.mode as "create" | "existing";
      render();
      break;

    case "disk-size":
      wizardState.diskSizeGb = parseFloat(target.dataset.size || "2");
      render();
      break;

    case "target-disk-mode":
      wizardState.targetDiskMode = target.dataset.mode as "none" | "create" | "existing";
      wizardState.mediaReady = null;
      wizardState.mediaDetail = "";
      wizardState.importPlan = null;
      if (wizardState.targetDiskMode === "create" && wizardState.diskPath) {
        void validateNewWorldMedia(wizardState.diskPath);
      } else if (wizardState.targetDiskMode === "existing" && wizardState.targetDiskPath) {
        void validateNewWorldSystemDisk(wizardState.targetDiskPath);
      }
      render();
      break;

    case "pick-target-disk": {
      const path = await pickFile("Select Target Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "img", "hfv", "image"] },
      ]);
      if (path) {
        wizardState.targetDiskPath = path;
        if (wizardState.machineTarget === "newworld") {
          await validateNewWorldSystemDisk(path);
        } else {
          render();
        }
      }
      break;
    }

    case "wizard-create-only": {
      if (wizardBusy) break;
      if (!await confirmNewWorldImport()) break;
      const nameInput2 = document.getElementById("vm-name") as HTMLInputElement;
      const ramSelect2 = document.getElementById("ram-select") as HTMLSelectElement;
      if (nameInput2) wizardState.vmName = nameInput2.value;
      if (ramSelect2) wizardState.ramMb = parseInt(ramSelect2.value);

      wizardBusy = true;
      wizardError = "";
      pendingFocusSelector = "#wizard-create-status";
      render();
      try {
        const created = await invoke<VmProfile>("create_vm", {
          request: {
            name: wizardState.vmName,
            romPath: wizardState.romPath, osTarget: wizardState.osTarget,
            romOverride: wizardState.romOverride ? wizardState.romPath : "",
            machineTarget: wizardState.machineTarget,
            ramMb: wizardState.ramMb,
            diskMode: wizardState.diskMode,
            diskSizeGb: wizardState.diskSizeGb,
            diskPath: wizardState.diskPath,
            cdPath: wizardState.cdPath,
            screen: wizardState.screen,
            targetDiskMode: wizardState.targetDiskMode,
            targetDiskSizeGb: wizardState.targetDiskSizeGb,
            targetDiskPath: wizardState.targetDiskPath,
            storageTopology: wizardState.machineTarget === "newworld" ? "native-separate-v1" : "",
            confirmedFullCopy: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "existing",
            systemDiskGib: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "create" ? wizardState.systemDiskGiB : null,
            installUnclassic: wantsUnclassic(wizardState),
            nativeNvram: nativeNvramRequestValue(wizardState, wizardState.nativeNvram),
          },
        });
        vms = await loadVms();
        wizardBusy = false;
        await finishSetupAssistant(created.id);
      } catch (err) {
        console.error("Failed to create this Mac:", err);
        wizardBusy = false;
        wizardError = String(err);
        pendingFocusSelector = "#wizard-error";
        render();
      }
      break;
    }

    case "wizard-create": {
      if (wizardBusy) break;
      if (!await confirmNewWorldImport()) break;
      const nameInput = document.getElementById("vm-name") as HTMLInputElement;
      const ramSelect = document.getElementById("ram-select") as HTMLSelectElement;
      if (nameInput) wizardState.vmName = nameInput.value;
      if (ramSelect) wizardState.ramMb = parseInt(ramSelect.value);

      wizardBusy = true;
      wizardError = "";
      pendingFocusSelector = "#wizard-create-status";
      render();
      try {
        const vm = (await invoke("create_vm", {
          request: {
            name: wizardState.vmName,
            romPath: wizardState.romPath, osTarget: wizardState.osTarget,
            romOverride: wizardState.romOverride ? wizardState.romPath : "",
            machineTarget: wizardState.machineTarget,
            ramMb: wizardState.ramMb,
            diskMode: wizardState.diskMode,
            diskSizeGb: wizardState.diskSizeGb,
            diskPath: wizardState.diskPath,
            cdPath: wizardState.cdPath,
            screen: wizardState.screen,
            targetDiskMode: wizardState.targetDiskMode,
            targetDiskSizeGb: wizardState.targetDiskSizeGb,
            targetDiskPath: wizardState.targetDiskPath,
            storageTopology: wizardState.machineTarget === "newworld" ? "native-separate-v1" : "",
            confirmedFullCopy: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "existing",
            systemDiskGib: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "create" ? wizardState.systemDiskGiB : null,
            installUnclassic: wantsUnclassic(wizardState),
            nativeNvram: nativeNvramRequestValue(wizardState, wizardState.nativeNvram),
          },
        })) as VmProfile;
        vms = await loadVms();

        try {
          await invoke("launch_vm", { id: vm.id, envVars: null });
          vms = await loadVms();
          await emit("vm-updated", { id: vm.id });
          runningVmIds.add(vm.id);
          await refreshLaunchTimes();
          void refreshGuestToolsStatus(vm.id, false);
          void syncSdl3ChromeForVm(vm.id, true);
          await openConsoleWindow(vm.id);
          errorBanner = null;
          errorBannerVmId = null;
        } catch (err) {
          console.error("Created the Mac but failed to launch:", err);
          selectedVmId = vm.id;
          emulatorUnavailable = String(err).includes("SheepShaver binary");
          const explained = explainStartError(err);
          errorBanner = startErrorBanner("The Mac was created, but it could not start.", explained);
          errorBannerVmId = vm.id;
          pendingFocusSelector = "#launch-recovery";
          // This path always lands in the Library (below), where the banner holds the exact message.
          showToast(startErrorDialog("Mac created, but start failed.", explained, false), "error", 15000);
        }

        wizardBusy = false;
        await finishSetupAssistant(vm.id);
      } catch (err) {
        console.error("Failed to create this Mac:", err);
        wizardBusy = false;
        wizardError = String(err);
        pendingFocusSelector = "#wizard-error";
        render();
      }
      break;
    }

    case "settings":
      if (id) await openMacSettings(id);
      break;

    case "show-vm":
      if (id) {
        await openConsoleWindow(id);
      }
      break;

    case "hide-guest-window":
      if (id) {
        try {
          await invoke("hide_vm_window", { id });
        } catch (err) {
          showToast(String(err), "error", 5000);
        }
      }
      break;

    case "show-guest-window":
      if (id) {
        try {
          await invoke("show_vm_window", { id });
        } catch (err) {
          showToast(String(err), "error", 5000);
        }
      }
      break;

    case "release-pointer":
      if (id) {
        try {
          await invoke("rpc_set_mouse_grab", { id, enabled: false });
          sdl3MouseGrabbedByVm.set(id, false);
          sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          render();
          showToast("Guest input released", "success");
        } catch (err) {
          showToast(`Could not release the pointer: ${err}`, "error", 8000);
        }
      }
      break;

    case "console-power": {
      const powerVm = vms.find((vm) => vm.id === id);
      if (!powerVm) break;
      const decision = await showConsolePowerDecision(powerVm, target);
      if (decision === "cancel") break;
      if (decision === "sleep" || decision === "wake") {
        await setMacSleep(powerVm.id, decision === "sleep");
        break;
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
          busy: () => storageBusy,
          body: `
            <p>This immediately terminates the emulator. Anything the guest has not already
              saved <strong>will be lost</strong>.</p>`,
        })) {
          await invoke("force_stop_vm", { id });
          showToast("Force-stopping the emulator with dump-safe cleanup…", "info", 5000);
        }
      } catch (err) {
        showToast(`Could not apply the power action: ${String(err)}`, "error", 8000);
      }
      break;
    }

    case "toggle-sdl3-fullscreen":
      if (id) {
        const nextWant = !(sdl3FullscreenByVm.get(id) ?? false);
        try {
          if (nextWant) await captureSdl3WindowFrame(id);
          await invoke("set_vm_fullscreen", { id, want: nextWant });
          sdl3FullscreenByVm.set(id, nextWant);
          const prevState = loadConsoleWindowState(id);
          if (prevState) {
            saveConsoleWindowState(id, { ...prevState, fullscreen: nextWant });
          } else {
            await captureSdl3WindowFrame(id);
          }
          void syncSdl3ChromeForVm(id);
          render();
        } catch (err) {
          showToast(`Could not change full screen: ${err}`, "error", 8000);
        }
      }
      break;

    case "toggle-sdl3-seamless":
      if (id) {
        try {
          let current = sdl3SeamlessByVm.get(id);
          if (current === undefined) {
            current = await invoke<boolean>("get_vm_seamless", { id }).catch(() => false);
          }
          const nextWant = !current;
          const active = await invoke<boolean>("set_vm_seamless", { id, want: nextWant });
          sdl3SeamlessByVm.set(id, active);
          if (active) sdl3FullscreenByVm.set(id, false);
          void syncSdl3ChromeForVm(id);
          render();
        } catch (err) {
          showToast(`Could not change seamless mode: ${err}`, "error", 8000);
        }
      }
      break;

    case "disconnect-sdl3-mic":
      if (id) {
        try {
          const cur = mediaCaptureByVm.get(id);
          const vm = vms.find((candidate) => candidate.id === id);
          const status = await invoke<MediaCaptureStatus>("set_vm_media_capture", {
            id,
            micEnabled: false,
            micDevice: cur?.mic_device ?? vm?.microphone_device ?? null,
            cameraEnabled: cur?.camera_enabled ?? Boolean(vm?.camera_enabled),
            cameraDevice: cur?.camera_device ?? vm?.camera_device ?? null,
          });
          mediaCaptureByVm.set(id, status);
          showToast("Microphone disconnected for this session.", "info", 3000);
          render();
        } catch (err) {
          showToast(`Could not disconnect microphone: ${err}`, "error", 6000);
        }
      }
      break;

    case "disconnect-sdl3-camera":
      if (id) {
        try {
          const cur = mediaCaptureByVm.get(id);
          const vm = vms.find((candidate) => candidate.id === id);
          const status = await invoke<MediaCaptureStatus>("set_vm_media_capture", {
            id,
            micEnabled: cur?.mic_enabled ?? Boolean(vm?.microphone_enabled),
            micDevice: cur?.mic_device ?? vm?.microphone_device ?? null,
            cameraEnabled: false,
            cameraDevice: cur?.camera_device ?? vm?.camera_device ?? null,
          });
          mediaCaptureByVm.set(id, status);
          showToast("Camera disconnected for this session.", "info", 3000);
          render();
        } catch (err) {
          showToast(`Could not disconnect camera: ${err}`, "error", 6000);
        }
      }
      break;

    case "request-mic-permission":
      try {
        const perm = await invoke<string>("request_media_permission", { kind: "microphone" });
        await refreshHostMediaDevices(false);
        render();
        if (perm === "authorized") {
          showToast("Microphone access allowed.", "success", 2500);
        } else {
          showToast(`Microphone permission is ${perm}. Open System Settings -> Privacy & Security -> Microphone if denied.`, "info", 5000);
        }
      } catch (err) {
        showToast(`Could not request microphone permission: ${err}`, "error", 6000);
      }
      break;

    case "request-camera-permission":
      try {
        const perm = await invoke<string>("request_media_permission", { kind: "camera" });
        await refreshHostMediaDevices(false);
        render();
        if (perm === "authorized") {
          showToast("Camera access allowed.", "success", 2500);
        } else {
          showToast(`Camera permission is ${perm}. Open System Settings -> Privacy & Security -> Camera if denied.`, "info", 5000);
        }
      } catch (err) {
        showToast(`Could not request camera permission: ${err}`, "error", 6000);
      }
      break;

    case "toggle-sdl3-resolution-lock":
      if (id) {
        const nextLocked = !sdl3ResolutionLocked.has(id);
        if (nextLocked) {
          sdl3ResolutionLocked.add(id);
        } else {
          sdl3ResolutionLocked.delete(id);
        }
        sdl3LastChromeJsonByVm.delete(id);
        void syncSdl3ChromeForVm(id, true);
        showToast(nextLocked ? "Window resolution locked" : "Window resolution unlocked", "info", 2500);
        render();
      }
      break;

    case "toggle-sdl3-pointer-grab":
      if (id) {
        const nextGrab = !(sdl3MouseGrabbedByVm.get(id) ?? false);
        try {
          await invoke("rpc_set_mouse_grab", { id, enabled: nextGrab });
          sdl3MouseGrabbedByVm.set(id, nextGrab);
          sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          render();
        } catch (err) {
          sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          showToast(`Could not change pointer capture: ${String(err)}`, "error", 6000);
        }
      }
      break;

    case "toggle-sdl3-audio":
      if (id) {
        const nextQuiet = !(sdl3HostAudioQuietByVm.get(id) ?? false);
        try {
          await invoke("set_vm_host_audio_quiet", { id, quiet: nextQuiet });
          sdl3HostAudioQuietByVm.set(id, nextQuiet);
          sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          showToast(nextQuiet ? "Host sound muted for this Mac" : "Host sound unmuted", "info", 3000);
          render();
        } catch (err) {
          sdl3LastChromeJsonByVm.delete(id);
          void syncSdl3ChromeForVm(id, true);
          showToast(`Could not change host sound: ${err}`, "error", 8000);
        }
      }
      break;

    case "open-display-settings":
      if (id) await openMacSettings(id, "display");
      break;

    case "capture-sdl3-screenshot":
      if (id) {
        try {
          const src = await invoke<string>("capture_vm_console_screenshot", { id });
          if (src) vmScreenshots.set(id, src);
          render();
          showToast("Screenshot captured from Mac display", "success", 3000);
        } catch (err) {
          showToast(`Could not capture screenshot: ${err}`, "error", 6000);
        }
      }
      break;

    case "open-mac-list":
      await openMacList(selectedVmId || undefined);
      break;

    case "back-to-library":
      if (isSettingsWindow) {
        getCurrentWindow().close();
      } else {
        currentView = "library";
        render();
      }
      break;

    case "cancel-queued-start":
      // #2979: Cancel while the launcher waits for a boot token. No guest exists yet, so this is
      // the wrapper's ordinary dump-safe SIGTERM (force_stop_vm) without the "unsaved work" ask;
      // the lock script's trap leaves no token behind. If admission lands in the same instant,
      // the just-started guest is stopped the same way, which is what Cancel asked for.
      // One request per click: a second click would reach a Mac that already stopped.
      if (id && !(target as HTMLButtonElement).disabled) {
        (target as HTMLButtonElement).disabled = true;
        try {
          await invoke("force_stop_vm", { id });
          showToast("Start cancelled.", "info", 5000);
        } catch (err) {
          (target as HTMLButtonElement).disabled = false;
          showToast(`Could not cancel the start: ${String(err)}`, "error", 8000);
        }
      }
      break;

    case "launch":
      if (id) await startMac(id);
      break;

    case "open-system-disk-settings":
      if (id) await openMacSettings(id, "system-disk");
      break;
    case "open-work-disk-settings":
      if (id) await openMacSettings(id, "work-disk");
      break;
    case "open-optical-settings":
      if (id) await openMacSettings(id, "optical");
      break;
    case "open-shared-folder-settings":
      if (id) await openMacSettings(id, "shared-folder");
      break;

    case "open-advanced-settings":
      if (id) await openMacSettings(id, "advanced");
      break;

    case "open-storage-recovery":
      if (id) await openMacSettings(id, "system-disk");
      break;

    case "hang-wait": {
      if (id && hangWatches.dismissForWait(id)) render();
      break;
    }

    case "cpuspeed-preset": {
      const raw = target?.dataset.cpuspeed;
      if (!raw) break;
      const slider = document.getElementById("setting-cpuspeed") as HTMLInputElement | null;
      if (!slider) break;
      slider.value = String(normalizeCpuSpeedPct(raw));
      slider.dispatchEvent(new Event("input", { bubbles: true }));
      slider.dispatchEvent(new Event("change", { bubbles: true }));
      break;
    }

    case "restart": {
      const restartVm = vms.find((vm) => vm.id === id);
      if (!restartVm || !canRestartMac(restartVm)) break;
      try {
        await requestGuestRestart(restartVm.id);
        render();
      } catch (err) {
        console.error("Failed to request guest restart:", err);
        showToast(`Couldn't restart this Mac: ${err}`, "error", 6000);
      }
      break;
    }

    case "sleep":
    case "wake": {
      if (!id) break;
      await setMacSleep(id, action === "sleep");
      break;
    }

    case "save-snapshot": {
      if (!id || snapshotBusyByVm.has(id)) break;
      snapshotBusyByVm.set(id, "Saving snapshot…");
      render();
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
        if (snapshotRaiseLibraryOnError.has(id)) {
          await bringLibraryWindowToFront().catch(() => {});
        }
        showToast(formatSnapshotActionError("save", err), "error", 6000);
      } finally {
        snapshotRaiseLibraryOnError.delete(id);
        snapshotBusyByVm.delete(id);
        render();
        void syncSdl3ChromeForVm(id);
      }
      break;
    }

    case "suspend-to-disk": {
      if (!id || snapshotBusyByVm.has(id)) break;
      snapshotBusyByVm.set(id, "Suspending Mac to disk…");
      render();
      void syncSdl3ChromeForVm(id);
      try {
        await invoke<SnapshotSummary>("suspend_vm_to_disk", { id });
        sleepingVmIds.delete(id);
      unclassicDiskAttachedVmIds.delete(id);
        await refreshSnapshotsForVm(id, false);
        runningVmIds = await checkRunning();
        showToast("Mac suspended to disk.", "success", 4000);
      } catch (err) {
        console.error("Failed to suspend Mac:", err);
        if (snapshotRaiseLibraryOnError.has(id)) {
          await bringLibraryWindowToFront().catch(() => {});
        }
        showToast(formatSnapshotActionError("suspend", err), "error", 6000);
      } finally {
        snapshotRaiseLibraryOnError.delete(id);
        snapshotBusyByVm.delete(id);
        render();
        void syncSdl3ChromeForVm(id);
      }
      break;
    }

    case "restore-snapshot": {
      const snapshotId = target.dataset.snapshotId;
      if (!id || !snapshotId || snapshotBusyByVm.has(id)) break;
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
        render();
      }
      break;
    }

    case "delete-snapshot": {
      const snapshotId = target.dataset.snapshotId;
      if (!id || !snapshotId || snapshotBusyByVm.has(id)) break;
      const targetSnapshot = (snapshotsByVm.get(id) ?? []).find((s) => s.id === snapshotId);
      const label = targetSnapshot ? snapshotDisplayTitle(targetSnapshot) : snapshotId;
      const confirmed = await askConfirm({
        id: "delete-snapshot-confirm",
        title: "Delete Snapshot?",
        confirmLabel: "Delete Snapshot",
        destructive: true,
        opener: target,
        busy: () => storageBusy,
        body: `<p>Delete snapshot <strong>${escapeHtml(label)}</strong>? This removes its saved memory and disk state permanently and cannot be undone.</p>`,
      });
      if (!confirmed) break;
      snapshotBusyByVm.set(id, "Deleting snapshot…");
      render();
      try {
        await invoke("delete_vm_snapshot", { id, snapshotId });
        await refreshSnapshotsForVm(id, false);
        showToast("Snapshot deleted.", "info", 3500);
      } catch (err) {
        console.error("Failed to delete snapshot:", err);
        showToast(formatSnapshotActionError("delete", err), "error", 6000);
      } finally {
        snapshotBusyByVm.delete(id);
        render();
      }
      break;
    }

    case "stop": {
      const stopVm = vms.find((vm) => vm.id === id);
      if (!stopVm) break;
      // Both generations take the clean path. This used to send New World Macs straight to
      // host termination behind a bare confirm() -- and confirm() returns false
      // unconditionally in this app, because wry's WKUIDelegate implements no JavaScript
      // dialog panels (#1015). So the guard always took the "user said no" branch and this
      // action did nothing at all for a New World Mac.
      try {
        await invoke("request_guest_shutdown", { id });
        showToast("Shut down requested…", "info", 4000);
        render();
      } catch (err) {
        console.error("Failed to request guest shutdown:", err);
        showToast(`Couldn't ask this Mac to shut down: ${err}`, "error", 6000);
      }
      break;
    }

    case "force-stop": {
      const forceVm = vms.find((vm) => vm.id === id);
      if (!forceVm) break;
      const confirmed = await openModal<boolean>({
        id: "force-stop-modal",
        title: `Force Stop “${forceVm.name}”?`,
        cancelValue: false,
        opener: target,
        busy: () => storageBusy,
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
      if (!confirmed) break;
      try {
        await invoke("force_stop_vm", { id });
        showToast("Force-stopping the emulator with dump-safe cleanup…", "info", 4000);
        render();
      } catch (err) {
        console.error("Failed to force stop this Mac:", err);
        showToast(`Couldn't force stop this Mac: ${err}`, "error", 6000);
      }
      break;
    }

    case "reveal":
      if (id) {
        invoke("reveal_vm_in_finder", { id }).catch((err) =>
          showToast(
            `Could not show this Mac's files: ${err}. Its folder may have been moved or renamed.`,
            "error",
            6000,
          ),
        );
      }
      break;

    case "backup-disk":
      if (selectedVmId) {
        try {
          const plan = await invoke<BackupPlan>("get_vm_backup_plan", { id: selectedVmId });
          if (!plan.canCompleteSafely) {
            showToast(`Backup refused: ${formatGiB(plan.availableBytes)} available; worst-case copy plus safety headroom requires ${formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes)}.`, "error", 12000);
            break;
          }
          if (!await askConfirm({
            id: "backup-disk-confirm",
            title: `Back Up ${plan.diskName}?`,
            confirmLabel: "Back Up",
            opener: target,
            busy: () => storageBusy,
            body: `
              ${plan.requiresLargeConfirmation
                ? '<p><strong>This is a large logical disk.</strong></p>'
                : ""}
              <dl class="plan-figures">
                <dt>Logical size</dt><dd>${escapeHtml(formatGiB(plan.logicalBytes))}</dd>
                <dt>Filesystem-reported allocation</dt><dd>${escapeHtml(formatGiB(plan.allocatedBytes))}</dd>
                <dt>Available host space</dt><dd>${escapeHtml(formatGiB(plan.availableBytes))}</dd>
                <dt>Worst-case additional write</dt><dd>${escapeHtml(formatGiB(plan.worstCaseAdditionalBytes))}</dd>
                <dt>Safety headroom</dt><dd>${escapeHtml(formatGiB(plan.safetyHeadroomBytes))}</dd>
              </dl>
              <p class="ss-text-muted">SheepStation prefers a copy-on-write clone. If cloning is
                unavailable, this authorizes the full-copy plan.</p>`,
          })) break;
          const result = await withStorageBusy(selectedVmId, `Backing up ${plan.diskName}`, () =>
            invoke<DiskBackup>("backup_vm_disk", { id: selectedVmId!, confirmedFullCopy: true }));
          await refreshVmBackups(selectedVmId);
          showToast(
            result.cleanupWarning
              ? `Backup completed using ${result.copyMethod}, but old-backup cleanup needs attention: ${result.cleanupWarning}`
              : `Backup completed using ${result.copyMethod}`,
            result.cleanupWarning ? "error" : "success",
            result.cleanupWarning ? 12000 : 5000,
          );
          render();
        } catch (err) {
          showToast(`Backup failed: ${err}`, "error");
        }
      }
      break;

    case "restore-backup": {
      const backupId = target.dataset.backupId;
      // #2681: a Mac with a PRAM device keeps its current PRAM; say so before and after.
      const keepsPram = Boolean(vms.find((candidate) => candidate.id === id)?.native_nvram_device);
      if (id && backupId && await askConfirm({
        id: "restore-backup-confirm",
        title: "Restore This Backup?",
        confirmLabel: "Restore",
        opener: target,
        busy: () => storageBusy,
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
          vms = await loadVms();
          await refreshVmBackups(id);
          showToast(keepsPram ? `${result} ${NATIVE_NVRAM_RESTORE_NOTE}` : result, "success", 10000);
          render();
        } catch (err) {
          showToast(`Restore failed: ${err}`, "error", 12000);
        }
      }
      break;
    }

    // #2871: Settings → Advanced → System architecture, the pre-New-Classic snapshot. The
    // backend refuses while the Mac runs and holds the storage lock for the swap.
    case "revert-newclassic-snapshot":
    case "delete-newclassic-snapshot": {
      const revert = action === "revert-newclassic-snapshot";
      const copy = revert ? NEW_CLASSIC_REVERT_CONFIRM : NEW_CLASSIC_DELETE_CONFIRM;
      if (id && await askConfirm({
        id: revert ? "newclassic-revert-confirm" : "newclassic-delete-confirm",
        title: copy.title,
        body: `<p>${escapeHtml(copy.body)}</p>`,
        confirmLabel: copy.confirmLabel,
        cancelLabel: copy.cancelLabel,
        destructive: true,
        opener: target,
        busy: () => storageBusy,
      })) {
        try {
          await withStorageBusy(id, revert ? "Reverting this Mac's disk" : "Deleting the snapshot", () =>
            invoke(revert ? "revert_newclassic_snapshot" : "delete_newclassic_snapshot", { id }));
          vms = await loadVms();
          await emit("vm-updated", { id });
          showToast(revert ? "Reverted to before the last New Classic session." : "Snapshot deleted.", "success", 6000);
        } catch (err) {
          showToast(`${revert ? "Revert" : "Delete"} failed: ${err}`, "error", 12000);
        }
        render();
      }
      break;
    }

    case "duplicate":
      if (id) {
        const vmName = target.dataset.name || "Copy";
        try {
          const dupResult = await withStorageBusy(id, `Duplicating ${vmName}`, () =>
            invoke("duplicate_vm", { id, newName: `${vmName} (Copy)` })) as VmProfile;
          vms = await loadVms();
          if (dupResult.shared_disk_warning) {
            showToast(dupResult.shared_disk_warning, "error", 10000);
          } else if (dupResult.native_nvram_device) {
            // #2681: the copy has a fresh device; say so, since PRAM is not copied.
            showToast(NATIVE_NVRAM_DUPLICATE_NOTE, "success", 8000);
          } else {
            showToast("Mac duplicated", "success");
          }
          render();
        } catch (err) {
          showToast(`Failed to duplicate: ${err}`, "error");
        }
      }
      break;

    case "mark-installed":
      if (id) {
        const vm = vms.find((candidate) => candidate.id === id);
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
          busy: () => storageBusy,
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
        if (!confirmed) break;
        try {
          await invoke("mark_vm_installed", { id });
          // The dialog already offered setup, even when skipped. Count it
          // only after successful ejection and before launch can refresh tool status.
          if (offer || updates) guestToolsPromptedThisSession.add(id);
          vms = await loadVms();
          // Publish the ejected state even if the user cancels the normal graphics/start prompt.
          render();
          if (native) {
            await startMac(id, insertAfterInstall);
          } else {
            showToast("Disk backed up. Start this Mac to use Mac OS.", "success");
          }
        } catch (err) {
          showToast(`Failed to switch boot target: ${err}`, "error");
        }
      }
      break;

    case "boot-installer-again":
      if (id && await askConfirm({
        id: "boot-installer-again-confirm",
        title: "Use the installer at the next start?",
        confirmLabel: "Use Installer Next Time",
        opener: target,
        busy: () => storageBusy,
        body: `
          <p>The next start boots from the read-only installer ISO.</p>
          <p class="ss-text-muted">Your standalone system disk stays attached and is not
            erased.</p>`,
      })) {
        try {
          await invoke("boot_native_installer_again", { id });
          vms = await loadVms();
          showToast("Installer selected for the next start; the system disk remains attached", "success");
          render();
        } catch (err) {
          showToast(`Could not select the installer: ${err}`, "error");
        }
      }
      break;

    case "locate-native-installer": {
      const path = await pickFile("Locate Mac OS 9.2.2 Installer ISO", [
        { name: "Optical Images", extensions: ["iso", "toast", "cdr", "dmg"] },
      ]);
      if (id && path) {
        try {
          await invoke("locate_native_installer", { id, path });
          vms = await loadVms();
          showToast("Installer ISO validated and selected for the next start", "success");
          render();
        } catch (err) {
          showToast(explainedErrorText("Could not use that installer ISO.", explainMediaError(err)), "error");
        }
      }
      break;
    }

    case "delete":
      // Deleting a Mac was UNREACHABLE: this guard was a bare confirm(), which returns false
      // unconditionally in this webview, so the button always took the "user said no" branch
      // (#1015). Destructive, so the confirm button is styled as such, Enter does not press it,
      // and focus lands on Cancel.
      if (id && await askConfirm({
        id: "delete-mac-confirm",
        title: `Delete “${vms.find(v => v.id === id)?.name || "this Mac"}”?`,
        confirmLabel: "Delete This Mac",
        destructive: true,
        opener: target,
        busy: () => storageBusy,
        body: `
          <p>This deletes this Mac and everything stored inside it: the disks it owns and their
            backups. Anything inside them is gone and <strong>cannot be recovered</strong>.</p>
          <p class="ss-text-muted">Disk images you attached from elsewhere on your Mac are left
            where they are and are not deleted.</p>`,
      })) {
        try {
          await invoke("delete_vm", { id });
          emit("vm-deleted", { id });
          debugEnvVarsByVm.delete(id);
          try { localStorage.removeItem(debugEnvStorageKey(id)); } catch { /* best effort */ }
          forgetConsoleWindowState(id);
          vms = await loadVms();
          // The menu's own restore already put focus back on the Actions trigger, which after the
          // re-render belongs to a different Mac. Aim at the list instead.
          pendingFocusSelector = ".cc-sidebar .vm-row";
          render();
        } catch (err) {
          console.error("Failed to delete this Mac:", err);
          showToast(`Failed to delete this Mac: ${err}`, "error", 10000);
        }
      }
      break;

    case "switch-section":
      captureDebugEnvVars();
      settingsSection = target.dataset.section || "general";
      if (settingsSection === "storage" && selectedVmId) await refreshVmBackups(selectedVmId);
      render();
      break;

    // Save/revert removed: settings apply immediately (Mac OS 9 HIG modeless pattern)

    case "pick-setting-rom": {
      const path = await pickFile("Select ROM File", [{ name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] }]);
      if (path && selectedVmId) {
        try {
          const vm = vms.find((entry) => entry.id === selectedVmId);
          if (vm?.machine_target === "newworld") {
            await invoke("set_newworld_rom_override", { id: selectedVmId, path });
          } else {
            await invoke("update_vm_setting", { id: selectedVmId, key: "rom", value: path });
          }
          vms = await loadVms();
          await loadVmPrefs(selectedVmId);
          await emit("vm-updated", { id: selectedVmId });
          render();
        } catch (err) {
          showToast(`Could not use that ROM: ${err}`, "error", 10000);
        }
      }
      break;
    }

    case "clear-setting-rom-override": {
      if (!selectedVmId) break;
      try {
        await invoke("set_newworld_rom_override", { id: selectedVmId, path: null });
        vms = await loadVms();
        await loadVmPrefs(selectedVmId);
        await emit("vm-updated", { id: selectedVmId });
        render();
      } catch (err) {
        showToast(`Could not use the boot media's ROM: ${err}`, "error", 10000);
      }
      break;
    }

    case "resize-disk": {
      const diskPath = target.dataset.disk;
      if (diskPath) {
        // State the two constraints the backend enforces (grow-only, 0.1-100 GB) before the user
        // types, and show the size they are growing from. Both were previously discoverable only
        // by getting an error back, and the old wording described the risk of *growing* while
        // saying nothing about the shrink that resize_disk refuses outright.
        const currentGb = await invoke("disk_size_gb", { path: diskPath })
          .then((gb) => Number(gb))
          .catch(() => null);
        const currently = currentGb === null
          ? "This disk"
          : `This disk is ${currentGb.toFixed(1)} GB. It`;
        // This prompt() has never worked since it landed (eb7a508ec): it returns null in this
        // webview with nothing drawn, so "Resize…" has always been a silent no-op (#1015). The
        // bounds the old code checked after the fact are now enforced in the dialog, so an
        // out-of-range number is refused where it is typed rather than reported as a failure.
        const newSizeStr = await askText({
          id: "resize-disk-prompt",
          title: `Resize ${fileName(diskPath)}`,
          label: "New size in GB",
          confirmLabel: "Resize",
          initial: currentGb === null ? "" : String(Math.ceil(currentGb + 1)),
          inputAttrs: 'type="number" min="1" max="100" step="0.1"',
          opener: target,
          busy: () => storageBusy,
          body: `
            <p>${escapeHtml(currently)} can only grow — shrinking is refused, so nothing already
              stored is at risk.</p>
            <p class="ss-text-muted">Growing the file does not enlarge the Mac OS volume inside
              it: to use the new space you must reformat or repartition the disk from within Mac
              OS, which does erase it.</p>`,
          validate: (value) => {
            const gb = parseFloat(value);
            if (!Number.isFinite(gb)) return "Enter a size in GB, for example 4.";
            if (gb <= 0) return "Enter a size greater than zero.";
            if (gb > 100) return "The largest size this can make is 100 GB.";
            if (currentGb !== null && gb <= currentGb) {
              return `This disk is already ${currentGb.toFixed(1)} GB. Enter a larger size.`;
            }
            return null;
          },
        });
        if (newSizeStr) {
          const newSizeGb = parseFloat(newSizeStr);
          if (newSizeGb > 0 && newSizeGb <= 100) {
            try {
              await invoke("resize_disk", { id: selectedVmId, path: diskPath, sizeGb: newSizeGb });
              showToast(`Disk resized to ${newSizeGb} GB`, "success");
            } catch (err) {
              showToast(`Resize failed: ${err}`, "error");
            }
          } else {
            showToast("Invalid size — enter a number between 0.1 and 100", "error");
          }
        }
      }
      break;
    }

    case "remove-disk": {
      const index = parseInt(target.dataset.index || "0");
      if (selectedVmId && await askConfirm({
        id: "remove-disk-confirm",
        title: "Detach This Disk?",
        confirmLabel: "Detach",
        opener: target,
        busy: () => storageBusy,
        body: `
          <p>The disk image file stays where it is on your Mac and nothing inside it is
            deleted.</p>
          <p class="ss-text-muted">Mac OS will no longer see this disk the next time this Mac
            starts.</p>`,
      })) {
        try {
          await invoke("remove_vm_disk", { id: selectedVmId, index });
          await loadVmPrefs(selectedVmId);
          vms = await loadVms();
          await emit("vm-updated", { id: selectedVmId });
          showToast("Disk detached — the image file was kept", "success");
          render();
        } catch (err) {
          showToast(`Could not detach that disk: ${err}. Shut down this Mac and try again.`, "error", 6000);
        }
      }
      break;
    }

    case "pick-setting-disk": {
      const path = await pickFile("Select Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "img", "hfv", "image", "dmg"] },
      ]);
      if (path && selectedVmId) {
        try {
          await invoke("add_vm_disk", { id: selectedVmId, path, isCdrom: false });
          vms = await loadVms();
          await loadVmPrefs(selectedVmId);
          await emit("vm-updated", { id: selectedVmId });
          showToast("Disk added", "success");
          render();
        } catch (err) {
          showToast(`Failed to add disk: ${err}`, "error");
        }
      }
      break;
    }

    case "pick-newworld-media": {
      const path = await pickFile("Select New World Boot Media", [
        { name: "Classic Mac Media", extensions: ["dsk", "img", "hfv", "image", "dmg", "iso", "toast", "cdr"] },
      ]);
      if (path && selectedVmId) {
        const vmId = selectedVmId;
        settingsMediaCheck = {
          vmId,
          state: "checking",
          detail: "Checking media, assets, launch profile, and emulator…",
        };
        pendingFocusSelector = "#settings-media-status";
        render();
        try {
          await invoke("set_newworld_media", { id: vmId, path });
          vms = await loadVms();
          await emit("vm-updated", { id: vmId });
          settingsMediaCheck = {
            vmId,
            state: "valid",
            detail: "Boot media, profile, assets, and emulator are ready.",
          };
          pendingFocusSelector = '[data-action="pick-newworld-media"]';
          showToast("New World boot media validated and updated", "success");
          render();
        } catch (err) {
          settingsMediaCheck = {
            vmId,
            state: "error",
            detail: String(err),
          };
          pendingFocusSelector = "#settings-media-status";
          showToast(explainedErrorText("Media rejected.", explainMediaError(err)), "error", 10000);
          render();
        }
      }
      break;
    }

    case "view-logs":
      if (selectedVmId) {
        try {
          await invoke("open_vm_logs_folder", { id: selectedVmId });
        } catch (err) {
          showToast(`Failed to open logs folder: ${err}`, "error");
        }
      }
      break;

    case "guest-runtime-insert":
    case "guest-runtime-eject":
    case "guest-updates-download":
    case "guest-updates-cached":
    case "guest-updates-insert":
    case "guest-updates-eject":
    case "guest-depot-insert":
    case "guest-depot-eject": {
      if (selectedVmId && diskService?.ready) {
        const kind = action.startsWith("guest-runtime") ? "runtime" : action.startsWith("guest-updates") ? "updates" : "depot";
        const source = action === "guest-updates-download" ? "download" : action === "guest-updates-cached" ? "cached" : undefined;
        await changeSoftwareDisc(selectedVmId, kind, !action.endsWith("-eject"), diskService.token, undefined, source);
      }
      break;
    }
    case "guest-disk-access":
    case "guest-disk-save": {
      const id = selectedVmId;
      const token = diskService?.token;
      if (!id || !token) break;
      if (action === "guest-disk-save") {
        const folder = await openDialog({ title: "Save SheepDisk.txt in Folder", directory: true, multiple: false });
        if (typeof folder === "string") await refreshDiskService(id, "save", token, folder);
      } else {
        await refreshDiskService(id, target.dataset.mode, token);
      }
      break;
    }
    case "pick-setting-extfs": {
      const folderResult = await openDialog({ title: "Select Shared Folder", directory: true, multiple: false });
      const folderPath = typeof folderResult === "string" ? folderResult : null;
      if (folderPath && selectedVmId) {
        try {
          await invoke("set_shared_folder", { id: selectedVmId, path: folderPath });
          await loadVmPrefs(selectedVmId);
          vms = await loadVms();
          await emit("vm-updated", { id: selectedVmId });
          showToast("Shared folder connected for the next start", "success");
          render();
        } catch (err) {
          showToast(`Could not connect shared folder: ${err}`, "error", 10000);
        }
      }
      break;
    }

    case "pick-setting-printer-dir": {
      const folderResult = await openDialog({ title: "Choose Prints Folder", directory: true, multiple: false });
      const folderPath = typeof folderResult === "string" ? folderResult : null;
      if (folderPath && selectedVmId) {
        pendingConfigurationSaveCount += 1;
        try {
          await invoke("update_vm_setting", { id: selectedVmId, key: "printer_dir", value: folderPath });
          await loadVmPrefs(selectedVmId);
          await emit("vm-updated", { id: selectedVmId });
          showToast("Prints folder updated for the next start", "success");
          render();
        } catch (err) {
          showToast(`Could not update prints folder: ${err}`, "error", 8000);
        } finally {
          finishConfigurationSave();
        }
      }
      break;
    }

    case "reset-setting-printer-dir": {
      if (!selectedVmId) break;
      pendingConfigurationSaveCount += 1;
      try {
        await invoke("update_vm_setting", { id: selectedVmId, key: "printer_dir", value: "" });
        await loadVmPrefs(selectedVmId);
        await emit("vm-updated", { id: selectedVmId });
        showToast("Prints folder reset to default", "success");
        render();
      } catch (err) {
        showToast(`Could not reset prints folder: ${err}`, "error", 8000);
      } finally {
        finishConfigurationSave();
      }
      break;
    }

    case "install-pdf-converter": {
      await runInstallPdfConverter();
      break;
    }

    case "remove-pdf-converter": {
      if (pdfConverterBusy) break;
      pdfConverterBusy = "remove";
      render();
      try {
        engineStatus = await invoke<EmulatorStatus>("remove_pdf_converter");
        showToast("Removed SheepStation PDF converter", "success");
      } catch (err) {
        showToast(`Could not remove PDF converter: ${err}`, "error", 8000);
      } finally {
        pdfConverterBusy = null;
        render();
      }
      break;
    }

    case "disconnect-setting-extfs": {
      if (!selectedVmId) break;
      try {
        await invoke("set_shared_folder", { id: selectedVmId, path: null });
        await loadVmPrefs(selectedVmId);
        vms = await loadVms();
        await emit("vm-updated", { id: selectedVmId });
        showToast("Shared folder disconnected for the next start", "success");
        render();
      } catch (err) {
        showToast(`Could not disconnect shared folder: ${err}`, "error", 10000);
      }
      break;
    }

    case "add-extfs-root":
    case "add-extfs-root-ro": {
      const readOnly = action === "add-extfs-root-ro";
      const folderResult = await openDialog({
        title: readOnly ? "Select Read-Only Shared Folder" : "Select Shared Folder",
        directory: true,
        multiple: false,
      });
      const folderPath = typeof folderResult === "string" ? folderResult : null;
      if (folderPath && selectedVmId) {
        try {
          const added = await invoke<{ liveMounted: boolean }>("add_shared_folder_root", {
            id: selectedVmId,
            path: folderPath,
            label: null,
            readOnly,
          });
          await loadVmPrefs(selectedVmId);
          vms = await loadVms();
          await emit("vm-updated", { id: selectedVmId });
          showToast(
            added.liveMounted
              ? "Shared folder mounted inside Unix"
              : "Shared folder added for the next start",
            "success",
          );
          render();
        } catch (err) {
          showToast(`Could not add shared folder: ${err}`, "error", 10000);
        }
      }
      break;
    }

    case "remove-extfs-root": {
      const targetPath = target.dataset.path;
      if (!targetPath || !selectedVmId) break;
      try {
        await invoke("remove_shared_folder_root", { id: selectedVmId, path: targetPath });
        await loadVmPrefs(selectedVmId);
        vms = await loadVms();
        await emit("vm-updated", { id: selectedVmId });
        showToast("Shared folder removed", "success");
        render();
      } catch (err) {
        showToast(`Could not remove shared folder: ${err}`, "error", 10000);
      }
      break;
    }

    case "pick-setting-cd": {
      const path = await pickFile("Select CD Image", [
        { name: "CD Images", extensions: ["iso", "toast", "cdr", "dmg"] },
      ]);
      if (path && selectedVmId) {
        await invoke("update_vm_setting", { id: selectedVmId, key: "cdrom", value: path });
        vms = await loadVms();
        await loadVmPrefs(selectedVmId);
        await emit("vm-updated", { id: selectedVmId });
        render();
      }
      break;
    }

    case "create-exchange-disk": {
      if (!id) break;
      try {
        const plan = await invoke<ExchangeDiskPlan>("get_exchange_disk_plan", { id });
        if (!plan.canCompleteSafely) {
          showToast(
            `Not enough space: ${formatGiB(plan.availableBytes)} available; the disk and safety headroom require ${formatGiB(plan.logicalBytes + plan.safetyHeadroomBytes)}.`,
            "error",
            10000,
          );
          break;
        }
        if (!await askConfirm({
          id: "create-exchange-disk-confirm",
          title: "Create a Removable Disk?",
          confirmLabel: "Create the Disk",
          opener: target,
          busy: () => storageBusy,
          body: `
            <p>A ${escapeHtml(formatGiB(plan.logicalBytes))} managed Removable Disk named
              <strong>${escapeHtml(plan.volume)}</strong>, belonging to this Mac.</p>
            <p class="ss-text-muted">Transfers from this computer are allowed only while the Mac
              is stopped, and it cannot be attached at the same time as an optical disc.</p>`,
        })) break;
        await invoke("create_exchange_disk", { id });
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("Managed Removable Disk created", "success");
        render();
      } catch (err) {
        showToast(`Could not create Removable Disk: ${err}`, "error", 10000);
      }
      break;
    }

    case "disconnect-exchange-disk": {
      if (!id) break;
      try {
        await invoke("disconnect_exchange_disk", { id });
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("Removable disk disconnected; its managed file was retained", "success");
        render();
      } catch (err) {
        showToast(`Could not disconnect removable disk: ${err}`, "error", 10000);
      }
      break;
    }

    case "import-removable-disk": {
      if (!id) break;
      const path = await pickFile("Import Writable Removable Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "img", "hfv"] },
      ]);
      if (!path) break;
      try {
        const plan = await invoke<ImportPlan>("get_removable_disk_import_plan", { id, path });
        if (!plan.canCompleteSafely) {
          showToast(
            `Not enough space: ${formatGiB(plan.availableBytes)} available; the managed copy and safety headroom require ${formatGiB(plan.logicalBytes + plan.safetyHeadroomBytes)}.`,
            "error",
            10000,
          );
          break;
        }
        const confirmed = await askConfirm({
          id: "import-removable-confirm",
          title: "Import as This Mac's Removable Disk?",
          confirmLabel: "Import",
          opener: target,
          busy: () => storageBusy,
          body: `
            <p><strong>${escapeHtml(plan.diskName)}</strong> —
              ${escapeHtml(formatGiB(plan.logicalBytes))}, volume
              “${escapeHtml(plan.volume)}”.</p>
            <p class="ss-text-muted">SheepStation copies and verifies it inside the Mac bundle.
              The selected source stays untouched; guest writes affect only the managed copy.</p>`,
        });
        if (!confirmed) break;
        await invoke("import_removable_disk", {
          id,
          path,
          // The preceding dialog confirms the displayed worst-case plan for every size. Pass that
          // consent through so filesystems without clonefile can take the honest full-copy path.
          confirmedFullCopy: true,
        });
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("Removable disk image imported as a verified managed copy", "success");
        render();
      } catch (err) {
        showToast(`Could not import removable disk: ${err}`, "error", 10000);
      }
      break;
    }

    case "reconnect-removable-disk": {
      if (!id) break;
      try {
        await invoke("reconnect_removable_disk", { id });
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("Imported removable disk reconnected", "success");
        render();
      } catch (err) {
        showToast(`Could not reconnect removable disk: ${err}`, "error", 10000);
      }
      break;
    }

    case "import-exchange-file": {
      if (!id) break;
      const path = await pickFile("Import One File to the Removable Disk");
      if (!path) break;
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
        showToast(`Could not import file: ${err}`, "error", 10000);
      }
      break;
    }

    case "export-exchange-file": {
      if (!id) break;
      // This prompt() has never worked since it landed (207aef16f): it returns null here with
      // nothing drawn, so "Export…" has always been a silent no-op (#1015). The 1-31 ASCII rule
      // is now enforced in the dialog instead of being described in the message and unchecked.
      const guestName = await askText({
        id: "export-exchange-file-prompt",
        title: "Export a File From the Removable Disk",
        label: "Filename on the Removable Disk",
        confirmLabel: "Choose Folder…",
        opener: target,
        busy: () => storageBusy,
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
      if (!guestName) break;
      const folderResult = await openDialog({
        title: "Choose Export Folder",
        directory: true,
        multiple: false,
      });
      const destination = typeof folderResult === "string" ? folderResult : null;
      if (!destination) break;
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
        showToast(`Could not export file: ${err}`, "error", 10000);
      }
      break;
    }

    case "insert-runtime-optical": {
      if (!id || notifyIfUnclassicOpticalBlocked(id)) break;
      const path = await pickFile("Insert Software", [
        { name: "Software", extensions: ["iso", "toast", "cdr", "dmg", "img", "dsk",
                                         "sit", "hqx", "zip", "sea", "bin", "cpt"] },
      ]);
      if (!path) break;
      await stageAndInsert(id, path, { title: titleFromFileName(fileName(path)) });
      break;
    }

    case "insert-guest-tools": {
      if (!id) break;
      await insertGuestTools(id);
      break;
    }

    case "insert-software-folder": {
      if (!id || notifyIfUnclassicOpticalBlocked(id)) break;
      // The drop path has always accepted a folder; the picker could not select one, so the
      // same capability had two doors with different rules (#1007 item 5).
      const folder = await pickFolder("Insert a Folder of Mac Files");
      if (!folder) break;
      await stageAndInsert(id, folder, { title: titleFromFileName(fileName(folder)) });
      break;
    }

    case "show-catalog": {
      if (!id) break;
      await showCatalogModal(id);
      break;
    }

    case "show-classic-software": {
      if (!id) break;
      await showCatalogModal(id, { initialTab: "apps" });
      break;
    }

    // ---------------------------------------------------------- writable volumes (#1012)

    case "create-work-disk": {
      if (!id) break;
      // Name and size are collected and validated in one in-app dialog. window.prompt() cannot
      // work in this webview -- see showWorkDiskModal -- and the size range has to be on screen
      // beside the field rather than reported back as an error once the box has gone.
      const plan = workDiskPlan(await showWorkDiskModal(id, target));
      if (plan.action === "tell") {
        // A dismissal gets said out loud. The bug this replaced was an action that produced no
        // dialog and no message, so "I changed my mind" must never again be indistinguishable
        // from "it quietly failed" (design spec 4.4).
        showToast(plan.message, "info", 4000);
        break;
      }
      const { name, sizeMb } = plan.request;
      try {
        await withStorageBusy(id, plan.busyLabel, async () => {
          const result = await invoke<VolumeActionResult>("create_work_disk", {
            id, name, sizeMb,
          });
          vms = await loadVms();
          const status = await refreshWritableVolumes(id);
          const { message, tone, durationMs } = workDiskCreationToast(result, name, status);
          showToast(message, tone, durationMs);
          await emit("vm-updated", { id });
        }, "Formatting an HFS volume Mac OS can use.");
      } catch (err) {
        showToast(`Could not create the Work Disk: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    // The menu names no disk, so these two resolve the Work Disk themselves rather than
    // reading a row's data attribute. "Attach" on a Mac that has no Work Disk yet is
    // the create flow, which is also what the menu item then says.
    case "work-disk-attach": {
      if (!id) break;
      const workDisk = workDiskVolume(id);
      if (!workDisk) {
        triggerVmAction("create-work-disk", id);
        break;
      }
      const button = document.createElement("button");
      button.dataset.action = "attach-writable-volume";
      button.dataset.id = id;
      button.dataset.volume = workDisk.path;
      void handleAction({ target: button } as unknown as Event);
      break;
    }

    case "work-disk-detach": {
      if (!id) break;
      const workDisk = workDiskVolume(id);
      if (!workDisk) break;
      const button = document.createElement("button");
      button.dataset.action = "detach-writable-volume";
      button.dataset.id = id;
      button.dataset.volume = workDisk.path;
      void handleAction({ target: button } as unknown as Event);
      break;
    }

    case "attach-writable-disk-image": {
      if (!id) break;
      const sourcePath = await pickFile("Attach Writable Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "dmg", "img"] },
      ]);
      if (!sourcePath) break;
      const label = volumeNameFor(titleFromFileName(fileName(sourcePath)));
      try {
        const incomingPath = await invoke<string>("resolve_writable_volume_path", {
          id, sourcePath, label,
        });
        const persistence = await resolveWritablePersistenceForAttach(
          id, incomingPath, label, target, false,
        );
        if (persistence.action === "tell") {
          showToast(persistence.message, "info", 4000);
          break;
        }
        await withStorageBusy(id, `Attaching "${label}"…`, async () => {
          const result = await invoke<VolumeActionResult>("attach_local_writable_volume", {
            id, sourcePath, label, readOnly: false, sessionOnly: persistence.sessionOnly,
          });
          vms = await loadVms();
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
        showToast(`Could not attach that disk image: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "drop-files-on-volume": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      const files = await pickFiles("Choose Files to Copy onto This Disk");
      if (files.length === 0) break;
      await copyFilesOntoVolume(id, path, files, target);
      break;
    }

    case "hand-over-volume": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      // window.confirm() always returns false in this webview, so this button did nothing at all
      // until now -- see modal-shell.ts. A dismissal is reported rather than dropped.
      const handOver = handOverPlan(await showHandOverModal(volumeLabelFor(id, path), target));
      if (handOver.action === "tell") {
        showToast(handOver.message, "info", 4000);
        break;
      }
      try {
        await withStorageBusy(id, "Opening the disk here…", async () => {
          const result = await invoke<VolumeActionResult>("hand_over_volume", { id, path });
          announceVolumeAction(result);
          if (result.ok && result.folder) {
            try {
              await invoke("reveal_volume_folder", { folder: result.folder });
            } catch (err) {
              showToast(`The disk is here, but the folder could not be opened: ${err}`, "error", 10000);
            }
          }
          vms = await loadVms();
          await refreshWritableVolumes(id);
          await emit("vm-updated", { id });
        }, "Taking the disk off the Mac and copying its contents out.");
      } catch (err) {
        showToast(`Could not open the disk here: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "put-volume-back": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      // THE DEAD END THIS EXISTS TO REMOVE. A name the Mac will not take used to surface here
      // as a flat refusal, with the disk already off the Mac and no way back except renaming
      // by hand in the Finder. Asked first, and read-only: cancelling leaves the disk open on
      // this computer with every file still under the name the user gave it.
      let renamed: NameChange[] = [];
      try {
        renamed = await invoke<NameChange[]>("preview_put_back_name_changes", { id, path });
      } catch (err) {
        showToast(`Could not check this disk's filenames: ${err}`, "error", 10000);
        break;
      }
      if (renamed.length > 0) {
        const plan = renameOfferPlan(
          await showShortenNamesModal(renamed, "Rename and Put Back", target),
          renamed,
          "The disk is still open on this computer, and nothing was renamed.",
        );
        if (plan.action === "tell") {
          showToast(plan.message, "info", 5000);
          break;
        }
        try {
          renamed = await invoke<NameChange[]>("apply_put_back_name_changes", { id, path });
        } catch (err) {
          // A Finder change can make the accepted preview stale before this host-side rename
          // command gets its lock. Route that exact MacRoman refusal through put_volume_back's
          // locked recovery contract so the unchanged disk is re-presented and the folder is
          // retained for retry instead of leaving ownership stranded on a toast.
          if (String(err).includes("cannot store in MacRoman")) {
            try {
              await withStorageBusy(id, "Putting the disk back…", async () => {
                const result = await invoke<VolumeActionResult>("put_volume_back", { id, path });
                announceVolumeAction(result);
                vms = await loadVms();
                await refreshWritableVolumes(id);
                await emit("vm-updated", { id });
              }, "Checking the changed filenames and safely giving the unchanged disk back to the Mac.");
            } catch (recoveryErr) {
              showToast(`Could not put the disk back: ${recoveryErr}`, "error", 10000);
            }
            render();
            break;
          }
          showToast(`Could not shorten those names: ${err}`, "error", 10000);
          break;
        }
      }
      try {
        await withStorageBusy(id, "Putting the disk back…", async () => {
          const result = await invoke<VolumeActionResult>("put_volume_back", { id, path });
          announceVolumeAction(result);
          // Said only after the disk is back, and said at all so the file can be found under
          // the name it now has rather than being quietly not-where-it-was.
          if (renamed.length > 0) showToast(renameReport(renamed), "info", 10000);
          vms = await loadVms();
          await refreshWritableVolumes(id);
          await emit("vm-updated", { id });
        }, "Writing your changes back and giving the disk to the Mac.");
      } catch (err) {
        showToast(`Could not put the disk back: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "retry-retained-put-back": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      try {
        await withStorageBusy(id, "Retrying saved changes…", async () => {
          const result = await invoke<VolumeActionResult>("retry_retained_put_back", { id, path });
          announceVolumeAction(result);
          vms = await loadVms();
          await refreshWritableVolumes(id);
          await emit("vm-updated", { id });
        }, "Checking every filename before taking the disk from the Mac again.");
      } catch (err) {
        showToast(`Could not retry the saved changes: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "discard-retained-handover": {
      const path = target.dataset.volume;
      if (!id || !path || !await askConfirm({
        id: "discard-retained-handover-confirm",
        title: "Discard Saved Changes?",
        confirmLabel: "Discard Saved Changes",
        destructive: true,
        opener: target,
        busy: () => storageBusy,
        body: `<p>This permanently deletes the saved host changes for this disk. They will not be copied to the Mac and cannot be recovered.</p><p class="ss-text-muted">The disk currently on the Mac is left unchanged. After discarding, you may remove the disk or delete this Mac.</p>`,
      })) break;
      try {
        await invoke("discard_retained_handover", { id, path });
        vms = await loadVms();
        await refreshWritableVolumes(id);
        await emit("vm-updated", { id });
        showToast("Saved host changes discarded; the disk on the Mac was not changed.", "success", 7000);
      } catch (err) {
        showToast(`Could not discard the saved changes: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "attach-writable-volume":
    case "detach-writable-volume": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      const command = action === "attach-writable-volume"
        ? "attach_writable_volume"
        : "detach_writable_volume";
      try {
        const result = await invoke<VolumeActionResult>(command, { id, path });
        announceVolumeAction(
          result,
          action === "attach-writable-volume"
            // ATTACH IS NOT MOUNT: the reply only means the drive exists and the
            // diskEvt is posted. The pane's own row reports what Mac OS then does.
            ? "The Mac has been offered the disk."
            : "The disk is no longer on the Mac.",
        );
        vms = await loadVms();
        await refreshWritableVolumes(id);
      } catch (err) {
        showToast(`Could not change that disk: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "forget-writable-volume": {
      const path = target.dataset.volume;
      if (!id || !path) break;
      // Three outcomes, which the confirm() this replaces could not express: it spent its cancel
      // on "do not delete", so there was no way to mean "do not do this" and the disk was
      // disconnected whatever you clicked. See forgetVolumePlan.
      const forget = forgetVolumePlan(await showForgetVolumeModal(volumeLabelFor(id, path), target));
      if (forget.action === "tell") {
        showToast(forget.message, "info", 4000);
        break;
      }
      const deleteImage = forget.deleteImage;
      try {
        const result = await invoke<VolumeActionResult>("forget_writable_volume", {
          id, path, deleteImage,
        });
        announceVolumeAction(result, forget.success);
        vms = await loadVms();
        await refreshWritableVolumes(id);
        await emit("vm-updated", { id });
      } catch (err) {
        showToast(`Could not disconnect that disk: ${err}`, "error", 10000);
      }
      render();
      break;
    }

    case "eject-runtime-optical": {
      if (!id) break;
      const expectedPath = vms.find((vm) => vm.id === id)?.runtime_optical_media;
      if (!expectedPath) break;
      try {
        const live = runningVmIds.has(id);
        const run = live
          ? (await invoke<Record<string, { runId: number }>>("get_vm_launch_times"))[id]
          : undefined;
        if (live && !run) throw new Error("The Mac stopped. Check the drive and try again.");
        if (live && !await confirmForceEject(target)) break;
        // A different Mac session or disc can take over while the question is open.
        await invoke("eject_runtime_optical", { id, expectedPath, expectedRunId: run?.runId });
        vms = await loadVms();
        await emit("vm-updated", { id });
        showToast("Disc ejected", "success");
        render();
      } catch (err) {
        showToast(`Could not eject disc: ${err}`, "error", 10000);
      }
      break;
    }
  }
  } finally {
    if (tracksSave) finishConfigurationSave();
  }
}

// Error banner state
let errorBanner: string | null = null;
let errorBannerVmId: string | null = null;
// Why the library is empty, when it is empty for a bad reason. Set by loadVms().
let libraryLoadError: string | null = null;
/**
 * A long storage operation in flight, and what it is.
 *
 * Backup, restore and duplicate copy gigabytes and can run for minutes, and all three used to
 * `await` with the button still enabled and nothing on screen changing -- so the app looked frozen
 * and invited a second click on an operation with no visible guard against one.
 */
// The default body text for a `withStorageBusy` overlay: accurate for the operation this overlay
// was written for (backup/restore/duplicate, which do copy multi-gigabyte disk images) but wrong
// for the software-staging path, which downloads/unpacks a much smaller title -- callers on that
// path pass their own phase-appropriate `detail` instead of falling back to this text.
const DEFAULT_STORAGE_BUSY_DETAIL =
  "Copying disk images can take several minutes. This Mac stays untouched until it finishes.";

let storageBusy: { vmId: string; label: string; detail: string; operationId?: string;
  progress?: StageProgress; cancelling?: boolean } | null = null;

/**
 * Show that a long storage operation is running, and swallow clicks while it is.
 *
 * Rendered into its own container rather than by each view, because these operations are started
 * from the Configuration window and the Library and must look the same from both. Covering the
 * surface is the point: it is what stops a second click landing on the button that is already
 * working.
 */
function renderStorageBusy(): void {
  const existing = document.getElementById("storage-busy");
  if (!storageBusy) {
    existing?.remove();
    return;
  }
  const overlay = existing ?? document.createElement("div");
  overlay.id = "storage-busy";
  overlay.className = "storage-busy";
  overlay.setAttribute("role", "status");
  overlay.setAttribute("aria-live", "polite");
  overlay.setAttribute("aria-busy", "true");
  // Every caller's label already ends in its own "…" (it is written as a sentence, e.g.
  // `Fetching "X"…`) -- appending a second one here used to render "Fetching "X"……". Only add one
  // for the rare caller (backup/restore/duplicate) that passes a bare label with none.
  const label = storageBusy.label.endsWith("…") ? storageBusy.label : `${storageBusy.label}…`;
  overlay.innerHTML = `
    <div class="storage-busy__panel">
      <strong>${escapeHtml(label)}</strong>
      <p>${escapeHtml(storageBusy.detail)}</p>
      ${storageBusy.progress && measuredPercent(storageBusy.progress) !== null
        ? `<progress max="100" value="${measuredPercent(storageBusy.progress)}"></progress>`
        : storageBusy.operationId ? `<progress></progress>` : ""}
      ${storageBusy.operationId ? `<button class="btn btn-secondary" data-action="cancel-software"
        ${storageBusy.cancelling ? "disabled" : ""}>${storageBusy.cancelling ? "Cancelling…" : "Cancel"}</button>` : ""}
    </div>`;
  // Bind the lease identity to the rendered button. The overlay is reused across operations, so a
  // delayed click from an old DOM node must never read the mutable global and cancel a newer child.
  const renderedOperationId = storageBusy.operationId;
  overlay.querySelector('[data-action="cancel-software"]')?.addEventListener("click", async () => {
    if (!renderedOperationId || storageBusy?.operationId !== renderedOperationId || storageBusy.cancelling) return;
    const operationId = renderedOperationId;
    const beforeCancellation = storageBusy;
    storageBusy = { ...storageBusy, cancelling: true, label: "Cancelling software operation…",
      detail: "Stopping and cleaning up its incomplete work." };
    renderStorageBusy();
    const outcome = await requestSoftwareCancellation(
      () => invoke<boolean>("cancel_software_operation", { operationId }),
    );
    if (outcome.kind === "rejected" && storageBusy?.operationId === operationId) {
        storageBusy = { ...beforeCancellation, cancelling: false,
          detail: outcome.detail };
        renderStorageBusy();
    }
  });
  if (!existing) document.body.appendChild(overlay);
}

async function withStorageBusy<T>(
  vmId: string,
  label: string,
  work: () => Promise<T>,
  detail: string = DEFAULT_STORAGE_BUSY_DETAIL,
): Promise<T> {
  storageBusy = { vmId, label, detail };
  renderStorageBusy();
  try {
    return await work();
  } finally {
    storageBusy = null;
    renderStorageBusy();
    render();
  }
}

/**
 * Rename the phase shown by an in-flight `withStorageBusy` call, e.g. switching a software-stage
 * operation from "Downloading…" to "Preparing disc…" without a flicker of the overlay dropping
 * and reappearing between phases. A no-op if nothing is busy right now. `detail` is optional and
 * defaults to keeping whatever body text is already showing -- most phase changes only need a new
 * label.
 */
function setStorageBusyLabel(label: string, detail?: string): void {
  if (!storageBusy) return;
  storageBusy = { ...storageBusy, label, detail: detail ?? storageBusy.detail };
  renderStorageBusy();
}

function setSoftwareProgress(progress: StageProgress): void {
  if (!storageBusy?.operationId) return;
  storageBusy = { ...storageBusy, progress, detail: progressDetail(progress) };
  renderStorageBusy();
}

async function closeSoftwareCancellation(operationId: string | undefined): Promise<void> {
  if (operationId === undefined) return;
  const cancellationClosed = await invoke<boolean>("close_software_cancellation", { operationId });
  if (!cancellationClosed) throw new Error("__SHEEP_CANCELLED__");
  // Close the backend tombstone before removing the button. Both steps happen before the first
  // non-cancellable await, so a queued click either wins cancellation or sees no advertised
  // owner; it can never report accepted while link opening, attachment, or insertion continues.
  const currentBusy = storageBusy;
  if (currentBusy?.operationId === operationId) {
    storageBusy = {
      vmId: currentBusy.vmId,
      label: currentBusy.label,
      detail: currentBusy.detail,
      cancelling: false,
    };
    renderStorageBusy();
  }
}

async function withSoftwareProgress<T>(operationId: string, work: () => Promise<T>): Promise<T> {
  const unlisten = await listen<StageProgress>(`software-progress-${operationId}`, event => {
    setSoftwareProgress(event.payload);
  });
  try {
    await invoke("begin_software_operation", { operationId });
    if (storageBusy) {
      storageBusy = { ...storageBusy, operationId };
      renderStorageBusy();
    }
    try {
      return await work();
    } finally {
      await invoke("finish_software_operation", { operationId });
    }
  } finally {
    unlisten();
  }
}
let emulatorUnavailable = false;
/**
 * The last engine status the backend reported, kept for its #2529 identity warning: an engine
 * that is not identifiable as NewSheep stays usable, so the warning has to live somewhere that
 * persists until the user changes engines, not in a toast that is gone in seconds.
 */
let engineStatus: EmulatorStatus | null = null;
let pdfConverterBusy: "install" | "remove" | null = null;

async function runInstallPdfConverter(): Promise<void> {
  if (pdfConverterBusy) return;
  pdfConverterBusy = "install";
  render();
  showToast("Downloading and verifying PDF converter…", "info", 8000);
  try {
    engineStatus = await invoke<EmulatorStatus>("install_pdf_converter");
    showToast("PDF converter installed — future print jobs will save as PDF", "success", 6000);
  } catch (err) {
    showToast(`Could not install PDF converter: ${err}`, "error", 10000);
  } finally {
    pdfConverterBusy = null;
    render();
  }
}

async function promptPrintToHostPrinter(
  filePath: string,
  filename: string,
  vmId: string | null,
): Promise<void> {
  const printers = await invoke<string[]>("list_host_printers").catch(() => [] as string[]);
  const submit = (shell: ModalShell<string | null | undefined>) => {
    if (shell.isBlocked()) return;
    const select = shell.query<HTMLSelectElement>("#cups-printer-select");
    shell.resolveWith(selectedCupsPrinterFromSelect(select?.value ?? ""));
  };
  const chosenPrinter = await openModal<string | null | undefined>({
    id: "print-to-host-modal",
    title: "Print to macOS Printer",
    cancelValue: undefined,
    busy: () => storageBusy,
    body: renderPrintToHostModalBody({ filename, printers }),
    onSubmit: submit,
    wire: (shell) => {
      shell.query<HTMLElement>('[data-modal="print"]')?.addEventListener("click", () => submit(shell));
      return shell.query<HTMLSelectElement>("#cups-printer-select");
    },
  });
  if (chosenPrinter === undefined) return;
  try {
    await invoke("print_printed_file", {
      path: filePath,
      printerName: chosenPrinter,
      vmId,
    });
    const destLabel = chosenPrinter ?? "System Default Printer";
    showToast(`Sent "${filename}" to ${destLabel}`, "success", 5000);
  } catch (err) {
    showToast(`Could not print ${filename}: ${err}`, "error");
  }
}
/**
 * Whether developer-facing surfaces are shown: Diagnostics, the JIT controls, and the Inspector.
 *
 * Off by default. Both users in the review pass reached these and neither could use them; one
 * opened the Inspector, found ten tabs of an empty CPU debugger, and read it as the app being
 * broken. They are genuinely useful to the people who work on the emulator, so they are hidden
 * rather than removed. Owned by the backend so every window agrees.
 */
let developerToolsEnabled = false;

async function loadDeveloperTools(): Promise<void> {
  try {
    developerToolsEnabled = (await invoke("get_developer_tools")) as boolean;
  } catch {
    developerToolsEnabled = false;
  }
}
let quarantineDetected = false;
/**
 * The size of a new installation target, read from the backend rather than written into copy.
 *
 * It used to appear as a literal in three wizard sentences, all of which had to change together
 * when the number moved. Falls back to the shipped value only if the read fails, so the wizard
 * still says something rather than a blank.
 */
let nativeSystemDiskChoices: readonly number[] = FALLBACK_SYSTEM_DISK_GIB_CHOICES;
/** App Settings window state. Its own window, so its own copy -- see the module boundary note. */
let appSettingsEngine: EmulatorEngineStatus | null = null;
let appSettingsLibrary: { path: string; exists: boolean } | null = null;
let appSettingsCache: StagedCacheStatus | null = null;
let appSettingsClearing = false;
let settingsUnclassicRuntimeAvailable: boolean | null = null;
const unclassic = unclassicSettings(async (action) => {
  switch (action) {
    case "status":
      return await invoke<UnclassicRuntimeStatus>("unclassic_runtime_status");
    case "install": {
      showToast("Downloading and verifying UnClassic Linux Runtime…", "info", 8000);
      const status = await invoke<UnclassicRuntimeStatus>("install_unclassic_runtime");
      showToast("UnClassic Linux Runtime installed", "success", 6000);
      return status;
    }
    case "remove": {
      const status = await invoke<UnclassicRuntimeStatus>("remove_unclassic_runtime");
      showToast("Removed UnClassic Linux Runtime", "success", 6000);
      return status;
    }
  }
}, render);

function appSettingsContext(): AppSettingsContext {
  return {
    unclassic: unclassic.view,
    engine: appSettingsEngine,
    library: appSettingsLibrary,
    expertMode: developerToolsEnabled,
    quarantineDetected,
    stagedCache: appSettingsCache,
    clearingCache: appSettingsClearing,
  };
}

async function refreshAppSettings(): Promise<void> {
  try {
    appSettingsEngine = await invoke<EmulatorEngineStatus>("check_emulator_status");
  } catch {
    appSettingsEngine = { found: false, path: "", detail: "Could not check for SheepShaver." };
  }
  try {
    appSettingsLibrary = await invoke<{ path: string; exists: boolean }>("library_location");
  } catch {
    appSettingsLibrary = null;
  }
  try {
    appSettingsCache = await invoke<StagedCacheStatus>("staged_cache_status");
  } catch {
    appSettingsCache = null;
  }
  render();
}

const APP_SETTINGS_LABEL = "app-settings";

/**
 * In flight, so a second request while the first is still creating the window waits for it
 * rather than racing it into "a window with label `app-settings` already exists".
 */
let appSettingsOpening: Promise<void> | null = null;

async function focusAppSettings(): Promise<boolean> {
  const existing = await WebviewWindow.getByLabel(APP_SETTINGS_LABEL);
  if (!existing) return false;
  try {
    await existing.show();
    await existing.unminimize();
    await existing.setFocus();
  } catch {
    showToast("Settings is already open, but macOS could not bring it forward.", "error");
  }
  return true;
}

async function openAppSettingsWindow(): Promise<void> {
  if (appSettingsOpening) return appSettingsOpening;
  appSettingsOpening = (async () => {
    if (await focusAppSettings()) return;
    try {
      const win = new WebviewWindow(APP_SETTINGS_LABEL, {
        url: "index.html?appsettings=1",
        title: "SheepStation Settings",
        width: 640,
        height: 560,
        resizable: true,
        minWidth: 520,
        minHeight: 420,
        maximizable: false,
      });
      win.once("tauri://error", async (event) => {
        // The window already existing is not a failure -- it is the outcome the caller
        // wanted. Only report something the user can act on.
        if (await focusAppSettings()) return;
        showToast(`Failed to open Settings: ${String(event.payload)}`, "error");
      });
    } catch (e) {
      if (await focusAppSettings()) return;
      showToast(`Failed to open Settings: ${e}`, "error");
    }
  })().finally(() => {
    appSettingsOpening = null;
  });
  return appSettingsOpening;
}

let statusPollInterval: ReturnType<typeof setInterval> | null = null;

async function loadScreenshots() {
  for (const vm of vms) {
    try {
      const src = (await invoke("get_vm_screenshot", { id: vm.id })) as string | null;
      if (src) {
        vmScreenshots.set(vm.id, src);
      }
    } catch {
      // No screenshot available
    }
  }
}

let screenshotCounter = 0;
let screenshotInProgress = false;

/**
 * #2979: when a Mac stops, ask the supervisor whether its start was refused because the bounded
 * boot-admission wait ran out. The supervisor records that at reap time from the launcher's
 * timeout line (or, failing that, its timeout exit status before admission), so a window that
 * missed the `launch-queue` events still gets the specific message instead of a plain "stopped".
 */
async function noteAdmissionTimeout(id: string): Promise<void> {
  const refused = await invoke<LaunchQueueState | null>("get_launch_admission_timeout", { id }).catch(() => null);
  // The supervisor's record belongs to the run that just stopped (it is reset at every spawn), so
  // its absence also clears an older refusal this window still holds.
  if (!refused) {
    admissionTimeoutByVm.delete(id);
    return;
  }
  admissionTimeoutByVm.set(id, refused);
  if (isSettingsWindow) return;
  const name = vms.find((vm) => vm.id === id)?.name ?? "This Mac";
  const view = admissionTimeoutView(name, refused);
  errorBanner = `${view.heading}. ${view.copy}`;
  errorBannerVmId = id;
}

// #3689: the transition logic lives in shared/running-poll.ts so it can be exercised directly;
// these effects are exactly what this poll did inline before.
const runningPoller = new RunningPoller({
  query: queryRunning,
  current: () => runningVmIds,
  effects: {
    started: (id) => { admissionTimeoutByVm.delete(id); },
    stopped: async (id) => {
      toolsAfterInstall.clear(id);
      await noteAdmissionTimeout(id);
      guestVmRuntimeStatusByVm.clear(id);
      launchQueueByVm.delete(id);
      shutdownStalls.clear(id);
      hangWatches.clear(id);
      consoleFrontAppByVm.delete(id);
      sdl3HostAudioQuietByVm.delete(id);
      sdl3FullscreenByVm.delete(id);
      sdl3SeamlessByVm.delete(id);
      mediaCaptureByVm.delete(id);
      sdl3ResolutionLocked.delete(id);
      sdl3MouseGrabbedByVm.delete(id);
      sdl3CpuPctByVm.delete(id);
      sdl3LastChromeJsonByVm.delete(id);
      sdl3WindowTitleByVm.delete(id);
      sdl3RestoredFrameVms.delete(id);
      sdl3ResizeSessions.clear(id);
      sdl3ResizeStateByVm.delete(id);
      sdl3GuestScreens.clear(id);
      sdl3FrontAppInFlight.delete(id);
      sleepingVmIds.delete(id);
      unclassicDiskAttachedVmIds.delete(id);
      consoleActivityLastByVm.delete(id);
      for (const kind of ["system", "exchange", "optical"] as const) {
        consoleDeviceActivitySnapshot.delete(`${id}:${kind}`);
      }
      vdeLaunchNoticesByVm.delete(id);
      invalidateMachineTypeStatus(id);
      vmMediaHealth.delete(id);
      if (selectedVmId === id) {
        syncAdmissionCountdown();
      }
      if (!isSettingsWindow) await emit("vm-running-state", { id, running: false });
    },
    changed: async (next) => {
      const startedIds = [...next].filter((id) => !runningVmIds.has(id));
      runningVmIds = next;
      for (const id of startedIds) {
        invalidateMachineTypeStatus(id);
        void refreshMediaCaptureStatus(id);
      }
      if (runningVmIds.size === 0) {
        vms = await loadVms();
        await loadScreenshots();
      }
      if (currentView === "library" || currentView === "settings") render();
    },
  },
});

async function pollRunningStatus() {
  // A failed query keeps the last known set and changes nothing, as checkRunning() always did.
  const polled = await runningPoller.poll();
  const newRunning = polled?.running ?? new Set(runningVmIds);
  const changed = polled?.changed ?? false;

  const statusVmId = selectedVmId;
  if (statusVmId && newRunning.has(statusVmId)) {
    const statusChanged = await refreshGuestVmRuntimeStatus(statusVmId);
    // #3013: one cheap supervisor read per poll for the front Mac; never stops it.
    const stallChanged = await refreshShutdownWatch(statusVmId);
    if (selectedVmId === statusVmId && (statusChanged || stallChanged)) {
      if (currentView === "library" || currentView === "settings") {
        render();
      }
    }
    void refreshMediaCaptureStatus(statusVmId);
  }

  // Keep the front Mac's writable volumes fresh enough for the Mac menu to be honest
  // about the Work Disk, without a per-poll round trip into the emulator.
  if (selectedVmId && (changed || ++writableVolumesCounter >= 3)) {
    writableVolumesCounter = 0;
    const vmId = selectedVmId;
    const before = JSON.stringify(writableVolumesFor(vmId));
    await refreshWritableVolumes(vmId);
    if (selectedVmId === vmId && JSON.stringify(writableVolumesFor(vmId)) !== before) {
      const vm = vms.find((candidate) => candidate.id === vmId);
      if (currentView === "library" && vm && runningVmIds.has(vmId) && document.querySelector(".sdl3-running-panel")) {
        updateConsoleWorkDisk(document, workDiskStatusText(vm, true), () => {
          const menu = openWorkDiskMenu;
          if (menu?.vmId === vmId && !menu.refresh(menu.html())) openWorkDiskMenu = null;
        }, () => void syncMacMenu());
      } else {
        render();
      }
    }
  }

  // Auxiliary Configuration windows only need the running/stopped transition above.
  // The Library owns shared inspector polling, SDL3 title/frame sync, and screenshot capture.
  if (isSettingsWindow) return;

  let sdl3LibraryNeedsRender = false;
  for (const id of newRunning) {
    void restoreSdl3WindowFrame(id);
    const vm = vms.find((candidate) => candidate.id === id);
    if (vm) void pollSdl3FrontApp(vm);
    try {
      const statsRaw = await invoke<string>("rpc_get_stats", { id });
      const cpuPct = parseSdl3CpuPercent(statsRaw);
      if (cpuPct != null && sdl3CpuPctByVm.get(id) !== cpuPct) {
        sdl3CpuPctByVm.set(id, cpuPct);
        if (currentView === "library" && selectedVmId === id) {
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
    render();
  }
  if (selectedVmId && newRunning.has(selectedVmId)) {
    void refreshVdeLaunchReport(selectedVmId);
    const selectedSdl3Id = selectedVmId;
    await invoke<LaunchQueueState | null>("get_launch_queue_state", { id: selectedSdl3Id })
      .then((queue) => {
        if (applyLaunchQueue(selectedSdl3Id, queue) && currentView === "library") render();
      })
      .catch(() => false);
  }

  // Capture live screenshots every ~10s for all running VMs (guarded against reentrancy)
  if (runningVmIds.size > 0 && !screenshotInProgress && ++screenshotCounter >= 5) {
    screenshotCounter = 0;
    screenshotInProgress = true;
    for (const id of runningVmIds) {
      try {
        const src = (await invoke("get_vm_screenshot", { id })) as string | null;
        if (src) vmScreenshots.set(id, src);
      } catch { /* the guest display may not have painted a frame yet */ }
    }
    screenshotInProgress = false;
    if (currentView === "library") render();
  }
}

function triggerVmAction(action: string, vmId: string) {
  const button = document.createElement("button");
  button.dataset.action = action;
  button.dataset.id = vmId;
  void handleAction({ target: button } as unknown as Event);
}

/**
 * Leave the wizard, confirming first if there is work to lose.
 *
 * Every other modal-feeling surface in this app honours Escape -- the FAQ, both Console decision
 * panels, the actions menu -- and the wizard did not, so the one flow a new user is most likely to
 * want out of was the one that trapped them. It can also represent several minutes of choosing a
 * ROM and validating media, so past the first step it asks.
 */
async function cancelWizard(): Promise<void> {
  if (wizardBusy) return; // a create is in flight; its own controls are already disabled
  const hasProgress = wizardHasProgress(wizardStep, wizardState);
  // With a bare confirm() this guard always answered "no", so a wizard that had ANY progress
  // could not be cancelled at all -- not by the button and not by Escape (#1015). The one flow a
  // new user is most likely to want out of was the one that trapped them.
  if (hasProgress && !await askConfirm({
    id: "cancel-wizard-confirm",
    title: "Discard This Setup?",
    confirmLabel: "Discard",
    cancelLabel: "Keep Setting Up",
    destructive: true,
    busy: () => storageBusy,
    body: `
      <p>The choices you have made here will not be saved.</p>
      <p class="ss-text-muted">Nothing that already exists on your Mac is changed.</p>`,
  })) return;
  await finishSetupAssistant();
}

async function focusHelpWindow(): Promise<boolean> {
  const existing = await WebviewWindow.getByLabel("help");
  if (!existing) return false;
  await existing.show();
  await existing.unminimize();
  await existing.setFocus();
  return true;
}

let helpOpening: Promise<void> | null = null;
/** One independent Help window, shared by every Help button in the app. */
async function showHelpWindow(): Promise<void> {
  if (helpOpening) return helpOpening;
  helpOpening = openHelpWindow().finally(() => { helpOpening = null; });
  return helpOpening;
}

let acknowledgementsOpening = false;

async function showAcknowledgementsModal(): Promise<void> {
  const existing = document.getElementById("acknowledgements-modal");
  if (existing) {
    existing.querySelector<HTMLElement>('[data-modal="ack-search"], [data-modal="close"]')?.focus();
    return;
  }
  if (acknowledgementsOpening) return;
  if (document.querySelector(".modal-overlay") !== null) {
    showToast("Close the open dialog before opening Third-Party Acknowledgements.", "info");
    return;
  }

  acknowledgementsOpening = true;
  let data: ThirdPartyAcknowledgements;
  try {
    data = await invoke<ThirdPartyAcknowledgements>("get_third_party_acknowledgements");
  } catch (err) {
    data = {
      packaged: false,
      credits: null,
      readme: null,
      manifest: null,
      warnings: [`Could not load third-party acknowledgements: ${String(err)}`],
      fallbackMessage:
        "See COPYING, COPYRIGHT, CREDITS.md, and SheepStation/DEVELOPMENT.md in the source repository.",
    };
  } finally {
    acknowledgementsOpening = false;
  }

  // Re-check after the async IPC call so we never stack two overlays (Escape is shared across .modal-overlay).
  if (document.querySelector(".modal-overlay") !== null) {
    if (!document.getElementById("acknowledgements-modal")) {
      showToast("Close the open dialog before opening Third-Party Acknowledgements.", "info");
    }
    return;
  }

  await openModal<"closed">({
    id: "acknowledgements-modal",
    title: "Third-Party Acknowledgements",
    body: renderAcknowledgementsBody(data),
    panelClass: "modal-panel--wide",
    cancelValue: "closed",
    // Read-only viewer protects no storage mutation; storageBusy must never trap Close/Esc.
    busy: () => null,
    wire(shell) {
      const search = shell.query<HTMLInputElement>('[data-modal="ack-search"]');
      const packages = shell.query<HTMLElement>('[data-modal="ack-packages"]');
      const status = shell.query<HTMLElement>('[data-modal="ack-search-status"]');
      if (search && packages && data.manifest) {
        const manifest = data.manifest;
        search.addEventListener("input", () => {
          packages.innerHTML = renderAcknowledgementsPackagesHtml(manifest, search.value);
          if (status) {
            status.textContent = renderAcknowledgementsSearchStatus(manifest, search.value);
          }
        });
      }
      const closeBtn = wireModalChoice(shell, "close", "closed");
      return search ?? closeBtn;
    },
  });
}

async function openHelpWindow(): Promise<void> {
  try {
    if (await focusHelpWindow()) return;
    const help = new WebviewWindow("help", {
      url: "index.html?help=1",
      title: "SheepStation Help",
      width: 960,
      height: 720,
      minWidth: 640,
      minHeight: 320,
      resizable: true,
    });
    await new Promise<void>((resolve) => {
      void help.once("tauri://created", () => resolve());
      void help.once("tauri://error", async (event) => {
        // Another WebView can win the same-label creation race. Its existing
        // Help window is the requested result, not a failure to show the user.
        try {
          if (!await focusHelpWindow()) showToast(`Failed to open Help: ${String(event.payload)}`, "error");
        } catch (err) {
          showToast(`Failed to open Help: ${err}`, "error");
        } finally { resolve(); }
      });
    });
  } catch (err) {
    showToast(`Failed to open Help: ${err}`, "error");
  }
}

/**
 * One decision panel over the Console: the close choice or the Power choice.
 *
 * Markup and key routing come from `shared/console-decisions.ts` (unit-tested). This owns only
 * the overlay, focus hand-back and listeners. `attr` is the data attribute carrying each
 * choice's value, which the webview specs click.
 */
function showConsoleDecision<T extends string>(options: {
  id: string;
  titleId: string;
  descriptionId: string;
  html: string;
  attr: "closeDecision" | "powerDecision";
  initialFocus: T;
  /** The control that opened the panel; see rememberOpener. Absent for the window-close panel. */
  opener?: HTMLElement | null;
}): Promise<T> {
  document.getElementById(options.id)?.remove();
  const selectorAttr = options.attr === "closeDecision" ? "data-close-decision" : "data-power-decision";
  return new Promise((resolve) => {
    let settled = false;
    // The Power button's click handler still sees <body> as activeElement in this WebKit, so
    // the caller passes the button (#2573); the selector fallback survives a Console re-render.
    const returnFocus = rememberOpener(options.opener);
    const overlay = document.createElement("div");
    overlay.id = options.id;
    overlay.className = "modal-overlay console-close-overlay";
    overlay.setAttribute("role", "dialog");
    overlay.setAttribute("aria-modal", "true");
    overlay.setAttribute("aria-labelledby", options.titleId);
    overlay.setAttribute("aria-describedby", options.descriptionId);
    overlay.innerHTML = options.html;
    document.body.appendChild(overlay);

    const finish = (decision: T) => {
      if (settled) return;
      settled = true;
      overlay.classList.add("console-close-overlay--leaving");
      document.removeEventListener("keydown", onKeyDown);
      setTimeout(() => {
        overlay.remove();
        // A cancelled confirmation or failed lifecycle command leaves this
        // WebView alive, so never strand keyboard focus on a removed modal.
        // On success the imminent view destruction simply cancels this work.
        returnFocus.find()?.focus();
      }, 120);
      resolve(decision);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      const controls = [...overlay.querySelectorAll<HTMLButtonElement>("button:not([disabled])")];
      const action = decisionKeyAction(
        event.key,
        event.shiftKey,
        controls.indexOf(document.activeElement as HTMLButtonElement),
        controls.length,
      );
      if (action.kind === "none") return;
      event.preventDefault();
      if (action.kind === "cancel") finish("cancel" as T);
      else if (action.kind === "activate") finish(controls[action.index].dataset[options.attr] as T);
      else controls[action.index].focus();
    };
    document.addEventListener("keydown", onKeyDown);
    overlay.addEventListener("click", (event) => {
      const button = (event.target as HTMLElement).closest<HTMLButtonElement>(`[${selectorAttr}]`);
      if (button) finish(button.dataset[options.attr] as T);
      else if (event.target === overlay) finish("cancel" as T);
    });
    overlay.querySelector<HTMLButtonElement>(`[${selectorAttr}="${options.initialFocus}"]`)?.focus();
  });
}

function showConsoleCloseDecision(
  vm: VmProfile,
  options?: { canRestart?: boolean },
): Promise<ConsoleCloseDecision> {
  return showConsoleDecision<ConsoleCloseDecision>({
    id: "console-close-modal",
    titleId: "console-close-title",
    descriptionId: "console-close-description",
    html: renderConsoleCloseDecision(vm.name, options),
    attr: "closeDecision",
    initialFocus: "keep-running",
  });
}

/** Ask a supported New World Mac to restart in-process and fence stale runtime receipts until it rebinds. */
async function requestGuestRestart(id: string): Promise<void> {
  const runId = await invoke<number>("request_guest_restart", { id });
  if (id) guestVmRuntimeStatusByVm.restartPending(id, runId);
  showToast("Restart requested…", "info", 5000);
}

/** Sleep or wake a running Mac (#46), from the Power panel or the Actions menu. */
async function setMacSleep(id: string, wantSleep: boolean): Promise<void> {
  try {
    const sleeping = await invoke<boolean>("set_vm_sleep", { id, sleeping: wantSleep });
    if (sleeping) {
      sleepingVmIds.add(id);
    } else {
      sleepingVmIds.delete(id);
      unclassicDiskAttachedVmIds.delete(id);
    }
    render();
  } catch (err) {
    console.error(`Failed to ${wantSleep ? "sleep" : "wake"} Mac:`, err);
    showToast(
      `Couldn't ${wantSleep ? "put this Mac to sleep" : "wake this Mac"}: ${err}`,
      "error",
      6000,
    );
  }
}

function showConsolePowerDecision(vm: VmProfile, opener?: HTMLElement | null): Promise<ConsolePowerDecision> {
  return showConsoleDecision<ConsolePowerDecision>({
    id: "console-power-modal",
    titleId: "console-power-title",
    descriptionId: "console-power-description",
    html: renderConsolePowerDecision(vm.name, canRestartMac(vm), sleepingVmIds.has(vm.id)),
    attr: "powerDecision",
    // Power choices all mutate guest lifecycle; Cancel is the safe initial focus.
    initialFocus: "cancel",
    opener,
  });
}

/**
 * Put a menu on screen with the keyboard and focus behaviour a menu is required to have.
 *
 * Extracted so the status bar's per-device menus reuse this rather than growing a second
 * implementation: arrow keys, Home/End, Escape, Tab-to-close, click-outside, and focus
 * returned to whatever opened it. A second copy is how two menus drift apart.
 */
function openContextMenu(options: {
  x: number;
  y: number;
  label: string;
  html: string;
  alignRight?: boolean;
  vmId?: string;
  /** The button that opened the menu. Pass it: during a click activeElement is <body>. */
  opener?: HTMLElement | null;
}): (html: string) => boolean {
  const returnFocus = rememberOpener(options.opener);
  document.getElementById("context-menu")?.remove();
  openWorkDiskMenu = null;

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

  const dismiss = (ev: Event) => {
    if (!menu.contains(ev.target as Node)) closeMenu(false);
  };
  const dismissOnEscape = (ev: KeyboardEvent) => {
    if (ev.key === "Escape") closeMenu(true);
  };
  const closeMenu = (restoreFocus: boolean) => {
    menu.remove();
    if (openWorkDiskMenu?.refresh === refresh) openWorkDiskMenu = null;
    document.removeEventListener("click", dismiss);
    document.removeEventListener("keydown", dismissOnEscape);
    // The trigger said aria-expanded="true" while this was open (#2573); say it closed. find()
    // reaches the re-rendered button too, whose template already says "false".
    const trigger = returnFocus.find();
    setPopupExpanded(trigger, false);
    if (restoreFocus) trigger?.focus();
  };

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

    // Explanation rows are readable menu items but not keyboard focus stops.
    items = Array.from(menu.querySelectorAll<HTMLElement>("[data-action]:not([disabled])"));
    for (const btn of items) {
      if (!btn.getAttribute("role")?.startsWith("menuitem")) btn.setAttribute("role", "menuitem");
      btn.addEventListener("click", (ev) => {
        closeMenu(true);
        handleAction(ev);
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
  setTimeout(() => document.addEventListener("click", dismiss), 0);
  // The device buttons render aria-haspopup="menu" aria-expanded="false"; until #2573 nothing
  // ever set "true", so VoiceOver announced every open menu's button as collapsed.
  setPopupExpanded(returnFocus.opener, true);
  items[0]?.focus();
  return refresh;
}

/** The status bar's per-device menu: one device's whole lifecycle, and why not when it cannot. */
function showDeviceMenu(kind: DeviceKind, vmId: string, trigger: HTMLElement): void {
  const vm = vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const html = () => {
    const status = writableVolumesFor(vmId);
    const view = {
      running: runningVmIds.has(vmId),
      hasWorkDisk: status?.hasWorkDisk ?? false,
      workDiskOnTheMac: Boolean(workDiskVolume(vmId)?.present),
      writableVolumesSupported: status?.supported ?? true,
      unclassicDiskAttached: runningVmIds.has(vmId) && unclassicDiskAttachedVmIds.has(vmId),
      guestTools: guestToolsReadinessFor(vm),
    };
    return renderDeviceMenuHtml(deviceMenu(kind, vm, view), deviceMenuMechanism(kind, vm, view), vmId);
  };
  if (kind === "optical" && !guestToolsStatusByVm.has(vmId)) void refreshGuestToolsStatus(vmId, false);

  const rect = trigger.getBoundingClientRect();
  const refresh = openContextMenu({
    x: rect.left,
    y: rect.top,
    label: `${DEVICE_NAMES[kind]} for ${vm.name}`,
    html: html(),
    vmId,
    opener: trigger,
  });
  if (kind === "work-disk") openWorkDiskMenu = { vmId, html, refresh };
}

function showVmActionsMenu(
  x: number,
  y: number,
  vmId: string,
  vmName: string,
  includePower = true,
  alignRight = false,
  opener?: HTMLElement | null,
) {
  // Passed by the caller: a click handler sees <body> as activeElement here (#2573), which also
  // left the same-button toggle below unable to recognise its own trigger.
  const returnFocus = rememberOpener(opener);
  const existing = document.getElementById("context-menu");
  if (existing) {
    const isSameTrigger =
      returnFocus.opener?.dataset.action === "vm-actions" && existing.dataset.vmId === vmId;
    if (closeActiveVmActionsMenu) closeActiveVmActionsMenu(false);
    else existing.remove();
    if (isSameTrigger) return;
  }

  const isRunning = runningVmIds.has(vmId);
  const vmForMenu = vms.find((vm) => vm.id === vmId);
  const hasUnresolvedVolumeOwnership = Boolean(
    vmForMenu?.writable_volumes?.some(
      (volume) => volume.handover_dir || volume.retained_handover_dir,
    ),
  );
  // Installer + fresh-target-disk on-ramp (#446/#457): once the guest has finished
  // installing onto the target partition, this switches the VM to boot it directly
  // instead of re-launching the installer every time. Blocked while running: flipping
  // this mid-install (before Setup actually finishes) would make the NEXT launch boot
  // a possibly-empty/half-installed target instead of the installer, with no warning.
  const canMarkInstalled =
    !isRunning &&
    ((vmForMenu?.storage_topology === "native-separate-v1" &&
      vmForMenu.newworld_boot_role === "installer") ||
     (vmForMenu?.installed_partition != null &&
      vmForMenu.active_boot_partition !== vmForMenu.installed_partition));
  setPopupExpanded(returnFocus.opener, true);
  const menu = document.createElement("div");
  menu.id = "context-menu";
  menu.className = "context-menu";
  menu.dataset.vmId = vmId;
  menu.setAttribute("role", "menu");
  menu.setAttribute("aria-label", `Actions for ${vmName}`);
  const powerItems = (vmForMenu ? powerActions(vmForMenu, isRunning, sleepingVmIds.has(vmId)) : [])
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
    ${/* The Library keeps three primary actions in both states. Power remains
         available here without adding another row to its compact action column. */""}
    ${!includePower && isRunning ? `${powerItems}<div class="context-menu__sep"></div>` : ""}
    ${includePower ? `<button class="context-menu__item" data-action="settings" data-id="${escapeAttr(vmId)}">${workspaceIcon("settings", 16)} Mac Settings…</button>
      <div class="context-menu__sep"></div>` : ""}
    ${canMarkInstalled
      ? `<button class="context-menu__item" data-action="mark-installed" data-id="${escapeAttr(vmId)}" title="${vmForMenu?.storage_topology === "native-separate-v1" ? "Start this Mac from the disk Mac OS was installed on. The installer stays available for repair." : "Back up this Mac's disk, then start from the installed system next time."}">${workspaceIcon("check", 16)} Finish Installation…</button>
         <div class="context-menu__sep"></div>`
      : ""}
    <button class="context-menu__item" data-action="rename" data-id="${escapeAttr(vmId)}">${workspaceIcon("rename", 16)} Rename…</button>
    <button class="context-menu__item" data-action="duplicate" data-id="${escapeAttr(vmId)}" data-name="${escapeAttr(vmName)}">${workspaceIcon("duplicate", 16)} Duplicate</button>
    <button class="context-menu__item" data-action="reveal" data-id="${escapeAttr(vmId)}">${workspaceIcon("shared-folder", 16)} Show Files</button>
    <div class="context-menu__sep"></div>
    ${developerToolsEnabled ? `<button class="context-menu__item" data-action="open-inspector" data-id="${escapeAttr(vmId)}">${workspaceIcon("activity", 16)} Inspector</button>` : ""}
    <button class="context-menu__item" data-action="bug-report" data-id="${escapeAttr(vmId)}">${workspaceIcon("bug", 16)} Create Bug Report…</button>
    <div class="context-menu__sep"></div>
    <button class="context-menu__item context-menu__item--danger" data-action="delete" data-id="${escapeAttr(vmId)}" ${hasUnresolvedVolumeOwnership ? "disabled" : ""} title="${hasUnresolvedVolumeOwnership ? "Put back every handed-over volume, then retry or explicitly discard every saved host change before deleting this Mac." : "Deletes this Mac and the disks it owns. Disk images attached from elsewhere are not deleted."}">${workspaceIcon("trash", 16)} Delete</button>
  `;
  document.body.appendChild(menu);

  const bounds = menu.getBoundingClientRect();
  const left = alignRight ? x - bounds.width : x;
  menu.style.left = `${Math.max(8, Math.min(left, window.innerWidth - bounds.width - 8))}px`;
  menu.style.top = `${Math.max(8, Math.min(y, window.innerHeight - bounds.height - 8))}px`;

  const dismiss = (ev: Event) => {
    if (!menu.contains(ev.target as Node)) {
      closeMenu(false);
    }
  };
  const dismissOnEscape = (ev: KeyboardEvent) => {
    if (ev.key === "Escape") {
      closeMenu(true);
    }
  };
  const closeMenu = (restoreFocus: boolean) => {
    menu.remove();
    document.removeEventListener("click", dismiss);
    document.removeEventListener("keydown", dismissOnEscape);
    const trigger = returnFocus.find();
    setPopupExpanded(trigger, false);
    if (restoreFocus) trigger?.focus();
    if (closeActiveVmActionsMenu === closeMenu) closeActiveVmActionsMenu = null;
  };
  closeActiveVmActionsMenu = closeMenu;
  const menuItems = Array.from(menu.querySelectorAll<HTMLElement>("[data-action]"));
  menuItems.forEach((btn) => {
    btn.setAttribute("role", "menuitem");
    btn.addEventListener("click", (ev) => {
      closeMenu(true);
      handleAction(ev);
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
  setTimeout(() => document.addEventListener("click", dismiss), 0);
  menuItems[0]?.focus();
}

function showContextMenu(e: MouseEvent, vmId: string, vmName: string) {
  // The right-clicked row is the opener; it has no aria-haspopup, so setPopupExpanded leaves it.
  showVmActionsMenu(e.clientX, e.clientY, vmId, vmName, true, false, e.currentTarget as HTMLElement | null);
}

async function selectLibraryMacWithoutBoot(id: string): Promise<void> {
  vms = await loadVms();
  revealLibraryMac(id);
  currentView = "library";
  await loadVmPrefs(id);
  render();
  void syncMacMenu();
}

async function drainPendingOpenPaths(): Promise<void> {
  const paths = await invoke<string[]>("take_pending_open_paths").catch(() => []);
  if (paths.length) {
    await handleFileDrop(paths);
  }
}

async function handleFileDrop(paths: string[]) {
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
          busy: () => storageBusy,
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

    const path = classified.path;
    const basename = classified.basename;
    const extension = classified.extension;
    const onRomStep = currentView === "wizard" && wizardStep === 1;
    const onStorageStep = currentView === "wizard" && wizardStep === 2;
    const romExtensions = new Set([".rom", ".bin", ".img"]);
    const diskExtensions = new Set([".dsk", ".img", ".hfv", ".image"]);
    const cdExtensions = new Set([".iso", ".toast", ".cdr", ".dmg"]);

    if (basename.endsWith("_prefs") || basename.includes("sheepshaver_prefs") || basename.includes("prefs")) {
      try {
        const name = basename.replace("_prefs", "").replace(".", " ") || "Imported Mac";
        await invoke("import_from_prefs", { prefsPath: path, name: `Imported: ${name}` });
        vms = await loadVms();
        currentView = "library";
        render();
        showToast("Mac imported from prefs file", "success");
      } catch (err) {
        showToast(explainedErrorText("Import failed.", explainImportSettingsError(err)), "error");
      }
    } else if (onRomStep && romExtensions.has(extension)) {
        wizardState.romPath = path;
        try {
          const info = (await invoke("verify_rom", { path })) as RomInfo;
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = info.status as "" | "verified" | "accepted" | "error";
          wizardState.romName = info.name;
        } catch {
          if (wizardState.romPath !== path) return;
          wizardState.romStatus = "accepted";
        }
        render();
        showToast("ROM file dropped", "info");
    } else if (onStorageStep && wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "existing" && diskExtensions.has(extension)) {
        wizardState.targetDiskPath = path;
        await validateNewWorldSystemDisk(path);
        showToast("New World system disk dropped", "info");
    } else if (onStorageStep && wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "create" && cdExtensions.has(extension)) {
        wizardState.diskMode = "existing";
        wizardState.diskPath = path;
        await validateNewWorldMedia(path);
        showToast("New World installer dropped", "info");
    } else if (onStorageStep && wizardState.machineTarget === "oldworld" && diskExtensions.has(extension)) {
        wizardState.diskMode = "existing";
        wizardState.diskPath = path;
        render();
        showToast("Disk image dropped", "info");
    } else if (onStorageStep && wizardState.machineTarget === "oldworld" && cdExtensions.has(extension)) {
          wizardState.cdPath = path;
          render();
        showToast("CD image dropped", "info");
    } else if (currentView === "library") {
      // A selection change can await preferences before it repaints. Target
      // the row the user actually sees, even during that transition.
      const target = chooseDropTargetVm({
        vms: visibleLibraryMacs(),
        runningVmIds,
        selectedVmId: document.querySelector<HTMLElement>('.vm-row[aria-selected="true"]')?.dataset.id ?? null,
        filtered: Boolean(libraryQuery.trim()) || libraryTargetFilter !== "all",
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

/** #3013 part 3: ask about each stopped library Mac whose Software Update schedule is still on. */
let softwareUpdateOffersAsked = false;
async function offerSoftwareUpdateChanges(): Promise<void> {
  // Once per Library window. The backend also skips Macs deferred ("Not Now") in this app
  // process, so a reopened Library does not ask about them again until the next launch.
  if (softwareUpdateOffersAsked) return;
  softwareUpdateOffersAsked = true;
  const offers = await invoke<ScheduleOffer[]>("software_update_offers").catch(() => []);
  if (!offers.length) return;
  await runSoftwareUpdateOffers(offers, {
    // The disk scan or a preceding offer may have outlasted the stopped state.
    canAsk: (id) => !pendingStarts.has(id) && !runningVmIds.has(id),
    ask: (offer) => {
      const copy = offerCopy(offer);
      return openModal<OfferAnswer>({
        id: "software-update-offer",
        title: copy.title,
        body: `${copy.body}${renderOfferActions()}`,
        // Escape, the close button or a backdrop click change nothing: the same as Not Now.
        cancelValue: "not-now",
        busy: () => storageBusy,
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

async function init() {
  // Help owns its document and must not initialize a second Library, its
  // polling, or its application-wide render listeners.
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
  // The Runs window (#2207, ?runs=1) is NOT the Library. It branches before anything below:
  // the global developer-tools-changed listener calls render(), which in a window whose
  // currentView defaults to "library" would replace the board with a working second Library
  // (Start, wizard, import) with no status poll and no close guard. The window owns its own
  // listener instead (runs/window.ts).
  if (new URLSearchParams(window.location.search).get("runs")) {
    renderRunsWindow();
    return;
  }
  try {
    // The wizard offers these sizes, and the wizard lives in the Library window -- so this is
    // read here. The backend owns the list and refuses any other size at create time.
    nativeSystemDiskChoices = acceptSystemDiskChoices(await invoke<unknown>("native_system_disk_choices"));
    wizardState.systemDiskGiB = normalizeSystemDiskGiB(wizardState.systemDiskGiB, nativeSystemDiskChoices);
  } catch { /* keep the shipped list rather than showing nothing */ }
  await bindMenuCommands();
  listen("developer-tools-changed", (event) => {
    const enabled = (event.payload as { enabled?: boolean })?.enabled;
    if (typeof enabled !== "boolean" || enabled === developerToolsEnabled) return;
    developerToolsEnabled = enabled;
    // A hidden section must not stay on screen just because it was open when the setting changed.
    if (!enabled && settingsSection === "debug") settingsSection = "general";
    render();
  });

  vms = await loadVms();
  runningVmIds = await checkRunning();
  try {
    const sleepingIds = await invoke<string[]>("get_sleeping_vms");
    sleepingVmIds.clear();
    for (const id of sleepingIds) {
      if (runningVmIds.has(id)) sleepingVmIds.add(id);
    }
  } catch {
    /* keep empty sleep state if backend has none yet */
  }

  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") {
    // WHY inject at the asynchronous command boundary: a missing emulator is
    // easy to reproduce but cannot then prove Retry recovery with the same
    // build. One bounded rejection exercises the production catch, durable
    // banner, and next real launch without replacing either side of that flow.
    window.addEventListener("ns-ui-test-fail-next-launch", () => {
      uiTestLaunchFailuresRemaining = 1;
    });
    // Bounded packaged-WebView seam for cancellation refusal states. The real busy/progress
    // controller and real backend lease are used; only the long-running work is held so the spec
    // can deterministically return false or reject from Cancel without racing a fast fixture.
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
    // Exercise the exact terminal transition used by catalogue link-outs while retaining the
    // long-lived fixture. The packaged spec holds a reference to the old Cancel button and clicks
    // it at the boundary, proving a queued stale click cannot manufacture accepted cancellation.
    window.addEventListener("ns-ui-test-close-linkout", (event) => {
      const operationId = (event as CustomEvent<string>).detail;
      void closeSoftwareCancellation(operationId).then(() => {
        window.dispatchEvent(new Event("ns-ui-test-linkout-noncancellable"));
      });
    });
    window.addEventListener("ns-ui-test-request-sdl3-close", (event) => {
      const detail = (event as CustomEvent<string | { id?: string }>).detail;
      const targetId = typeof detail === "string" ? detail : detail?.id ?? selectedVmId;
      if (targetId) void handleSdl3CloseRequested(targetId);
    });
  }

  const params = new URLSearchParams(window.location.search);
  isAssistantWindow = params.get("assistant") === "1";

  if (params.get("appsettings")) {
    currentView = "app-settings";
    render();
    const unclassicBinding = attachUnclassicSettingsWindow({
      controller: unclassic,
      listen,
      onCloseBlocked: () => showToast(UNCLASSIC_PENDING_CLOSE_MESSAGE, "info"),
    });
    await refreshAppSettings();
    // Expert mode is app-global, so a change here has to reach every other window.
    listen("developer-tools-changed", () => render());
    void getCurrentWindow().onCloseRequested((event) => {
      if (unclassicBinding.blockCloseIfPending()) {
        event.preventDefault();
      }
    });
    return;
  }

  if (params.get("settings")) {
    const settingsVmId = params.get("settings")!;
    selectedVmId = settingsVmId;
    isSettingsWindow = true;
    currentView = "settings";
    settingsSection = params.get("section") || "general";
    await loadVmPrefs(settingsVmId);
    await refreshVmBackups(settingsVmId);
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
        settingsUnclassicRuntimeAvailable = status?.available ?? false;
        if (!settingsClosed) render();
      },
      onCloseBlocked: () => showToast(UNCLASSIC_PENDING_CLOSE_MESSAGE, "info"),
    });
    const cleanupSettingsWindow = () => {
      if (settingsClosed) return;
      settingsClosed = true;
      unclassicBinding.dispose();
      if (statusPollInterval) {
        clearInterval(statusPollInterval);
        statusPollInterval = null;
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
      if (storageBusy || pdfConverterBusy || document.querySelector(".modal-overlay")) { showToast("Finish the current operation or dismiss its dialog before closing settings.", "info"); return; }
      // Blur fires pending field changes before waiting. Destroy only this settings view,
      // after its saves settle; closing settings must never close or stop the Mac.
      (document.activeElement as HTMLElement | null)?.blur();
      // Blurring a select can itself open its confirmation. Keep that decision alive.
      if (document.querySelector(".modal-overlay")) return;
      captureDebugEnvVars(settingsVmId);
      void waitForConfigurationSaves().then(async () => {
        cleanupSettingsWindow();
        closeAuthorized = true;
        await thisWindow.destroy();
      }).catch((error) => {
        closeAuthorized = false; showToast(`Could not close settings: ${String(error)}`, "error");
      });
    });
    registerSettingsUnlisten(listen("show-configuration-section", (event) => {
      const payload = event.payload as { id?: string; section?: string };
      if (payload.id !== settingsVmId) return;
      settingsSection = settingsSections().some(([key]) => key === payload.section) ? payload.section! : "general";
      render();
    }));
    registerSettingsUnlisten(listen("vm-updated", async (event) => {
      if ((event.payload as { id?: string })?.id && (event.payload as { id?: string }).id !== settingsVmId) return;
      const guestToolsWarm = reloadGuestToolsStatus(settingsVmId, false);
      const machineTypeWarm = refreshMachineTypeStatus(settingsVmId, false);
      vms = await loadVms();
      await loadVmPrefs(settingsVmId);
      await Promise.all([guestToolsWarm, machineTypeWarm]);
      if (!settingsClosed) {
        const updatedVm = vms.find((vm) => vm.id === settingsVmId);
        if (updatedVm) await getCurrentWindow().setTitle(`Settings for “${updatedVm.name}”`);
        render();
      }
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
      if (applyDebugEnvUpdate(payload) && settingsSection === "debug") render();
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
          engineStatus = status;
          if (!settingsClosed && settingsSection === "network") render();
        })
        .catch(() => {});
    }));
    registerSettingsUnlisten(getCurrentWebview().onDragDropEvent(async (event) => {
      if (event.payload.type === "leave") { highlightVolumeDropRow(null); return; }
      const volume = volumeRowUnderPointer(event.payload.position);
      if (event.payload.type === "enter" || event.payload.type === "over") { highlightVolumeDropRow(volume); return; }
      if (event.payload.type === "drop") {
        highlightVolumeDropRow(null);
        if (volume) await copyFilesOntoVolume(settingsVmId, volume, [...event.payload.paths]);
        else showToast("Drop files onto a writable disk row, or onto the Mac display to install software.", "info");
      }
    }));
    render();
    void refreshWritableVolumesAndRender(settingsVmId);
    // The SheepSSL setting (#3725) needs to know whether the engine was built with the bridge.
    // This window returns before the library's engine check, so it asks for itself; a failed
    // check reads as "not included" so the setting never looks like it works when it would not.
    void invoke<EmulatorStatus>("check_emulator_status")
      .catch((): EmulatorStatus => ({ found: false, path: "", detail: "" }))
      .then((status) => {
        engineStatus = status;
        if (!settingsClosed && settingsSection === "network") render();
      });
    if (runningVmIds.has(settingsVmId)) {
      void refreshLaunchTimes().then(() => {
        if (!settingsClosed) render();
      });
      void refreshGuestVmRuntimeStatus(settingsVmId).then((changed) => {
        if (changed && !settingsClosed) render();
      });
    }
    statusPollInterval = setInterval(pollRunningStatus, 2000);
    void refreshDiskService(settingsVmId);
    writableVolumesPollInterval = setInterval(() => {
      void refreshDiskService(settingsVmId);
      if (["storage", "work-disk", "system-disk"].includes(settingsSection)) void refreshWritableVolumesAndRender(settingsVmId);
    }, 3000);
    return;
  }


  // Detect if this is an Inspector window (opened with ?inspector=<vmid>)
  const inspectorVmId = params.get("inspector");
  if (inspectorVmId) {
    selectedVmId = inspectorVmId;
    renderInspectorWindow(inspectorVmId, vms.find((v) => v.id === inspectorVmId)?.name || "this Mac");
    return;
  }

  // Library-only global print notification & converter status sync (registered after
  // Settings/Inspector/AppSettings early returns so auxiliary windows never duplicate toasts
  // or get overwritten by Library render()).
  listen("printer-job-saved", (event) => {
    if (currentView !== "library") return;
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
        engineStatus?.ghostscriptInstallerAvailable &&
          !engineStatus?.ghostscriptAvailable &&
          !pdfConverterBusy,
      ),
      onOpen: () => {
        if (!filePath) return;
        void invoke("open_printed_file", { path: filePath }).catch((err) =>
          showToast(`Could not open ${filename}: ${err}`, "error"),
        );
      },
      onReveal: () => {
        if (!filePath) return;
        void invoke("reveal_printed_file", { path: filePath }).catch((err) =>
          showToast(`Could not reveal ${filename} in Finder: ${err}`, "error"),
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
  listen("pdf-converter-changed", () => {
    void invoke<EmulatorStatus>("check_emulator_status")
      .then((status) => {
        engineStatus = status;
      })
      .catch(() => {});
  });
  if (isAssistantWindow) {
    listen("unclassic-runtime-changed", () => {
      void invoke<Kit>("unclassic_availability")
        .then((kit) => {
          wizardState.kit = kit;
          render();
        })
        .catch(() => {});
    });
  }

  // The chooser and assistant are separate windows with their own geometry and state.
  if (!isAssistantWindow && params.get("selected")) selectedVmId = params.get("selected");
  await loadScreenshots();

  try {
    const status = await invoke("check_emulator_status") as EmulatorStatus;
    engineStatus = status;
    if (!status.found) {
      emulatorUnavailable = true;
      errorBanner = status.detail;
    } else {
      emulatorUnavailable = false;
      quarantineDetected = await invoke("check_quarantine") as boolean;
    }
  } catch {
    // Not fatal — may be running in browser preview
  }

  // A drop belongs to the surface under the pointer. A global event listener would let
  // the open assistant consume a drop intended for the Mac List (or vice versa).
  void getCurrentWebview().onDragDropEvent((event) => {
    const type = event.payload.type;
    document.querySelectorAll(".drop-zone").forEach((zone) => zone.classList.toggle("drag-over", type === "enter" || type === "over"));
    if (type === "drop" && event.payload.paths.length) void handleFileDrop(event.payload.paths);
  });

  if (!isAssistantWindow) {
    listen(OPEN_SHEEP_APPS_EVENT, () => {
      const openCatalog = document.querySelector<HTMLElement>("#catalog-modal");
      if (openCatalog && !storageBusy) {
        const appsTab = openCatalog.querySelector<HTMLButtonElement>('[data-library-tab="apps"]');
        appsTab?.click();
        appsTab?.focus();
      } else if (storageBusy || document.querySelector(".modal-overlay")) {
        showToast("Finish the current operation or close the open dialog first.", "info");
      } else if (selectedVmId && currentView === "library") {
        void showCatalogModal(selectedVmId, { initialTab: "apps" });
      } else {
        showToast("Select a Mac in the Library to open Sheep Apps.", "info");
      }
    });
  }

  listen("vm-updated", async (event) => {
    const updatedId = (event.payload as { id?: string })?.id;
    const setup = event.payload as { created?: boolean; setupError?: string; reason?: string; runId?: number };
    if (updatedId && setup.reason === "native-target-confirmed") {
      toolsAfterInstall.confirmed(updatedId, setup.runId,
        () => !!storageBusy || !!document.querySelector(".modal-overlay"),
        (run, disc) => {
          guestToolsPromptedThisSession.add(updatedId);
          if (disc === "tools") void insertGuestTools(updatedId, run);
          else void changeSoftwareDisc(updatedId, disc, true, undefined, run);
        },
        (disc) => {
          guestToolsPromptedThisSession.add(updatedId);
          showToast(disc !== "tools"
            ? "Setup timed out. Choose a disc in Mac Settings → Guest Services."
            : "Guest Tools setup timed out. Choose Insert Guest Tools when you’re ready.", "error", 10000);
        });
    }
    if (setup.created && updatedId) revealLibraryMac(updatedId);
    if (setup.setupError) { errorBanner = setup.setupError; errorBannerVmId = updatedId || null; }
    if (updatedId) vmMediaHealth.delete(updatedId);
    else vmMediaHealth.clear();
    vms = await loadVms();
    if (selectedVmId && (!updatedId || updatedId === selectedVmId)) {
      await loadVmPrefs(selectedVmId);
    }
    if (updatedId && runningVmIds.has(updatedId)) {
      void refreshGuestToolsStatus(updatedId, false);
      void syncSdl3ChromeForVm(updatedId, true);
    }
    render();
  });
  listen("vm-samepid-restarted", async (event) => {
    const payload = event.payload as { id?: string; runId?: number };
    if (payload?.id) {
      hangWatches.clear(payload.id);
      toolsAfterInstall.clear(payload.id);
      invalidateMachineTypeStatus(payload.id);
      try {
        const runs = await invoke<Record<string, { runId: number }>>("get_vm_launch_times");
        sdl3ResizeSessions.restarted(payload, runs[payload.id]?.runId);
      } catch { /* Without current owner identity, retain the engine's fail-closed refusal. */ }
    }
    await handleLibrarySamePidRestart(
      payload,
      selectedVmId,
      {
        refreshLaunchTimes,
        refreshGuestVmRuntimeStatus,
        refreshShutdownWatch,
        render,
      },
    );
  });

  const jitCacheNoticeShown = new Set<string>();
  listen("jit-cache-warning", (event) => {
    const id = (event.payload as { id?: string })?.id;
    if (shouldShowJitCacheNotice(jitCacheNoticeShown, id)) showToast(JIT_CACHE_NOTICE, "info", 20000);
  });

  listen<{ id?: string; launchId?: number }>("vm-process-started", (event) => {
    const { id, launchId } = event.payload ?? {};
    if (id) invalidateMachineTypeStatus(id);
    if (id && typeof launchId === "number") sdl3GuestScreens.begin(id);
    if (id && typeof launchId === "number" && vdeLaunchNoticeFor(id).observe({ launchId, detail: null }) && currentView === "library" && selectedVmId === id) {
      render();
    }
  });

  listen("launch-queue", (event) => {
    const payload = event.payload as { id?: string } & Partial<LaunchQueueState>;
    if (payload?.id && applyLaunchQueue(payload.id, { ...payload, waiting: payload.waiting === true }) && currentView === "library") {
      render();
    }
  });

  listen<Sdl3ConsoleEventEnvelope>("sdl3-console-event", (event) => {
    void handleSdl3ConsoleEvent(event.payload);
  });

  listen<{ id?: string; sleeping?: boolean }>("vm-sleep-state", (event) => {
    const targetId = event.payload?.id;
    if (!targetId) return;
    if (event.payload?.sleeping) {
      sleepingVmIds.add(targetId);
      hangWatches.setSleeping(targetId, true);
    } else {
      sleepingVmIds.delete(targetId);
    }
    if (currentView === "library") render();
  });

  listen<{ id?: string }>("vm-snapshots-changed", (event) => {
    const targetId = event.payload?.id;
    if (!targetId) return;
    void refreshSnapshotsForVm(targetId);
  });

  listen<{ id?: string }>("sdl3-window-frame-changed", (event) => {
    const targetId = event.payload?.id;
    if (targetId) void captureSdl3WindowFrame(targetId);
  });

  listen<{ id?: string; menuId?: string }>("sdl3-menu-command", (event) => {
    const { id: targetId, menuId } = event.payload ?? {};
    if (!targetId || !menuId) return;
    // A Console-only command must not change the Library selection behind its visible pane.
    void dispatchSdl3MenuCommand(targetId, menuId);
  });

  listen<{ id?: string }>("vm-screenshot-updated", async (event) => {
    const updatedId = event.payload?.id;
    if (!updatedId) return;
    try {
      const src = await invoke<string | null>("get_vm_screenshot", { id: updatedId });
      if (src) {
        vmScreenshots.set(updatedId, src);
        if (currentView === "library") render();
      }
    } catch {
      // Transient file read races with next update.
    }
  });

  listen(VM_DEBUG_ENV_UPDATED_EVENT, (event) => {
    applyDebugEnvUpdate(event.payload as DebugEnvUpdatedPayload);
  });



  // Recreate missing console views for already-supervised VMs without stealing focus
  // from the Library. Stable labels make this idempotent across Library reopenings.
  if (!isAssistantWindow) for (const id of runningVmIds) {
    await openConsoleWindow(id, false);
  }

  // Escape leaves the wizard, matching every other dismissible surface in the app. Registered
  // once at the document level and gated on the current view, so it cannot fire in the Library.
  // Return presses the step's default (primary) button, as in a macOS assistant sheet. It defers
  // to anything that already gives Return a meaning: a focused button, link, disclosure summary
  // or text field acts on itself, and an open modal or menu is on top of the wizard. A disabled
  // primary does nothing, so Return can never skip a check that Next is gated on.
  document.addEventListener("keydown", (event) => {
    if (event.key !== "Enter" || currentView !== "wizard" || event.isComposing) return;
    if (event.metaKey || event.ctrlKey || event.altKey || event.shiftKey) return;
    if (document.querySelector(".modal-overlay, .context-menu")) return;
    const focused = event.target as HTMLElement | null;
    if (focused?.closest("button, a, summary, input, textarea, select, [contenteditable]")) return;
    const primary = document.querySelector<HTMLButtonElement>(".wizard-nav .btn-primary:not([disabled])");
    if (!primary) return;
    event.preventDefault();
    primary.click();
  });

  document.addEventListener("keydown", (event) => {
    if (event.key !== "Escape" || currentView !== "wizard") return;
    // Let an open modal or menu consume Escape first: they are on top of the wizard.
    if (document.querySelector(".modal-overlay, .context-menu")) return;
    event.preventDefault();
    // Not awaited: this is an event listener, and the confirm dialog owns what happens next.
    void cancelWizard();
  });

  if (isAssistantWindow) {
    await getCurrentWindow().onCloseRequested((event) => {
      if (assistantCloseAuthorized) return;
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
    listen("open-paths-available", () => {
      void drainPendingOpenPaths();
    });
    void drainPendingOpenPaths();
    if (await invoke<boolean>("take_pending_app_quit").catch(() => false)) {
      void confirmAndQuitWithRunningMacs();
    }
    const startupCommand = params.get("library-menu");
    if (libraryMenuAction(startupCommand)) {
      // Consume the cold-window handoff once, after state and handlers are ready.
      // Reload must not reopen a picker or assistant unexpectedly.
      params.delete("library-menu");
      const query = params.toString();
      window.history.replaceState(null, "", `index.html${query ? `?${query}` : ""}`);
      dispatchLibraryMenuCommand(startupCommand);
    }
  }
  statusPollInterval = setInterval(pollRunningStatus, 2000);
  if (!isAssistantWindow) {
    if (selectedVmId && runningVmIds.has(selectedVmId)) {
      void pollConsoleDeviceActivity(selectedVmId);
    }
    setInterval(() => {
      if (currentView !== "library") return;
      if (selectedVmId && runningVmIds.has(selectedVmId)) {
        void pollConsoleDeviceActivity(selectedVmId);
      }
      for (const swapVmId of pendingOpticalSwapRetryByVm.keys()) {
        if (swapVmId !== selectedVmId && runningVmIds.has(swapVmId)) {
          void pollConsoleDeviceActivity(swapVmId);
        }
      }
    }, 250);
  }
}

/**
 * Refuse to abandon running Macs when the Library closes.
 *
 * A supervised emulator is an ordinary child process: nothing kills it when SheepStation exits.
 * Measured, not assumed — killing a supervisor left its emulator alive and reparented, still
 * holding its slot lease and its writable disk. The slot reaper then reports that orphan as
 * "leased and healthy" and deliberately leaves it alone, so nothing cleans it up either.
 *
 * Closing a *Console* leaving its Mac running is deliberate and documented. Closing the Library is
 * different: it is the only window that can stop a Mac, and it cannot be reopened, so "keep it
 * running" would mean "keep it running forever, unreachable". The honest choices are therefore to
 * stay, or to stop the Macs first — the same vocabulary the Console close decision already uses.
 */
/**
 * Which Mac the menu bar should act on, from this window's point of view.
 *
 * Each window has its own copy of the app's state, so the menu is only ever as correct as the
 * window that last reported -- which is the right trade: a menu item acting on "the front Mac"
 * must be enabled by the window in front, not by a global guess.
 */
function menuTargetVm(): VmProfile | undefined {
  return vms.find((vm) => vm.id === selectedVmId);
}

let lastMenuStateKey = "";
/**
 * Set when this window takes focus, so the next sync speaks even if its own state is
 * unchanged. The native menu may be showing another window's state by then -- the dedup key
 * only knows what THIS window last sent. See shared/menu-sync.ts.
 */
let menuFocusChanged = true;

async function syncMacMenu(): Promise<void> {
  const vm = menuTargetVm();
  const running = vm ? runningVmIds.has(vm.id) : false;
  const unclassicDiskAttached = Boolean(vm && running && unclassicDiskAttachedVmIds.has(vm.id));
  const state = {
    vmName: vm?.name ?? null,
    running,
    snapshotBusy: Boolean(vm && snapshotBusyByVm.has(vm.id)),
    canRestart: Boolean(vm && canRestartMac(vm)),
    // Runtime optical exists only when the storage topology provisions ATA device 1 and neither
    // Removable Disk nor UnClassic occupies it -- the same rule the Library running panel uses.
    canUseOptical: Boolean(vm && opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached),
    hasDisc: Boolean(vm?.runtime_optical_media),
    isConsole: running,
    pointerLocked: Boolean(vm && (sdl3MouseGrabbedByVm.get(vm.id) ?? false)),
    // Native Library inputs keep the Edit menu; SDL3 owns guest key capture in its own window.
    isMacWindow: false,
    // Independent of the optical flags above: a writable volume takes no ATA device and
    // no CD tray, so a disc in the drive is not a reason to disable any of this.
    canUseWritableVolumes: Boolean(vm && (writableVolumesFor(vm.id)?.supported ?? false)),
    hasWorkDisk: Boolean(vm && (writableVolumesFor(vm.id)?.hasWorkDisk ?? false)),
    workDiskOnTheMac: Boolean(vm && workDiskVolume(vm.id)?.present),
    canMarkInstalled: Boolean(
      vm && !running && (
        (vm.storage_topology === "native-separate-v1" && vm.newworld_boot_role === "installer") ||
        (vm.installed_partition != null && vm.active_boot_partition !== vm.installed_partition)
      ),
    ),
    canBootInstaller: Boolean(
      vm && !running && vm.storage_topology === "native-separate-v1" && vm.installer_media,
    ),
    expertMode: developerToolsEnabled,
    // The open Mac windows, for the Window menu. Only the frontend knows which running Mac
    // belongs to which id; macOS would normally fill this list itself, but Tauri cannot claim
    // the NSApp.windowsMenu role for SDL3 windows.
    openMacs: [...runningVmIds]
      .map((runningId) => vms.find((candidate) => candidate.id === runningId))
      .filter((candidate): candidate is VmProfile => Boolean(candidate))
      .map((candidate) => ({
        label: candidate.id,
        title: candidate.name,
      })),
    ...(vm
      ? (() => {
          const deviceView = {
            running,
            hasWorkDisk: writableVolumesFor(vm.id)?.hasWorkDisk ?? false,
            workDiskOnTheMac: Boolean(workDiskVolume(vm.id)?.present),
            writableVolumesSupported: writableVolumesFor(vm.id)?.supported ?? true,
            unclassicDiskAttached,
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
  // Rebuilding native menu items is not free and render() runs often; only speak when something
  // the menu shows has actually changed.
  const key = JSON.stringify(state);
  if (!shouldResendMenuState(key, lastMenuStateKey, menuFocusChanged)) return;
  lastMenuStateKey = key;
  menuFocusChanged = false;
  await invoke("sync_mac_menu", { state }).catch(() => { /* the menu is a convenience */ });
}

/**
 * Route a menu command into the same handlers its buttons use.
 *
 * Deliberately a lookup to existing `data-action` names rather than new logic: a menu item that
 * reimplemented Force Stop would be a second confirmation path to get wrong.
 */
function dispatchLibraryMenuCommand(command: string | null): boolean {
  const action = libraryMenuAction(command);
  if (!action) return false;
  // The native menu is available before any Mac exists. Keep its New Mac
  // command subject to the same missing-engine rule as the disabled button.
  if (action === "wizard" && emulatorUnavailable) {
    showToast("Choose SheepShaver before creating a Mac.", "info");
    return true;
  }
  triggerVmAction(action, "");
  return true;
}

async function bindMenuCommands(): Promise<void> {
  // Regaining focus has to resync even when this window's own state is unchanged: another
  // window may have spoken since, and the dedup key only records what THIS window last sent.
  void getCurrentWindow().onFocusChanged(({ payload: focused }) => {
    if (!focused) return;
    menuFocusChanged = true;
    void syncMacMenu();
  });
  await listen("menu-command", (event) => {
    const command = String(event.payload);
    if (command === "app.quit") {
      void confirmAndQuitWithRunningMacs();
      return;
    }
    // App-global commands act without a Mac. Handled before the per-Mac guard below, which
    // would otherwise drop them whenever the library happens to be empty.
    if (dispatchLibraryMenuCommand(command)) return;
    const vm = menuTargetVm();
    if (!vm) return;
    const dispatch = (action: string) => triggerVmAction(action, vm.id);
    // One table, checked by a unit test against both the Rust menu and the Console toolbar,
    // rather than a switch that can quietly fall through. See shared/menu-commands.ts.
    const action = actionForMenuCommand(command);
    if (action) dispatch(action);
  });
}

function shortLabelHash(id: string): string {
  let hash = 0x811c9dc5;
  for (let i = 0; i < id.length; i++) {
    hash ^= id.charCodeAt(i);
    hash = Math.imul(hash, 0x01000193);
  }
  return (hash >>> 0).toString(16).padStart(8, "0");
}

let quitConfirmInFlight = false;

async function confirmAndQuitWithRunningMacs(exitApp = true): Promise<boolean> {
  if (quitConfirmInFlight) return false;
  quitConfirmInFlight = true;
  try {
    const liveRunningIds = await invoke<string[]>("get_quit_blocking_vm_ids").catch(() => [...runningVmIds]);
    if (liveRunningIds.length === 0) {
      if (exitApp) {
        try {
          await invoke("confirm_app_quit", { confirmedRunningIds: [] });
        } catch (err) {
          showToast(`Could not quit: ${String(err)}`, "error");
          return false;
        }
      }
      return true;
    }

    const running = liveRunningIds.map((id) => ({
      id,
      name: vms.find((vm) => vm.id === id)?.name ?? id,
    }));
    const names = running.map((vm) => `“${vm.name}”`).join(", ");
    const plural = running.length === 1 ? "Mac is" : "Macs are";
    const proceed = await askConfirm({
      id: "quit-with-running-macs-confirm",
      title: `${running.length} ${plural} still running`,
      confirmLabel: "Force Them to Stop and Quit",
      cancelLabel: "Go Back",
      destructive: true,
      busy: () => storageBusy,
      body: `
        <p>${escapeHtml(names)}</p>
        <p>Quitting SheepStation forces running Macs to stop, losing anything they have not saved.</p>
        <p class="ss-text-muted">Going back lets you shut them down from inside Mac OS
          (Special → Shut Down), which is the only way to be sure their disks are written out.</p>`,
    });
    if (!proceed) return false;

    for (const vm of running) {
      await invoke("force_stop_vm", { id: vm.id }).catch((err) =>
        console.error(`force stop of ${vm.id} during quit failed: ${String(err)}`),
      );
    }
    if (exitApp) {
      try {
        await invoke("confirm_app_quit", { confirmedRunningIds: liveRunningIds });
      } catch (err) {
        showToast(`Could not quit: ${String(err)}`, "error");
        return false;
      }
    }
    return true;
  } finally {
    quitConfirmInFlight = false;
  }
}

function isMacOsHost(): boolean {
  return typeof navigator !== "undefined" && /mac/i.test(navigator.platform || navigator.userAgent || "");
}

async function guardLibraryCloseWhileMacsRun(): Promise<void> {
  // On macOS, closing the Library window keeps the app and any running Macs alive in the Dock
  // (reopenable via Dock click or Window -> Mac List); only Cmd+Q (app.quit) quits.
  if (isMacOsHost()) return;
  const thisWindow = getCurrentWindow();
  let closeAuthorized = false;
  await thisWindow.onCloseRequested(async (event) => {
    if (closeAuthorized) return;
    const running = [...runningVmIds]
      .map((id) => vms.find((vm) => vm.id === id))
      .filter((vm): vm is VmProfile => Boolean(vm));
    if (running.length === 0) return;

    event.preventDefault();
    const confirmed = await confirmAndQuitWithRunningMacs(false);
    if (!confirmed) return;

    closeAuthorized = true;
    await thisWindow.close();
  });
}

void init();

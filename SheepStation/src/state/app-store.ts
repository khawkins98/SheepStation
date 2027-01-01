import type { AppSettingsContext, EmulatorEngineStatus, StagedCacheStatus } from "../settings/app-settings.ts";
import type { DiskService } from "../settings/guest-services.ts";
import type { StageProgress } from "../shared/stage-progress.ts";
import { FALLBACK_SYSTEM_DISK_GIB_CHOICES } from "../shared/system-disk-size.ts";
import { ConsoleResizeSessions, type DisplayResizeState } from "../shared/console-resize.ts";
import type { DeviceKind } from "../shared/device-menus.ts";
import { GuestScreenObservations } from "../shared/guest-screen.ts";
import { GuestToolsAfterInstall, type GuestToolsStatus } from "../shared/guest-tools.ts";
import { GuestVmStatusCache } from "../shared/guest-vm-status-cache.ts";
import { HangWatchTracker } from "../shared/hang-watch.ts";
import type { SetupDisc } from "../shared/guest-tools.ts";
import {
  invokeIpc,
  type DiskBackup,
  type EmulatorStatus,
  type HostMediaDevicesSnapshot,
  type HostWebViewSettingsView,
  type HybridPendingApproval,
  type HybridPolicyView,
  type ImportPlan,
  type MachineCapabilityStatus,
  type MachineTypeStatus,
  type McpAuditEntry,
  type McpControlStatus,
  type McpEndpointInfo,
  type McpPairedClientView,
  type MediaCaptureStatus,
  type MediaHealthSummary,
  type PendingConsentPrompt,
  type SnapshotSummary,
  type UpgradeDiscStatus,
  type VmPoliciesDto,
  type VmProfile,
} from "../shared/ipc-types.ts";
import type { LaunchQueueState } from "../shared/console-status.ts";
import {
  filterAndSortMacs,
  type LibrarySortOrder,
  type LibraryTargetFilter,
} from "../shared/library-ux.ts";
import { ShutdownStallTracker } from "../shared/shutdown-stall.ts";
import { VdeLaunchNotice } from "../shared/vde-launch-notice.ts";
import type { Kit } from "../shared/wizard-unclassic.ts";
import type { WritableVolumesStatus } from "../shared/writable-volumes.ts";
import { DEFAULT_SYSTEM_DISK_GIB } from "../shared/system-disk-size.ts";

export type AppView = "library" | "wizard" | "settings" | "app-settings" | "inspector";

/**
 * Scroll a focused settings section tab into view only when switching sections.
 * In-place background polls (e.g. storage refresh) re-rendering the same section must
 * preserve `.console-settings__nav.scrollTop` rather than jumping back to the focused tab.
 */
export function shouldScrollActiveSectionOnRender(
  view: AppView,
  prevSettingsSection: string | null,
  nextSettingsSection: string | null,
  activeSection: string,
): boolean {
  return Boolean(activeSection) && view === "settings" && prevSettingsSection !== nextSettingsSection;
}

export interface WizardFormState {
  kit: Kit;
  installUnclassic: boolean;
  machineTarget: "" | "oldworld" | "newworld";
  machineCapability: "faithful" | "enhanced";
  targetReady: boolean | null;
  targetDetail: string;
  mediaReady: boolean | null;
  mediaDetail: string;
  preformatReady: boolean | null;
  systemDiskGiB: number;
  systemDiskSizeError: string;
  importPlan: ImportPlan | null;
  romPath: string;
  romOverride: boolean;
  romStatus: "" | "verified" | "accepted" | "error";
  romName: string;
  diskPath: string;
  diskMode: "create" | "existing";
  diskSizeGb: number;
  cdPath: string;
  targetDiskMode: "none" | "create" | "existing";
  targetDiskPath: string;
  targetDiskSizeGb: number;
  vmName: string;
  ramMb: number;
  screen: string;
  osTarget: string;
  advancedTargetsOpen: boolean;
  nativeNvram: boolean;
}

export function createDefaultWizardState(): WizardFormState {
  return {
    kit: "absent",
    installUnclassic: true,
    machineTarget: "",
    machineCapability: "enhanced",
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
}

export interface StorageBusyState {
  vmId: string;
  label: string;
  detail: string;
  operationId?: string;
  progress?: StageProgress;
  cancelling?: boolean;
}

export interface StorageBusyEntry extends StorageBusyState {
  token: symbol;
}

export interface ConsoleDeviceCounters {
  systemReads: number;
  systemWrites: number;
  exchangeReads: number;
  exchangeWrites: number;
  opticalReads: number;
  guestEjects: number;
}

export interface AppHooks {
  render: () => void;
  syncMacMenu: () => Promise<void>;
  loadVms: () => Promise<VmProfile[]>;
  pollRunningStatus: () => Promise<void>;
  startMac: (id: string, insertAfterInstall?: SetupDisc) => Promise<void>;
  openMacSettings: (vmId: string, section?: string, options?: { activateHost?: boolean }) => Promise<void>;
  openConsoleWindow: (vmId: string, focus?: boolean, settingsSectionToOpen?: string) => Promise<void>;
  openSetupAssistant: () => Promise<void>;
  openAppSettingsWindow: () => Promise<void>;
  finishSetupAssistant: (vmId?: string) => Promise<void>;
  showHelpWindow: () => Promise<void>;
  showAcknowledgementsModal: () => Promise<void>;
  ensurePrefsLoaded: () => void;
  refreshVdeHostStatus: () => void;
  handleFileDrop: (paths: string[]) => Promise<void>;
  dispatchSdl3MenuCommand: (vmId: string, command: string) => Promise<void>;
  syncSdl3ChromeForVm: (vmId: string, force?: boolean) => Promise<void>;
  dispatchLibraryMenuCommand: (command: string | null) => boolean;
  handOverVolume: (vmId: string, volumePath: string) => Promise<void>;
  refreshGuestVmRuntimeStatus: (vmId: string) => Promise<boolean>;
  refreshMachineTypeStatus: (vmId: string, rerender?: boolean) => Promise<MachineTypeStatus | null>;
  refreshVmBackups: (vmId: string) => Promise<void>;
  refreshVdeLaunchReport: (id: string) => Promise<void>;
  refreshDiskService: (id: string, action?: string, token?: string, folder?: string) => Promise<void>;
  loadScreenshots: () => Promise<void>;
  showDeviceMenu: (kind: DeviceKind, vmId: string, trigger: HTMLElement) => void;
  triggerVmAction: (action: string, vmId: string) => void;
}

const noopAsync = async () => {};

/**
 * Typed frontend store consolidating all mutable Library, Wizard, Settings, and SDL3 Console state
 * previously held across ~50 loose globals in `main.ts` (`#98 4D`).
 */
export class AppStore {
  currentView: AppView = "library";
  vms: VmProfile[] = [];
  selectedVmId: string | null = null;
  libraryQuery = "";
  libraryTargetFilter: LibraryTargetFilter = "all";
  librarySortOrder: LibrarySortOrder = "default";

  readonly vmScreenshots = new Map<string, string>();
  readonly vmMediaHealth = new Map<string, MediaHealthSummary>();
  readonly vmMediaHealthInFlight = new Set<string>();
  runningVmIds = new Set<string>();
  readonly sleepingVmIds = new Set<string>();
  readonly snapshotsByVm = new Map<string, SnapshotSummary[]>();
  readonly snapshotsLoadedForVm = new Set<string>();
  readonly snapshotBusyByVm = new Map<string, string>();
  readonly snapshotRaiseLibraryOnError = new Set<string>();
  readonly snapshotResyncRtcByVm = new Map<string, boolean>();

  readonly sdl3HostAudioQuietByVm = new Map<string, boolean>();
  readonly sdl3FullscreenByVm = new Map<string, boolean>();
  readonly sdl3SeamlessByVm = new Map<string, boolean>();
  readonly mediaCaptureByVm = new Map<string, MediaCaptureStatus>();
  hostMediaDevicesSnapshot: HostMediaDevicesSnapshot | null = null;
  hostMediaDevicesLoading = false;
  hostMediaDevicesLastFetchedAt = 0;

  readonly sdl3ResolutionLocked = new Set<string>();
  readonly sdl3MouseGrabbedByVm = new Map<string, boolean>();
  readonly sdl3CpuPctByVm = new Map<string, number>();
  readonly sdl3LastChromeJsonByVm = new Map<string, string>();
  readonly sdl3WindowTitleByVm = new Map<string, string>();
  readonly sdl3RestoredFrameVms = new Set<string>();
  readonly sdl3ResizeSessions = new ConsoleResizeSessions();
  readonly sdl3ResizeStateByVm = new Map<string, DisplayResizeState | null>();
  readonly sdl3GuestScreens = new GuestScreenObservations();
  readonly sdl3FrontAppInFlight = new Map<string, symbol>();
  readonly sdl3ClosePendingVms = new Set<string>();
  readonly sdl3CloseQueue: string[] = [];
  sdl3CloseDrainActive = false;
  readonly sdl3GuestToolsStatusPending = new Set<string>();
  readonly sdl3WritableVolumesPending = new Set<string>();
  readonly forgottenConsoleWindowStates = new Set<string>();

  readonly consoleActivityLastByVm = new Map<string, ConsoleDeviceCounters>();
  readonly consoleDeviceActivitySnapshot = new Map<string, {
    events: number;
    accentEvents: number;
    lastOperation: string;
    lastAccentColor: string;
    active: boolean;
    writing: boolean;
  }>();
  readonly consoleActivityPollBusy = new Set<string>();
  readonly consoleFrontAppByVm = new Map<string, string | null>();
  readonly consoleActivityHoldUntil = new Map<string, number>();

  isAssistantWindow = false;
  assistantCloseAuthorized = false;
  assistantInitialized = false;
  isSettingsWindow = false;
  isInspectorWindow = false;
  settingsSection = "general";
  pendingConfigurationSaveCount = 0;
  pendingConfigurationSaveWaiters: Array<() => void> = [];
  settingsMediaCheck: { vmId: string; state: "checking" | "valid" | "error"; detail: string } | null = null;
  readonly debugEnvVarsByVm = new Map<string, Record<string, string>>();
  readonly vmPoliciesByVm = new Map<string, VmPoliciesDto>();
  readonly vmPoliciesSeq = new Map<string, number>();

  readonly launchQueueByVm = new Map<string, LaunchQueueState>();
  readonly shutdownStalls = new ShutdownStallTracker();
  readonly hangWatches = new HangWatchTracker();
  readonly admissionTimeoutByVm = new Map<string, LaunchQueueState>();
  uiTestLaunchFailuresRemaining = 0;
  readonly pendingStarts = new Set<string>();
  vmLaunchTimestamps = new Map<string, number>();
  unclassicDiskAttachedVmIds = new Set<string>();
  readonly transientDiscAttachedVmIds = new Set<string>();
  readonly guestVmRuntimeStatusByVm = new GuestVmStatusCache();
  readonly vmBackups = new Map<string, DiskBackup[]>();
  readonly writableVolumesByVm = new Map<string, WritableVolumesStatus>();
  readonly volumeUnmountedSince = new Map<string, number>();
  writableVolumesCounter = 0;
  openWorkDiskMenu: { vmId: string; html: () => string; refresh: (html: string) => boolean } | null = null;
  readonly pendingOpticalSwapRetryByVm = new Map<string, () => void>();

  readonly guestToolsStatusByVm = new Map<string, GuestToolsStatus>();
  readonly guestToolsStatusSeq = new Map<string, number>();
  readonly machineTypeStatusByVm = new Map<string, MachineTypeStatus>();
  readonly machineTypeStatusSeq = new Map<string, number>();
  readonly machineCapabilityStatusByVm = new Map<string, MachineCapabilityStatus>();
  readonly machineCapabilityStatusSeq = new Map<string, number>();
  readonly upgradeDiscStatusByVm = new Map<string, UpgradeDiscStatus>();
  readonly upgradeDiscStatusSeq = new Map<string, number>();
  readonly guestToolsPromptedThisSession = new Set<string>();
  readonly toolsAfterInstall = new GuestToolsAfterInstall();
  guestToolsPromptOpen = false;
  diskService: DiskService | null | undefined = undefined;
  diskRequest = 0;
  readonly vdeLaunchNoticesByVm = new Map<string, VdeLaunchNotice>();

  wizardStep = 0;
  wizardBusy = false;
  wizardError = "";
  focusWizardHeading = false;
  pendingFocusSelector = "";
  closeActiveContextMenu: ((restoreFocus: boolean) => void) | null = null;
  wizardState: WizardFormState = createDefaultWizardState();

  errorBanner: string | null = null;
  errorBannerVmId: string | null = null;
  libraryLoadError: string | null = null;
  readonly storageBusyStack: StorageBusyEntry[] = [];
  storageBusySuspendedCount = 0;
  storageBusy: StorageBusyState | null = null;
  emulatorUnavailable = false;
  engineStatus: EmulatorStatus | null = null;
  pdfConverterBusy: "install" | "remove" | null = null;
  developerToolsEnabled = false;
  quarantineDetected = false;
  nativeSystemDiskChoices: readonly number[] = FALLBACK_SYSTEM_DISK_GIB_CHOICES;
  appSettingsEngine: EmulatorEngineStatus | null = null;
  appSettingsLibrary: { path: string; exists: boolean } | null = null;
  appSettingsCache: StagedCacheStatus | null = null;
  appSettingsClearing = false;
  settingsUnclassicRuntimeAvailable: boolean | null = null;
  appSettingsOpening: Promise<void> | null = null;
  statusPollInterval: ReturnType<typeof setInterval> | null = null;
  screenshotCounter = 0;
  screenshotInProgress = false;
  helpOpening: Promise<void> | null = null;
  acknowledgementsOpening = false;
  softwareUpdateOffersAsked = false;
  lastMenuStateKey = "";
  menuFocusChanged = true;
  quitConfirmInFlight = false;
  stopAdmissionCountdown: (() => void) | null = null;
  appSettingsContextProvider: (() => AppSettingsContext) | null = null;
  mcpStatus: McpEndpointInfo | null = null;
  mcpClients: McpPairedClientView[] = [];
  readonly mcpControlByVm = new Map<string, McpControlStatus>();
  mcpPendingConsents: PendingConsentPrompt[] = [];
  mcpConsentModalActive = false;
  mcpAuditEntries: McpAuditEntry[] = [];
  mcpAuditFilterClient = "";
  mcpAuditFilterVm = "";
  hostWebViewSettings: HostWebViewSettingsView | null = null;
  hostWebViewError: string | null = null;
  hostWebViewBusy = false;
  hostWebViewStatusMessage: string | null = null;
  hostWebViewStatusKind: "success" | "error" | null = null;
  hostWebViewProfileDraft: string | null = null;
  hybridPolicy: HybridPolicyView | null = null;
  hybridPolicyError: string | null = null;
  hybridBusy = false;
  hybridApprovalQueue: HybridPendingApproval[] = [];
  hybridApprovalModalActive = false;

  hooks: AppHooks = {
    render: () => {},
    syncMacMenu: noopAsync,
    loadVms: async () => [],
    pollRunningStatus: noopAsync,
    startMac: noopAsync,
    openMacSettings: noopAsync,
    openConsoleWindow: noopAsync,
    openSetupAssistant: noopAsync,
    openAppSettingsWindow: noopAsync,
    finishSetupAssistant: noopAsync,
    showHelpWindow: noopAsync,
    showAcknowledgementsModal: noopAsync,
    ensurePrefsLoaded: () => {},
    refreshVdeHostStatus: () => {},
    handleFileDrop: noopAsync,
    dispatchSdl3MenuCommand: noopAsync,
    syncSdl3ChromeForVm: noopAsync,
    dispatchLibraryMenuCommand: () => false,
    handOverVolume: noopAsync,
    refreshGuestVmRuntimeStatus: async () => false,
    refreshMachineTypeStatus: async () => null,
    refreshVmBackups: noopAsync,
    refreshVdeLaunchReport: noopAsync,
    refreshDiskService: noopAsync,
    loadScreenshots: noopAsync,
    showDeviceMenu: () => {},
    triggerVmAction: () => {},
  };

  requestRender(): void {
    this.hooks.render();
  }

  visibleLibraryMacs(): VmProfile[] {
    return filterAndSortMacs(this.vms, {
      query: this.libraryQuery,
      targetFilter: this.libraryTargetFilter,
      sortOrder: this.librarySortOrder,
      runningVmIds: this.runningVmIds,
    });
  }

  revealLibraryMac(id: string): void {
    if (
      (this.libraryQuery.trim() || this.libraryTargetFilter !== "all")
      && !this.visibleLibraryMacs().some((vm) => vm.id === id)
    ) {
      this.libraryQuery = "";
      this.libraryTargetFilter = "all";
    }
    this.selectedVmId = id;
  }

  resetWizardState(): void {
    this.wizardState = createDefaultWizardState();
  }

  /**
   * Fetch backend-authoritative RAM / Virtual Memory / System Architecture policies (`#98 6B`)
   * with sequence gating so out-of-order replies cannot overwrite newer edits.
   */
  async refreshVmPolicies(
    vmId: string,
    rerender = true,
    fetcher: (id: string) => Promise<VmPoliciesDto> = (id) => invokeIpc("get_vm_policies", { id }),
  ): Promise<VmPoliciesDto | null> {
    const seq = (this.vmPoliciesSeq.get(vmId) ?? 0) + 1;
    this.vmPoliciesSeq.set(vmId, seq);
    try {
      const dto = await fetcher(vmId);
      if (this.vmPoliciesSeq.get(vmId) !== seq) {
        return this.vmPoliciesByVm.get(vmId) ?? null;
      }
      this.vmPoliciesByVm.set(vmId, dto);
      if (rerender && this.currentView === "settings" && this.selectedVmId === vmId) {
        this.requestRender();
      }
      return dto;
    } catch {
      return this.vmPoliciesByVm.get(vmId) ?? null;
    }
  }
}

export const store = new AppStore();

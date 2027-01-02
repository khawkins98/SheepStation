import { os93DiscLabel, os93SnapshotRestriction, usesOs93SetupCd } from "../shared/os93-setup.ts";
import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { availableMonitors, getCurrentWindow, primaryMonitor } from "@tauri-apps/api/window";
import {
  copyFilesOntoVolume,
  guestToolsReadinessFor,
  insertGuestTools,
  maybePromptGuestTools,
  refreshGuestToolsStatus,
  refreshWritableVolumes,
  reloadGuestToolsStatus,
  stageAndInsert,
  workDiskStatusText,
  workDiskVolume,
  writableVolumesFor,
} from "../library/media-modals.ts";
import { refreshUpgradeDiscStatus } from "../library/upgrade-wizard.ts";
import { askConfirm } from "../shared/ask.ts";
import { errorMessage } from "../shared/command-error.ts";
import {
  renderConsoleCloseDecision,
  renderConsolePowerDecision,
  type ConsoleCloseDecision,
  type ConsolePowerDecision,
} from "../shared/console-decisions.ts";
import {
  ConsoleResizeCoordinator,
  mayRequestDisplayResize,
  parseDisplayResizeState,
  resizeInProgress,
  type DisplayResizeChoice,
  type DisplayResizeState,
} from "../shared/console-resize.ts";
import { systemDiskLabel } from "../shared/console-resources.ts";
import {
  logicalConsoleFrame,
  parseStoredConsoleWindowState,
  planConsoleWindowRestore,
  type StoredConsoleWindowState,
} from "../shared/console-window-state.ts";
import { deviceActivityText, deviceMenuItems, type DeviceKind } from "../shared/device-menus.ts";
import { titleFromFileName } from "../shared/disc-titles.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { fileName } from "../shared/format.ts";
import { settledFrontApp,
  applyTextIfChanged,
  formatFrontAppDisplay,
  parseUiSnapshotFrontApp,
} from "../shared/front-app.ts";
import { parseGuestSettingsAction } from "../shared/guest-settings.ts";
import type { Sdl3ConsoleEventEnvelope, VmProfile, WindowFrame } from "../shared/ipc-types.ts";
import { actionForMenuCommand } from "../shared/menu-commands.ts";
import { openModal, type ModalShell } from "../shared/modal-shell.ts";
import { canRestartMac } from "../shared/power-actions.ts";
import { colourLabel, resolutionPreview } from "../shared/resolution-preview.ts";
import {
  buildRestoredConsoleWindowState,
  buildSdl3ChromePayload,
  dockOsVersionForVm,
  formatSdl3WindowTitle,
  partitionSdl3DroppedPaths,
  planSdl3NoWorkDiskDrop,
  sdl3WindowFramePayload,
} from "../shared/sdl3-console.ts";
import { showToast } from "../shared/toast.ts";
import { opticalDeviceReadiness, startupInstallerPath } from "../shared/vm-state.ts";
import { workspaceIcon } from "../shared/workspace-icons.ts";
import { store, type ConsoleDeviceCounters } from "../state/app-store.ts";
import { bringLibraryWindowToFront, discLabelFor } from "../state/ui-helpers.ts";

export type ConsoleWindowState = StoredConsoleWindowState;

const CONSOLE_MIN_WIDTH = 680;
const CONSOLE_MIN_HEIGHT = 520;
const CONSOLE_ACTIVITY_MIN_VISIBLE_MS = 750;

export function consoleWindowStateKey(vmId: string): string {
  return `siliconsheep.console-window.${vmId}`;
}

export function loadConsoleWindowState(vmId: string): ConsoleWindowState | null {
  return parseStoredConsoleWindowState(localStorage.getItem(consoleWindowStateKey(vmId)));
}

export function forgetConsoleWindowState(vmId: string): void {
  store.forgottenConsoleWindowStates.add(vmId);
  try {
    localStorage.removeItem(consoleWindowStateKey(vmId));
  } catch {
    // Window placement is convenience state; storage denial must not block Mac lifecycle.
  }
}

export function saveConsoleWindowState(vmId: string, state: ConsoleWindowState): void {
  if (store.forgottenConsoleWindowStates.has(vmId)) return;
  try {
    localStorage.setItem(consoleWindowStateKey(vmId), JSON.stringify(state));
  } catch {
    // Window placement is convenience state; storage denial must not block Mac lifecycle.
  }
}

export function showConsoleResizeConfirmation(
  plan: DisplayResizeState,
  signal: AbortSignal,
): Promise<boolean | DisplayResizeChoice | "browse"> {
  if (signal.aborted) return Promise.resolve(false);
  const choices = plan.choices?.length
    ? plan.choices
    : [{ width: plan.targetWidth, height: plan.targetHeight, bits: plan.targetBits ?? 0 }];
  let selected =
    choices.find((c) => c.width === plan.targetWidth && c.height === plan.targetHeight) ?? choices[0];
  const submit = (shell: ModalShell<boolean | DisplayResizeChoice | "browse">) => {
    if (!shell.isBlocked()) shell.resolveWith(selected);
  };
  return openModal<boolean | DisplayResizeChoice | "browse">({
    id: "console-resize-confirm",
    title: "Change Mac resolution?",
    cancelValue: false,
    panelClass: "console-resize-confirm",
    busy: () => null,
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
        if (button) {
          button.textContent = selected.width === plan.currentWidth && selected.height === plan.currentHeight
            ? "Keep Current Resolution"
            : "Change Resolution";
        }
        const preview = shell.query<HTMLElement>(".resolution-preview");
        if (preview) preview.innerHTML = resolutionPreview(plan, selected);
      });
      return shell.query<HTMLElement>("#resolution-choice") ?? shell.query<HTMLElement>('[data-modal="resize"]');
    },
  });
}

function applyResizeStatusDom(parent: HTMLElement, state: DisplayResizeState | null, active: boolean) {
  let status = parent.querySelector<HTMLElement>(".console-resize-status");
  if (!state) {
    status?.remove();
    return;
  }
  if (!status) {
    status = document.createElement("div");
    status.className = "console-resize-status";
    status.setAttribute("role", "status");
    status.setAttribute("aria-live", "polite");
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

export function updateSdl3ResizePresentation(vmId: string, state: DisplayResizeState | null) {
  if (store.currentView !== "library" || store.selectedVmId !== vmId) return;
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

export async function restoreSdl3WindowFrame(vmId: string): Promise<void> {
  if (store.sdl3RestoredFrameVms.has(vmId)) return;
  const savedState = loadConsoleWindowState(vmId);
  if (!savedState) {
    await captureSdl3WindowFrame(vmId);
    if (loadConsoleWindowState(vmId)) {
      store.sdl3RestoredFrameVms.add(vmId);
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
      store.sdl3FullscreenByVm.set(vmId, true);
    }
    saveConsoleWindowState(
      vmId,
      buildRestoredConsoleWindowState(savedState, plan, persistedFullscreen),
    );
    store.sdl3RestoredFrameVms.add(vmId);
  } catch {
    // RPC socket may still be warming up right after launch; retry on poll or focus.
  }
}

export async function captureSdl3WindowFrame(vmId: string): Promise<void> {
  if (store.forgottenConsoleWindowStates.has(vmId)) return;
  try {
    const frame = await invoke<WindowFrame>("get_vm_window_frame", { id: vmId });
    store.sdl3FullscreenByVm.set(vmId, frame.fullscreen);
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
      if ((store.sdl3SeamlessByVm.get(vmId) ?? false) !== seamless) {
        store.sdl3SeamlessByVm.set(vmId, seamless);
        void syncSdl3ChromeForVm(vmId);
        store.requestRender();
      }
    } catch {
      // Seamless state stays unchanged if RPC is not ready yet.
    }
  } catch {
    // Window may already be closing or RPC not ready yet.
  }
}

const upgradeDiscStatusPending = new Set<string>();

/**
 * Installed NewWorld Macs outside active OS 9.3 setup can carry an OS 9.3
 * receipt while `profile.os_version` stays on the `Mac OS 9.2.2` Gestalt
 * baseline. Wait for `upgradeDiscStatusByVm` before pushing title or Dock OS
 * so the frontend never overwrites Rust's launch `SheepStation OS ...` labels.
 */
export function needsUpgradeDiscStatusBeforeSync(
  vm: Pick<VmProfile, "id" | "machine_target" | "newworld_boot_role" | "os93_setup">,
): boolean {
  return (
    vm.machine_target === "newworld"
    && vm.newworld_boot_role === "installed"
    && !vm.os93_setup
    && !store.upgradeDiscStatusByVm.has(vm.id)
  );
}

function ensureUpgradeDiscStatusBeforeSync(
  vm: Pick<VmProfile, "id" | "machine_target" | "newworld_boot_role" | "os93_setup">,
): boolean {
  if (!needsUpgradeDiscStatusBeforeSync(vm)) return false;
  if (!upgradeDiscStatusPending.has(vm.id)) {
    upgradeDiscStatusPending.add(vm.id);
    // Deduplicate concurrent title/chrome/poll calls without poisoning retries
    // after transient IPC errors (unlike upgradeDiscStatusSeq).
    void refreshUpgradeDiscStatus(vm.id)
      .catch(() => {})
      .finally(() => {
        upgradeDiscStatusPending.delete(vm.id);
      });
  }
  return true;
}

export async function syncSdl3WindowTitleForVm(vmId: string): Promise<void> {
  if (!store.runningVmIds.has(vmId)) return;
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  if (ensureUpgradeDiscStatusBeforeSync(vm)) return;
  const frontApp = store.consoleFrontAppByVm.get(vmId) ?? null;
  const mcpControl = store.mcpControlByVm.get(vmId) ?? null;
  const nextTitle = formatSdl3WindowTitle(vm, frontApp, true, mcpControl, store.upgradeDiscStatusByVm.get(vmId));
  if (store.sdl3WindowTitleByVm.get(vmId) === nextTitle) return;
  try {
    await invoke("set_vm_window_title", { id: vmId, title: nextTitle });
    store.sdl3WindowTitleByVm.set(vmId, nextTitle);
  } catch {
    // RPC may still be initializing or shutting down; retain safe state.
  }
}

export async function pollSdl3FrontApp(vm: VmProfile): Promise<void> {
  if (!store.runningVmIds.has(vm.id)) return;
  const generation = store.sdl3GuestScreens.token(vm.id);
  if (store.sdl3FrontAppInFlight.get(vm.id) === generation) return;
  store.sdl3FrontAppInFlight.set(vm.id, generation);
  try {
    const raw = await invoke<string>("rpc_ui_snapshot", { id: vm.id });
    if (!store.runningVmIds.has(vm.id) || !store.sdl3GuestScreens.isCurrent(vm.id, generation)) return;
    store.sdl3GuestScreens.observe(vm.id, generation, raw);
    const prevFront = store.consoleFrontAppByVm.get(vm.id) ?? null;
    const frontApp = settledFrontApp(parseUiSnapshotFrontApp(raw), prevFront);
    store.consoleFrontAppByVm.set(vm.id, frontApp);
    if (prevFront !== frontApp && store.currentView === "library" && store.selectedVmId === vm.id) {
      const frontEl = document.querySelector<HTMLElement>(".sdl3-running-panel [data-sdl3-front-app]");
      if (frontEl) applyTextIfChanged(frontEl, formatFrontAppDisplay(frontApp));
      else store.requestRender();
    }
    if (ensureUpgradeDiscStatusBeforeSync(vm)) return;
    const nextTitle = formatSdl3WindowTitle(
      vm,
      frontApp,
      true,
      store.mcpControlByVm.get(vm.id) ?? null,
      store.upgradeDiscStatusByVm.get(vm.id),
    );
    if (store.sdl3WindowTitleByVm.get(vm.id) !== nextTitle) {
      await invoke("set_vm_window_title", { id: vm.id, title: nextTitle });
      store.sdl3WindowTitleByVm.set(vm.id, nextTitle);
    }
  } catch {
    // RPC may still be initializing or shutting down; retain safe state.
  } finally {
    if (store.sdl3FrontAppInFlight.get(vm.id) === generation) store.sdl3FrontAppInFlight.delete(vm.id);
  }
}

async function processSdl3CloseRequest(vmId: string): Promise<void> {
  try {
    const vm = store.vms.find((candidate) => candidate.id === vmId);
    if (!vm) return;
    store.revealLibraryMac(vm.id);
    store.requestRender();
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
      if (!store.snapshotBusyByVm.has(vm.id)) {
        store.hooks.triggerVmAction("suspend-to-disk", vm.id);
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
        busy: () => store.storageBusy,
        body: `
          <p>This immediately terminates the emulator. Anything the guest has not already
            saved <strong>will be lost</strong>.</p>`,
      })) return;
      await invoke("force_stop_vm", { id: vm.id });
    }
  } catch (err) {
    showToast(`Could not close the Mac window: ${errorMessage(err)}`, "error", 8000);
  }
}

export async function handleSdl3CloseRequested(vmId: string): Promise<void> {
  if (store.sdl3ClosePendingVms.has(vmId) || !store.runningVmIds.has(vmId)) return;
  store.sdl3ClosePendingVms.add(vmId);
  store.sdl3CloseQueue.push(vmId);
  if (store.sdl3CloseDrainActive) return;
  store.sdl3CloseDrainActive = true;
  try {
    while (store.sdl3CloseQueue.length > 0) {
      const nextVmId = store.sdl3CloseQueue.shift()!;
      try {
        if (!store.runningVmIds.has(nextVmId)) continue;
        await processSdl3CloseRequest(nextVmId);
      } finally {
        store.sdl3ClosePendingVms.delete(nextVmId);
      }
    }
  } finally {
    store.sdl3CloseDrainActive = false;
  }
}

export async function syncSdl3ChromeForVm(vmId: string, force = false): Promise<void> {
  if (store.isSettingsWindow || store.isAssistantWindow || store.currentView !== "library") return;
  if (!store.runningVmIds.has(vmId)) return;
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  if (ensureUpgradeDiscStatusBeforeSync(vm)) return;
  if (!store.writableVolumesByVm.has(vm.id) && !store.sdl3WritableVolumesPending.has(vm.id)) {
    store.sdl3WritableVolumesPending.add(vm.id);
    void refreshWritableVolumes(vm.id)
      .then(() => {
        if (store.currentView === "library" && store.selectedVmId === vm.id) store.requestRender();
        if (store.runningVmIds.has(vm.id)) void syncSdl3ChromeForVm(vm.id);
      })
      .finally(() => store.sdl3WritableVolumesPending.delete(vm.id));
  }
  if (!store.guestToolsStatusByVm.has(vm.id) && !store.sdl3GuestToolsStatusPending.has(vm.id)) {
    store.sdl3GuestToolsStatusPending.add(vm.id);
    void refreshGuestToolsStatus(vm.id, false).finally(() => store.sdl3GuestToolsStatusPending.delete(vm.id));
  } else if (store.guestToolsStatusByVm.has(vm.id)) {
    maybePromptGuestTools(vm.id);
  }
  const unclassicDiskAttached = store.unclassicDiskAttachedVmIds.has(vm.id);
  const transientDiscAttached = store.transientDiscAttachedVmIds.has(vm.id);
  const guestTools = guestToolsReadinessFor(vm);
  const writableStatus = writableVolumesFor(vm.id);
  const writableSupported = writableStatus ? writableStatus.supported : opticalDeviceReadiness(vm).ready;
  const deviceView = {
    running: true,
    hasWorkDisk: writableStatus?.hasWorkDisk ?? false,
    workDiskOnTheMac: Boolean(workDiskVolume(vm.id)?.present),
    writableVolumesSupported: writableSupported,
    unclassicDiskAttached,
    transientDiscAttached,
  };
  const reason = (kind: DeviceKind) =>
    deviceMenuItems(kind, vm, deviceView).find((item) => item.explanation)?.label ?? null;
  const resLabel = store.sdl3GuestScreens.label(vm.id);
  const openMacs = [...store.runningVmIds]
    .map((candidateId) => store.vms.find((candidate) => candidate.id === candidateId))
    .filter((candidate): candidate is VmProfile => Boolean(candidate))
    .map((candidate) => ({ id: candidate.id, name: candidate.name }));
  const stateJson = buildSdl3ChromePayload({
    vm_id: vm.id,
    mac_name: vm.name,
    os_version: dockOsVersionForVm(vm, store.upgradeDiscStatusByVm.get(vm.id)),
    resolution_locked: store.sdl3ResolutionLocked.has(vm.id),
    host_muted: store.sdl3HostAudioQuietByVm.get(vm.id) ?? false,
    mouse_grabbed: store.sdl3MouseGrabbedByVm.get(vm.id) ?? false,
    fullscreen: store.sdl3FullscreenByVm.get(vm.id) ?? false,
    seamless: store.sdl3SeamlessByVm.get(vm.id) ?? false,
    can_restart: canRestartMac(vm),
    snapshot_busy: store.snapshotBusyByVm.has(vm.id) || Boolean(os93SnapshotRestriction(vm)) || transientDiscAttached,
    can_use_optical: opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached,
    has_disc: !usesOs93SetupCd(vm) && Boolean(vm.runtime_optical_media),
    optical_label: usesOs93SetupCd(vm) ? os93DiscLabel(vm) : vm.runtime_optical_media ? discLabelFor(vm.runtime_optical_media) : null,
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
  if (!force && store.sdl3LastChromeJsonByVm.get(vm.id) === stateJson) return;
  try {
    await invoke("sync_vm_sdl3_chrome", { id: vm.id, stateJson });
    store.sdl3LastChromeJsonByVm.set(vm.id, stateJson);
  } catch {
    // RPC server may still be initializing; next poll retries automatically.
  }
}

export async function handleSdl3ResizeRequested(
  vmId: string,
  width: number,
  height: number,
  browse = false,
): Promise<void> {
  if (!mayRequestDisplayResize(store.runningVmIds.has(vmId), store.sdl3ResolutionLocked.has(vmId), browse)) return;
  const existing = store.sdl3ResizeSessions.get(vmId);
  if (existing) {
    existing.request(width, height, browse);
    return;
  }
  const token = store.sdl3ResizeSessions.beginRequest(vmId);
  let runId: number;
  try {
    const runs = await invoke<Record<string, { runId: number }>>("get_vm_launch_times");
    runId = runs[vmId]?.runId;
  } catch {
    return;
  }
  if (!mayRequestDisplayResize(store.runningVmIds.has(vmId), store.sdl3ResolutionLocked.has(vmId), browse)) return;
  const controller = store.sdl3ResizeSessions.forRun(vmId, token, runId, () =>
    new ConsoleResizeCoordinator({
      rpc: async (action, ticket, w = 0, h = 0) =>
        parseDisplayResizeState(
          await invoke<string>("rpc_display_resize", { id: vmId, action, ticket, width: w, height: h }),
        ),
      unchanged: (state) => {
        if (state.viewportWidth === state.currentWidth && state.viewportHeight === state.currentHeight) return;
        showToast(
          `Mac resolution unchanged (${state.currentWidth} × ${state.currentHeight}). Use Display & Resolution to choose another size.`,
          "info",
          5000,
        );
      },
      current: () => store.runningVmIds.has(vmId) && store.sdl3ResizeSessions.isCurrent(vmId, runId),
      sleep: (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
      update: (state) => {
        if (state) store.sdl3ResizeStateByVm.set(vmId, state);
        else store.sdl3ResizeStateByVm.delete(vmId);
        updateSdl3ResizePresentation(vmId, state);
      },
      fail: (message) => showToast(message.replace(/^Error: /, ""), "error"),
      askApproval: async (plan, signal) => {
        store.revealLibraryMac(vmId);
        store.requestRender();
        const thisWindow = getCurrentWindow();
        await thisWindow.show().catch(() => {});
        await thisWindow.unminimize().catch(() => {});
        await thisWindow.setFocus().catch(() => {});
        return showConsoleResizeConfirmation(plan, signal);
      },
    }));
  controller?.request(width, height, browse);
}

export async function chooseSdl3Resolution(vmId: string): Promise<void> {
  if (!store.runningVmIds.has(vmId)) return;
  const generation = store.sdl3GuestScreens.token(vmId);
  try {
    const frame = await invoke<WindowFrame>("get_vm_window_frame", { id: vmId });
    if (!store.runningVmIds.has(vmId) || !store.sdl3GuestScreens.isCurrent(vmId, generation)) return;
    await handleSdl3ResizeRequested(vmId, frame.width, frame.height, true);
  } catch {
    if (store.runningVmIds.has(vmId) && store.sdl3GuestScreens.isCurrent(vmId, generation)) {
      showToast("The Mac's display is not available yet. Try again after its desktop appears.", "error");
    }
  }
}

export async function handleSdl3FilesDropped(vmId: string, paths: string[]): Promise<void> {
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

export async function dispatchSdl3MenuCommand(vmId: string, command: string): Promise<void> {
  if (!command) return;
  if (command.startsWith("window.focus:")) {
    const focusId = command.slice("window.focus:".length);
    if (focusId) {
      await invoke("raise_vm_window", { id: focusId, activationToken: null }).catch((err) => {
        showToast(`Could not focus Mac window: ${errorMessage(err)}`, "error", 5000);
      });
    }
    return;
  }
  switch (command) {
    case "window.library":
      store.currentView = "library";
      if (vmId) store.revealLibraryMac(vmId);
      store.requestRender();
      await bringLibraryWindowToFront();
      return;
    case "file.newmac":
      await bringLibraryWindowToFront();
      store.hooks.triggerVmAction("wizard", "");
      return;
    case "file.import":
      await bringLibraryWindowToFront();
      store.hooks.triggerVmAction("import-prefs", "");
      return;
    case "help.acknowledgements":
      await bringLibraryWindowToFront();
      store.hooks.triggerVmAction("show-acknowledgements", "");
      return;
    case "help.faq":
      await bringLibraryWindowToFront();
      store.hooks.triggerVmAction("show-help", "");
      return;
    case "help.bug_report":
    case "help.bugreport":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("bug-report", vmId);
      return;
    case "view.lock_resolution":
      store.hooks.triggerVmAction("toggle-sdl3-resolution-lock", vmId);
      return;
    case "view.resolution":
      await chooseSdl3Resolution(vmId);
      return;
    case "view.fullscreen":
    case "toggle_fullscreen":
      store.hooks.triggerVmAction("toggle-sdl3-fullscreen", vmId);
      return;
    case "view.seamless":
      store.hooks.triggerVmAction("toggle-sdl3-seamless", vmId);
      return;
    case "view.seamless_entered":
      store.sdl3SeamlessByVm.set(vmId, true);
      void syncSdl3ChromeForVm(vmId);
      store.requestRender();
      return;
    case "view.seamless_exited":
      store.sdl3SeamlessByVm.set(vmId, false);
      void syncSdl3ChromeForVm(vmId);
      store.requestRender();
      return;
    case "mac.mute":
      store.hooks.triggerVmAction("toggle-sdl3-audio", vmId);
      return;
    case "mac.pointer_grab":
      store.hooks.triggerVmAction("toggle-sdl3-pointer-grab", vmId);
      return;
    case "mac.screenshot":
      store.hooks.triggerVmAction("capture-sdl3-screenshot", vmId);
      return;
    case "mac.settings":
    case "mac.configure":
      await store.hooks.openMacSettings(vmId, "general");
      return;
    case "mac.shutdown":
      try {
        await invoke("request_guest_shutdown", { id: vmId });
        showToast("Shut down requested…", "info", 4000);
      } catch (err) {
        showToast(`Could not shut down this Mac: ${errorMessage(err)}`, "error", 8000);
      }
      return;
    case "mac.restart": {
      const targetVm = store.vms.find((candidate) => candidate.id === vmId);
      if (targetVm && !canRestartMac(targetVm)) {
        showToast("Restart is unavailable for this Mac configuration.", "info", 5000);
        return;
      }
      await requestGuestRestart(vmId);
      return;
    }
    case "mac.savesnapshot":
      store.snapshotRaiseLibraryOnError.add(vmId);
      store.hooks.triggerVmAction("save-snapshot", vmId);
      return;
    case "mac.suspend":
      store.snapshotRaiseLibraryOnError.add(vmId);
      store.hooks.triggerVmAction("suspend-to-disk", vmId);
      return;
    case "mac.forcestop": {
      const targetVm = store.vms.find((candidate) => candidate.id === vmId);
      if (!targetVm) return;
      await bringLibraryWindowToFront(vmId);
      if (!await askConfirm({
        id: "sdl3-force-stop-confirm",
        title: `Force Stop “${targetVm.name}”?`,
        confirmLabel: "Force Stop",
        destructive: true,
        busy: () => store.storageBusy,
        body: `
          <p>This immediately terminates the emulator. Anything the guest has not already
            saved <strong>will be lost</strong>.</p>`,
      })) return;
      await invoke("force_stop_vm", { id: vmId }).catch((err) => {
        showToast(`Could not force stop this Mac: ${errorMessage(err)}`, "error", 8000);
      });
      return;
    }
    case "devices.optical.insert":
    case "devices.insertdisc":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("insert-runtime-optical", vmId);
      return;
    case "devices.optical.eject":
    case "devices.ejectdisc":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("eject-runtime-optical", vmId);
      return;
    case "devices.optical.library":
    case "devices.softwarelibrary":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("show-catalog", vmId);
      return;
    case "devices.classicsoftware":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("show-classic-software", vmId);
      return;
    case "devices.optical.guesttools":
      await bringLibraryWindowToFront(vmId);
      await insertGuestTools(vmId);
      return;
    case "devices.stage":
    case "devices.insertfolder":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("insert-software-folder", vmId);
      return;
    case "devices.workdisk.open": {
      await bringLibraryWindowToFront(vmId);
      const workDisk = workDiskVolume(vmId);
      if (workDisk?.present) {
        await store.hooks.handOverVolume(vmId, workDisk.path);
      } else {
        await store.hooks.openMacSettings(vmId, "work-disk");
      }
      return;
    }
    case "devices.workdisk.attach":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("work-disk-attach", vmId);
      return;
    case "devices.workdisk.attachimage":
      await bringLibraryWindowToFront(vmId);
      store.hooks.triggerVmAction("attach-writable-disk-image", vmId);
      return;
    case "devices.workdisk.detach":
      store.hooks.triggerVmAction("work-disk-detach", vmId);
      return;
    case "devices.sharedfolder":
    case "devices.sharedfolder.open":
      await store.hooks.openMacSettings(vmId, "shared-folder");
      return;
    default: {
      if (store.hooks.dispatchLibraryMenuCommand(command)) return;
      const mapped = actionForMenuCommand(command);
      if (mapped) store.hooks.triggerVmAction(mapped, vmId);
    }
  }
}

export async function handleGuestSettingsAction(
  vmId: string,
  event: { kind: string; target: string; value?: boolean | null; value_str?: string | null },
): Promise<void> {
  const parsed = parseGuestSettingsAction(event);
  if (!parsed) return;
  if (parsed.kind === "open_section") {
    await store.hooks.openMacSettings(vmId, parsed.section, { activateHost: true });
    return;
  }
  if (!store.runningVmIds.has(vmId)) return;
  switch (parsed.toggle) {
    case "audio_mute":
      try {
        await invoke("set_vm_host_audio_quiet", { id: vmId, quiet: parsed.value });
        store.sdl3HostAudioQuietByVm.set(vmId, parsed.value);
        store.sdl3LastChromeJsonByVm.delete(vmId);
        void syncSdl3ChromeForVm(vmId, true);
        store.requestRender();
      } catch (err) {
        showToast(`Could not change host sound: ${errorMessage(err)}`, "error", 6000);
      }
      break;
    case "resolution_lock":
      if (parsed.value) {
        store.sdl3ResolutionLocked.add(vmId);
      } else {
        store.sdl3ResolutionLocked.delete(vmId);
      }
      store.sdl3LastChromeJsonByVm.delete(vmId);
      void syncSdl3ChromeForVm(vmId, true);
      store.requestRender();
      break;
    case "printer_open_preview":
      try {
        await invoke("update_vm_setting", {
          id: vmId,
          key: "printer_open_preview",
          value: parsed.value ? "true" : "false",
        });
        const vm = store.vms.find((candidate) => candidate.id === vmId);
        if (vm) vm.printer_open_preview = parsed.value;
        store.sdl3LastChromeJsonByVm.delete(vmId);
        void syncSdl3ChromeForVm(vmId, true);
        store.requestRender();
      } catch (err) {
        showToast(`Could not change Open in Preview: ${errorMessage(err)}`, "error", 6000);
      }
      break;
  }
}

export async function handleSdl3ConsoleEvent(envelope: Sdl3ConsoleEventEnvelope): Promise<void> {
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
        void store.hooks.syncMacMenu();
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
      if (!store.snapshotBusyByVm.has(id)) {
        store.snapshotRaiseLibraryOnError.add(id);
        store.hooks.triggerVmAction("suspend-to-disk", id);
      }
      break;
    case "sleep_state":
      if (store.hangWatches.setSleeping(id, event.sleeping) && store.currentView === "library" && store.selectedVmId === id) {
        store.requestRender();
      }
      break;
    case "hang_state":
      if (store.hangWatches.setHangState(id, event.hanging, event.reason) && store.currentView === "library" && store.selectedVmId === id) {
        store.requestRender();
      }
      break;
    case "user_input_observed":
      // Handled in supervisor.rs (pauses MCP control); not emitted to WebView.
      break;
  }
}

export async function openConsoleWindow(
  vmId: string,
  focus = true,
  settingsSectionToOpen?: string,
) {
  void restoreSdl3WindowFrame(vmId);
  void refreshWritableVolumes(vmId).then(() => void syncSdl3ChromeForVm(vmId));
  void syncSdl3ChromeForVm(vmId);
  if (settingsSectionToOpen) {
    await store.hooks.openMacSettings(vmId, settingsSectionToOpen);
  }
  if (focus) {
    try {
      await invoke("show_vm_window", { id: vmId });
    } catch (err) {
      showToast(errorMessage(err), "error", 5000);
    }
  }
}

function consoleDeviceIcon(kind: "disk" | "optical"): string {
  return `<span class="console-device-status__icon" aria-hidden="true">${workspaceIcon(kind === "disk" ? "system-disk" : "optical", 20)}</span>`;
}

export function renderConsoleDeviceStatuses(vm: VmProfile, isRunning: boolean): string {
  const unclassicHoldsOptical = isRunning && !vm.runtime_optical_media && store.unclassicDiskAttachedVmIds.has(vm.id);
  const installer = startupInstallerPath(vm);
  const discLabel = usesOs93SetupCd(vm) ? os93DiscLabel(vm) : vm.runtime_optical_media
    ? discLabelFor(vm.runtime_optical_media)
    : installer
      ? `Startup disc · ${discLabelFor(installer)}`
      : unclassicHoldsOptical
        ? "In use by UnClassic"
        : "No disc inserted";
  const activityAttrs = (kind: "system" | "exchange" | "optical") => {
    const saved = store.consoleDeviceActivitySnapshot.get(`${vm.id}:${kind}`);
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

function updateConsoleDeviceIndicator(
  vmId: string,
  kind: "system" | "exchange" | "optical",
  active: boolean,
  writing: boolean,
) {
  const indicator = document.querySelector<HTMLElement>(`[data-device-activity="${kind}"]`);
  if (!indicator || (indicator.dataset?.id && indicator.dataset.id !== vmId)) return;
  const icon = indicator.querySelector<HTMLElement>(".console-device-status__icon");
  indicator.dataset.activityAccentEvents ||= "0";
  const key = `${vmId}:${kind}`;
  if (active) {
    store.consoleActivityHoldUntil.set(key, performance.now() + CONSOLE_ACTIVITY_MIN_VISIBLE_MS);
  } else if (performance.now() < (store.consoleActivityHoldUntil.get(key) ?? 0)) {
    return;
  }
  indicator.classList.toggle("console-device-status--active", active);
  const label = indicator.querySelector<HTMLElement>("[data-activity-label]");
  if (label) label.textContent = deviceActivityText(active, writing);
  const snapshot = store.consoleDeviceActivitySnapshot.get(key) ?? {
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
        const accentEvents = Number(indicator.dataset.activityAccentEvents || "0") + 1;
        snapshot.accentEvents = accentEvents;
        snapshot.lastAccentColor = activeColor;
        indicator.dataset.activityAccentEvents = String(accentEvents);
        indicator.dataset.activityLastAccentColor = activeColor;
      }
    }
  }
  store.consoleDeviceActivitySnapshot.set(key, snapshot);
}

export async function pollConsoleDeviceActivity(vmId: string) {
  const sdl3LibraryActive = !store.isSettingsWindow
    && !store.isAssistantWindow
    && store.currentView === "library";
  const hasPendingSwap = store.pendingOpticalSwapRetryByVm.has(vmId);
  if (store.consoleActivityPollBusy.has(vmId) || !sdl3LibraryActive || (store.selectedVmId !== vmId && !hasPendingSwap) || !store.runningVmIds.has(vmId)) return;
  store.consoleActivityPollBusy.add(vmId);
  try {
    const counters = parseConsoleDeviceCounters(await invoke<string>("rpc_get_stats", { id: vmId }));
    if (!counters) return;
    const previous = store.consoleActivityLastByVm.get(vmId) ?? null;
    store.consoleActivityLastByVm.set(vmId, counters);
    if (!previous) return;
    const systemWriting = counters.systemWrites !== previous.systemWrites;
    const exchangeWriting = counters.exchangeWrites !== previous.exchangeWrites;
    updateConsoleDeviceIndicator(vmId, "system", systemWriting || counters.systemReads !== previous.systemReads, systemWriting);
    updateConsoleDeviceIndicator(vmId, "exchange", exchangeWriting || counters.exchangeReads !== previous.exchangeReads, exchangeWriting);
    updateConsoleDeviceIndicator(vmId, "optical", counters.opticalReads !== previous.opticalReads, false);
    if (!usesOs93SetupCd(store.vms.find((vm) => vm.id === vmId)) && counters.guestEjects > previous.guestEjects) {
      void (async () => {
        try {
          await invoke("eject_runtime_optical", { id: vmId });
          store.vms = await store.hooks.loadVms();
          await emit("vm-updated", { id: vmId });
          const pendingSwapRetry = store.pendingOpticalSwapRetryByVm.get(vmId);
          if (pendingSwapRetry) {
            pendingSwapRetry();
          } else {
            showToast("Disc ejected in Mac OS; released", "success");
          }
          store.requestRender();
        } catch (err) {
          showToast(
            `Mac OS ejected the disc but the host could not release it: ${errorMessage(err)}. Use the Eject button to release it manually.`,
            "error",
            10000,
          );
        }
      })();
    }
  } catch {
    // Mac launch/exit can race one poll.
  } finally {
    store.consoleActivityPollBusy.delete(vmId);
  }
}

export function showConsoleDecision<T extends string>(options: {
  id: string;
  titleId: string;
  descriptionId: string;
  html: string;
  attr: "closeDecision" | "powerDecision";
  initialFocus: T;
  opener?: HTMLElement | null;
}): Promise<T> {
  const selectorAttr = options.attr === "closeDecision" ? "data-close-decision" : "data-power-decision";
  return openModal<T>({
    id: options.id,
    overlayClass: "console-close-overlay",
    titleId: options.titleId,
    describedBy: options.descriptionId,
    customPanel: true,
    body: options.html,
    opener: options.opener,
    cancelValue: "cancel" as T,
    busy: () => null,
    wire: (shell) => {
      for (const button of shell.queryAll<HTMLButtonElement>(`[${selectorAttr}]`)) {
        button.addEventListener("click", () => {
          const decision = button.dataset[options.attr] as T | undefined;
          if (!decision) return;
          if (decision === "cancel") shell.cancel();
          else shell.resolveWith(decision);
        });
      }
      return shell.query<HTMLButtonElement>(`[${selectorAttr}="${options.initialFocus}"]`);
    },
  });
}

export function showConsoleCloseDecision(
  vm: VmProfile,
  options?: { canRestart?: boolean },
): Promise<ConsoleCloseDecision> {
  return showConsoleDecision<ConsoleCloseDecision>({
    id: "console-close-modal",
    titleId: "console-close-title",
    descriptionId: "console-close-description",
    html: renderConsoleCloseDecision(vm.name, {
      ...options,
      canSuspend: !os93SnapshotRestriction(vm) && !store.transientDiscAttachedVmIds.has(vm.id),
    }),
    attr: "closeDecision",
    initialFocus: "keep-running",
  });
}

export async function requestGuestRestart(id: string): Promise<void> {
  const runId = await invoke<number>("request_guest_restart", { id });
  if (id) store.guestVmRuntimeStatusByVm.restartPending(id, runId);
  showToast("Restart requested…", "info", 5000);
}

export async function setMacSleep(id: string, wantSleep: boolean): Promise<void> {
  try {
    const sleeping = await invoke<boolean>("set_vm_sleep", { id, sleeping: wantSleep });
    if (sleeping) {
      store.sleepingVmIds.add(id);
    } else {
      store.sleepingVmIds.delete(id);
      store.unclassicDiskAttachedVmIds.delete(id);
      store.transientDiscAttachedVmIds.delete(id);
    }
    store.requestRender();
  } catch (err) {
    console.error(`Failed to ${wantSleep ? "sleep" : "wake"} Mac:`, err);
    showToast(
      `Couldn't ${wantSleep ? "put this Mac to sleep" : "wake this Mac"}: ${errorMessage(err)}`,
      "error",
      6000,
    );
  }
}

export function showConsolePowerDecision(
  vm: VmProfile,
  opener?: HTMLElement | null,
): Promise<ConsolePowerDecision> {
  return showConsoleDecision<ConsolePowerDecision>({
    id: "console-power-modal",
    titleId: "console-power-title",
    descriptionId: "console-power-description",
    html: renderConsolePowerDecision(vm.name, canRestartMac(vm), store.sleepingVmIds.has(vm.id)),
    attr: "powerDecision",
    initialFocus: "cancel",
    opener,
  });
}

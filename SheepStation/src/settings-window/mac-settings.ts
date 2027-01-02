import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import { open as openExternal } from "@tauri-apps/plugin-shell";
import {
  changeSoftwareDisc,
  refreshGuestToolsStatus,
  refreshHostMediaDevices,
  refreshMachineCapabilityStatus,
  refreshMachineTypeStatus,
  writableVolumesFor,
} from "../library/media-modals.ts";
import { openDialog } from "../native-dialog.ts";
import { settingsHelpContent } from "../settings/context-help.ts";
import { normalizeCpuClockMhz } from "../settings/cpu-clock.ts";
import { cpuSpeedLabel, normalizeCpuSpeedPct } from "../settings/cpu-speed.ts";
import { bindMatchDeviceDisplay, customScreenPreference } from "../settings/custom-resolution.ts";
import { normalizeDiskTransferMode } from "../settings/disk-transfer-mode.ts";
import { diskSummary, type DiskService } from "../settings/guest-services.ts";
import {
  guestVmChoice,
  planLegacyGuestVmMigration,
  resolveGuestVmChange,
  withoutGuestVmPair,
} from "../settings/guest-vm-choice.ts";
import { hardwareSummary, renderHardwarePage, unclassicSummary } from "../settings/hardware-pages.ts";
import {
  currentMachineCapability,
  evaluateCapabilitySnapshotGuard,
  type MachineCapabilitySetting,
} from "../settings/machine-capability.ts";
import { renderMacSettingsPanel } from "../settings/mac-settings-panel.ts";
import { getPref, loadVmPrefs, prefsLoadedFor, setPrefsLoadedFor } from "../settings/prefs-cache.ts";
import { bindRuntimeToggles } from "../settings/runtime-toggle.ts";
import {
  normalizeAdbPollHz,
  normalizeMouseGrabScale,
  vdeHostStatusText,
  type VdeHostStatus,
} from "../settings/sections.ts";
import {
  NEW_CLASSIC_DELETE_CONFIRM,
  NEW_CLASSIC_REVERT_CONFIRM,
  NEW_CLASSIC_WARNING,
  currentSystemArchitecture,
  resolveSystemArchitectureChange,
  type SystemArchitecture,
} from "../settings/system-architecture.ts";
import { explainedErrorText, explainMediaError } from "../shared/action-errors.ts";
import { askConfirm, askText } from "../shared/ask.ts";
import { errorMessage } from "../shared/command-error.ts";
import {
  DEBUG_ENV_KEYS,
  VM_DEBUG_ENV_UPDATED_EVENT,
  debugEnvStorageKey,
  filterDebugEnvVars,
  readStoredDebugEnvRecord,
  writeDebugEnvVars,
  type DebugEnvUpdatedPayload,
} from "../shared/debug-env.ts";
import { escapeHtml } from "../shared/escape.ts";
import { fileName } from "../shared/format.ts";
import type { DiskBackup, EmulatorStatus, SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import { openModal } from "../shared/modal-shell.ts";
import { NATIVE_NVRAM_CONFIRM, NATIVE_NVRAM_RESET_CONFIRM, nativeNvramConfirmFor, nativeNvramSettingState } from "../shared/native-nvram-choice.ts";
import { pickFile } from "../shared/pick-file.ts";
import { showToast } from "../shared/toast.ts";
import { VdeLaunchNotice, type VdeLaunchReport } from "../shared/vde-launch-notice.ts";
import { store } from "../state/app-store.ts";
import { discLabelFor, withStorageBusy } from "../state/ui-helpers.ts";
import { runInstallPdfConverter, unclassic } from "./app-settings.ts";

export const ALL_SETTINGS_SECTIONS = [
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
  ["automation", "Automation (MCP)", "⌘", "Connectivity"],
  ["storage", "Storage & Recovery", "▤", "Support"],
  ["compatibility", "ROM & Compatibility", "◇", "Support"],
  ["advanced", "Advanced", "⚙", "Support"],
  ["debug", "Diagnostics", "◇", "Support"],
] as const;

export function settingsSections(): ReadonlyArray<readonly [string, string, string, string]> {
  return ALL_SETTINGS_SECTIONS.filter(([key]) => key !== "debug" || store.developerToolsEnabled);
}

export async function refreshDiskService(id: string, action?: string, token?: string, folder?: string) {
  const request = ++store.diskRequest;
  let next: DiskService | null = null;
  try {
    if (store.runningVmIds.has(id)) {
      next = await invoke<DiskService | null>("guest_services_status", { id, action, token, folder });
      if (action === "save") showToast("Saved SheepDisk.txt", "success");
    }
  } catch (error) {
    if (action) {
      showToast(errorMessage(error), "error");
      return;
    }
  }
  if (request !== store.diskRequest || id !== store.selectedVmId || JSON.stringify(next) === JSON.stringify(store.diskService)) return;
  store.diskService = next;
  if (store.settingsSection === "guest-services") store.requestRender();
  else {
    const label = document.querySelector('[data-section="guest-services"] small');
    if (label) label.textContent = diskSummary(next, store.runningVmIds.has(id));
  }
}

export async function refreshVmBackups(vmId: string): Promise<void> {
  try {
    store.vmBackups.set(vmId, await invoke<DiskBackup[]>("list_vm_backups", { id: vmId }));
  } catch {
    store.vmBackups.set(vmId, []);
  }
}

export function finishConfigurationSave(): void {
  store.pendingConfigurationSaveCount = Math.max(0, store.pendingConfigurationSaveCount - 1);
  if (store.pendingConfigurationSaveCount !== 0) return;
  const waiters = store.pendingConfigurationSaveWaiters;
  store.pendingConfigurationSaveWaiters = [];
  waiters.forEach((resolve) => resolve());
}

export function waitForConfigurationSaves(): Promise<void> {
  if (store.pendingConfigurationSaveCount === 0) return Promise.resolve();
  return new Promise((resolve) => store.pendingConfigurationSaveWaiters.push(resolve));
}

export async function openMacSettings(
  vmId: string,
  section = "general",
  options?: { activateHost?: boolean },
): Promise<void> {
  if (store.isSettingsWindow && store.selectedVmId === vmId) {
    if (settingsSections().some(([key]) => key === section) && store.settingsSection !== section) {
      store.settingsSection = section;
      store.requestRender();
    }
    return;
  }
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
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  const win = new WebviewWindow(label, {
    url: `index.html?settings=${encodeURIComponent(vmId)}&section=${encodeURIComponent(section)}`,
    title: `Settings for “${vm?.name || "this Mac"}”`,
    width: 780,
    height: 864,
    minWidth: 700,
    minHeight: 460,
    resizable: true,
    center: true,
  });
  void win.once("tauri://created", () => {
    void win.show().catch(() => {});
    if (options?.activateHost) {
      void invoke("activate_host_app_macos").catch(() => {});
    }
    void win.setFocus().catch(() => {});
  });
  void win.setFocus().catch(() => {});
  void win.once("tauri://error", (event) => showToast(`Could not open settings: ${errorMessage(event.payload)}`, "error"));
}

export function ensurePrefsLoaded(): void {
  if (store.selectedVmId && store.selectedVmId !== prefsLoadedFor()) {
    const targetId = store.selectedVmId;
    loadVmPrefs(targetId).then(() => {
      if (store.selectedVmId === targetId) {
        setPrefsLoadedFor(targetId);
        store.requestRender();
      }
    });
  }
}

export async function refreshSnapshotsForSettings(vmId: string, rerender = true): Promise<SnapshotSummary[]> {
  const list = await invoke<SnapshotSummary[]>("list_vm_snapshots", { id: vmId });
  const prev = store.snapshotsByVm.get(vmId);
  const wasLoaded = store.snapshotsLoadedForVm.has(vmId);
  store.snapshotsByVm.set(vmId, list);
  store.snapshotsLoadedForVm.add(vmId);
  if (rerender && store.selectedVmId === vmId && (!wasLoaded || JSON.stringify(prev) !== JSON.stringify(list))) {
    store.requestRender();
  }
  return list;
}

export function renderSettings(): string {
  const vm = store.vms.find((candidate) => candidate.id === store.selectedVmId);
  if (vm && !store.guestToolsStatusByVm.has(vm.id)) void refreshGuestToolsStatus(vm.id);
  if (vm && !store.machineTypeStatusByVm.has(vm.id)) void refreshMachineTypeStatus(vm.id);
  if (vm && !store.machineCapabilityStatusByVm.has(vm.id)) void refreshMachineCapabilityStatus(vm.id);
  if (vm && !store.snapshotsLoadedForVm.has(vm.id)) void refreshSnapshotsForSettings(vm.id).catch(() => {});
  if (vm && !store.vmPoliciesByVm.has(vm.id)) void store.refreshVmPolicies(vm.id);
  if (
    !store.hostMediaDevicesLoading
    && (store.hostMediaDevicesSnapshot === null
      || (store.settingsSection === "sound" && Date.now() - store.hostMediaDevicesLastFetchedAt > 5000))
  ) {
    void refreshHostMediaDevices();
  }
  if (!vm) {
    return `<main class="console-unavailable"><h1>Mac unavailable</h1><p>This Mac is no longer in your library.</p><button class="btn btn-secondary" data-action="back-to-library">Close</button></main>`;
  }
  const runtimeAvailable = unclassic.view.status
    ? unclassic.view.status.available
    : store.settingsUnclassicRuntimeAvailable;
  return `<main class="configuration-window">
    ${renderMacSettingsPanel(store.runningVmIds.has(vm.id), {
      sections: settingsSections(),
      chosen: store.settingsSection,
      summary: (section) => section === "unclassic"
        ? unclassicSummary(vm, runtimeAvailable)
        : section === "guest-services"
          ? diskSummary(store.diskService, store.runningVmIds.has(vm.id))
          : section === "optical" && store.runningVmIds.has(vm.id) && !vm.runtime_optical_media && store.unclassicDiskAttachedVmIds.has(vm.id)
            ? "In use by UnClassic"
            : hardwareSummary(vm, section, discLabelFor),
      content: (section) => renderHardwarePage(vm, store.runningVmIds.has(vm.id), section, {
        diskService: store.diskService,
        developerTools: store.developerToolsEnabled,
        mediaCheck: store.settingsMediaCheck,
        backups: store.vmBackups,
        debugEnvVars: getDebugEnvVars,
        discLabelFor,
        writableVolumes: writableVolumesFor(vm.id),
        guestVmRuntimeStatus: store.guestVmRuntimeStatusByVm.value(vm.id),
        sheepsslEngine: store.engineStatus ? Boolean(store.engineStatus.found && store.engineStatus.sheepssl) : null,
        sheepsslAutomaticOn: Boolean(store.engineStatus?.found && store.engineStatus.sheepsslAutomaticOn),
        sheepsslSimplifyEngine: store.engineStatus ? Boolean(store.engineStatus.found && store.engineStatus.sheepsslSimplify) : null,
        sheepsslSimplifyAutomaticOn: Boolean(store.engineStatus?.found && store.engineStatus.sheepsslSimplifyAutomaticOn),
        printerEngine: store.engineStatus ? Boolean(store.engineStatus.found && store.engineStatus.printer) : null,
        ghostscriptAvailable: store.engineStatus ? Boolean(store.engineStatus.ghostscriptAvailable) : null,
        ghostscriptSource: store.engineStatus?.ghostscriptSource ?? null,
        ghostscriptManagedInstalled: Boolean(store.engineStatus?.ghostscriptManagedInstalled),
        ghostscriptInstallerAvailable: Boolean(store.engineStatus?.ghostscriptInstallerAvailable),
        ghostscriptVersion: store.engineStatus?.ghostscriptVersion,
        ghostscriptInstallerBytes: store.engineStatus?.ghostscriptInstallerBytes,
        pdfConverterBusy: store.pdfConverterBusy,
        defaultPrinterDir: store.engineStatus?.defaultPrinterDir,
        guestTools: store.guestToolsStatusByVm.get(vm.id) ?? null,
        machineType: store.machineTypeStatusByVm.get(vm.id) ?? null,
        machineCapability: store.machineCapabilityStatusByVm.get(vm.id) ?? null,
        hostMediaDevices: store.hostMediaDevicesSnapshot,
        unclassicRuntimeAvailable: runtimeAvailable,
        unclassicDiskAttached: store.unclassicDiskAttachedVmIds.has(vm.id),
        transientDiscAttached: store.transientDiscAttachedVmIds.has(vm.id),
        unclassicView: unclassic.view,
        vmPolicies: store.vmPoliciesByVm.get(vm.id) ?? null,
        mcpControlStatus: store.mcpControlByVm.get(vm.id) ?? null,
      }),
    })}
    <footer class="configuration-window__footer"><span>Changes save automatically.</span><button class="btn btn-primary" data-action="back-to-library">Done</button></footer>
  </main>`;
}

export function refreshVdeHostStatus(): void {
  const status = document.getElementById("vde-host-status");
  if (!status || !store.selectedVmId) return;
  const displayed = getPref("ether");
  void invoke<VdeHostStatus | null>("get_vde_host_status", { id: store.selectedVmId, displayed }).then((detail) => {
    if (status.isConnected) {
      status.textContent = detail
        ? vdeHostStatusText(detail, status.dataset.customEndpoint === "true")
        : "The saved connection differs from this view. Reopen Mac Settings for the latest settings.";
    }
  }).catch(() => {
    if (status.isConnected) status.textContent = "SheepStation checks the connection at startup.";
  });
}

export function vdeLaunchNoticeFor(vmId: string): VdeLaunchNotice {
  let notice = store.vdeLaunchNoticesByVm.get(vmId);
  if (!notice) {
    notice = new VdeLaunchNotice();
    store.vdeLaunchNoticesByVm.set(vmId, notice);
  }
  return notice;
}

export async function refreshVdeLaunchReport(id: string): Promise<void> {
  const report = await invoke<VdeLaunchReport | null>("get_vde_launch_report", { id }).catch(() => null);
  if (store.selectedVmId === id && report && vdeLaunchNoticeFor(id).observe(report)) {
    store.requestRender();
  }
}

export function getDebugEnvVars(vmId: string): Record<string, string> {
  const cached = store.debugEnvVarsByVm.get(vmId);
  if (cached) return cached;
  const parsed = readStoredDebugEnvRecord(vmId);
  if (!parsed) return {};
  const safe = filterDebugEnvVars(parsed);
  store.debugEnvVarsByVm.set(vmId, safe);
  return safe;
}

export function saveDebugEnvVars(vmId: string, values: Record<string, string>): void {
  const safe = writeDebugEnvVars(vmId, values);
  store.debugEnvVarsByVm.set(vmId, safe);
  void emit(VM_DEBUG_ENV_UPDATED_EVENT, { id: vmId, values: safe });
}

export function applyDebugEnvUpdate(payload: DebugEnvUpdatedPayload | null | undefined): boolean {
  if (!payload?.id || !payload.values) return false;
  const next = filterDebugEnvVars(payload.values);
  const prev = store.debugEnvVarsByVm.get(payload.id);
  const changed = prev === undefined || JSON.stringify(prev) !== JSON.stringify(next);
  store.debugEnvVarsByVm.set(payload.id, next);
  return changed;
}

export async function migrateLegacyGuestVmStore(profiles: VmProfile[]): Promise<boolean> {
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
      // Harmless if it stays.
    }
  }
  return changed;
}

export function captureDebugEnvVars(vmId = store.selectedVmId): void {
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
  saveDebugEnvVars(vmId, next);
}

export async function applyMachineTypeSetting(select: HTMLSelectElement, vmId: string): Promise<void> {
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const value = select.value;
  store.pendingConfigurationSaveCount++;
  try {
    await invoke("update_vm_setting", { id: vmId, key: "machine_type", value });
    store.vms = await store.hooks.loadVms();
    await refreshMachineTypeStatus(vmId, false);
    await store.refreshVmPolicies(vmId, false);
    await emit("vm-updated", { id: vmId });
    showToast(store.runningVmIds.has(vmId) ? "Saved (applies on next start)" : "Saved", "success", 2000);
  } catch (err) {
    showToast(`Could not save Machine type: ${errorMessage(err)}`, "error", 6000);
  } finally {
    finishConfigurationSave();
  }
  store.requestRender();
}

export async function applyMachineCapabilitySetting(select: HTMLSelectElement, vmId: string): Promise<void> {
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  if (store.runningVmIds.has(vmId) || store.pendingStarts.has(vmId)) {
    showToast("Shut down this Mac before changing its capability profile.", "error", 6000);
    store.requestRender();
    return;
  }
  const requested: MachineCapabilitySetting = select.value === "enhanced" ? "enhanced" : "faithful";
  if (requested === currentMachineCapability(vm)) {
    return;
  }
  if (!store.snapshotsLoadedForVm.has(vmId)) {
    try {
      await refreshSnapshotsForSettings(vmId, false);
    } catch (err) {
      showToast(`Could not inspect saved snapshots before changing capability: ${errorMessage(err)}`, "error", 6000);
      store.requestRender();
      return;
    }
  }
  const guard = evaluateCapabilitySnapshotGuard(store.snapshotsByVm.get(vmId) ?? []);
  if (!guard.allowed) {
    showToast(guard.reason, "error", 8000);
    store.requestRender();
    return;
  }
  if (guard.requiresConfirmation) {
    const noun = guard.savedSnapshotCount === 1 ? "snapshot" : "snapshots";
    const confirmed = await askConfirm({
      id: "machine-capability-snapshot-confirm",
      title: requested === "faithful" ? "Switch to Faithful Mode?" : "Switch to Enhanced Mode?",
      body: `<p>This Mac has ${guard.savedSnapshotCount} saved ${noun}. Cross-capability snapshot restore is refused, so snapshots created under one capability profile cannot be restored while the other is active.</p><p class="ss-text-muted">Your saved snapshots and guest files will be kept untouched.</p>`,
      confirmLabel: requested === "faithful" ? "Switch to Faithful" : "Switch to Enhanced",
      cancelLabel: "Keep Current",
      opener: select,
      busy: () => null,
    });
    if (!confirmed) {
      store.requestRender();
      return;
    }
  }
  store.pendingConfigurationSaveCount++;
  try {
    await invoke("update_vm_setting", { id: vmId, key: "machine_capability", value: requested });
    store.vms = await store.hooks.loadVms();
    await refreshMachineCapabilityStatus(vmId, false);
    await store.refreshVmPolicies(vmId, false);
    await emit("vm-updated", { id: vmId });
    showToast("Saved", "success", 1600);
  } catch (err) {
    showToast(`Could not save capability profile: ${errorMessage(err)}`, "error", 6000);
  } finally {
    finishConfigurationSave();
  }
  store.requestRender();
}

export async function applySystemArchitectureSetting(select: HTMLSelectElement, vmId: string): Promise<void> {
  const vm = store.vms.find((candidate) => candidate.id === vmId);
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
    store.pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "system_architecture", value });
      store.vms = await store.hooks.loadVms();
      await refreshMachineCapabilityStatus(vmId, false);
      await store.refreshVmPolicies(vmId, false);
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not save System architecture: ${errorMessage(err)}`, "error", 6000);
    } finally {
      finishConfigurationSave();
    }
  }
  store.requestRender();
}

export async function applyGuestVmSetting(select: HTMLSelectElement, vmId: string): Promise<void> {
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  const value = resolveGuestVmChange(vm ? guestVmChoice(vm) : "auto", select.value);
  if (value) {
    store.pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "guest_virtual_memory", value });
      store.vms = await store.hooks.loadVms();
      await store.refreshVmPolicies(vmId, false);
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not save Virtual Memory: ${errorMessage(err)}`, "error", 6000);
    } finally {
      finishConfigurationSave();
    }
  }
  store.requestRender();
}

export async function applyNativeNvramSetting(select: HTMLSelectElement, vmId: string): Promise<void> {
  const requested = select.value === "on" ? "on" : "off";
  const vm = store.vms.find((candidate) => candidate.id === vmId);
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
    store.pendingConfigurationSaveCount++;
    try {
      await invoke("update_vm_setting", { id: vmId, key: "native_nvram", value: requested });
      store.vms = await store.hooks.loadVms();
      await store.refreshVmPolicies(vmId, false);
      await emit("vm-updated", { id: vmId });
      showToast("Saved", "success", 1600);
    } catch (err) {
      showToast(`Could not change Remember PRAM settings: ${errorMessage(err)}`, "error", 8000);
    } finally {
      finishConfigurationSave();
    }
  }
  store.requestRender();
}

export function bindSettingsInputEvents(): void {
  bindRuntimeToggles(
    document.querySelectorAll<HTMLSelectElement>("[data-action='runtime-toggle']"),
    {
      getSelectedVmId: () => store.selectedVmId,
      isRunning: (vmId) => store.runningVmIds.has(vmId),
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
        store.snapshotResyncRtcByVm.set(macId, input.checked);
      }
    });
  });

  document.querySelectorAll<HTMLElement>("[id^='debug-']").forEach((el) => {
    el.addEventListener("change", () => captureDebugEnvVars());
  });

  document.getElementById("setting-native-nvram")?.addEventListener("change", (ev) => {
    if (store.selectedVmId) void applyNativeNvramSetting(ev.currentTarget as HTMLSelectElement, store.selectedVmId);
  });
  document.getElementById("setting-guest-vm")?.addEventListener("change", (ev) => {
    if (store.selectedVmId) void applyGuestVmSetting(ev.currentTarget as HTMLSelectElement, store.selectedVmId);
  });
  document.getElementById("setting-system-architecture")?.addEventListener("change", (ev) => {
    if (store.selectedVmId) void applySystemArchitectureSetting(ev.currentTarget as HTMLSelectElement, store.selectedVmId);
  });
  document.getElementById("setting-machine-type")?.addEventListener("change", (ev) => {
    if (store.selectedVmId) void applyMachineTypeSetting(ev.currentTarget as HTMLSelectElement, store.selectedVmId);
  });
  document.getElementById("setting-machine-capability")?.addEventListener("change", (ev) => {
    if (store.selectedVmId) void applyMachineCapabilitySetting(ev.currentTarget as HTMLSelectElement, store.selectedVmId);
  });

  const mouseGrabScaleInput = document.getElementById("setting-mousegrabscale") as HTMLInputElement | null;
  const mouseGrabScaleOutput = document.getElementById("mousegrabscale-value") as HTMLOutputElement | null;
  mouseGrabScaleInput?.addEventListener("input", () => {
    const percent = normalizeMouseGrabScale(mouseGrabScaleInput.value);
    mouseGrabScaleInput.setAttribute("aria-valuetext", `${percent}%`);
    if (mouseGrabScaleOutput) mouseGrabScaleOutput.value = `${percent}%`;
  });

  document.querySelectorAll(".configuration-content input, .configuration-content select, .configuration-content textarea").forEach((el) => {
    el.addEventListener("change", async () => {
      if (!store.selectedVmId) return;
      const vmId = store.selectedVmId;
      const input = el as HTMLInputElement | HTMLSelectElement;
      const settingId = input.id;
      if (!settingId) return;
      if (settingId === "setting-screen-preset" && input.value === "custom") return;
      if (settingId === "setting-cpuclock-preset" && input.value === "custom") return;

      const mapping: Record<string, [string, (v: string) => string]> = {
        "setting-unclassic": ["unclassic", (v) => v],
        "setting-allow-mcp-automation": ["allow_mcp_automation", (v) => (v === "on" ? "true" : "false")],
        "setting-name": ["name", (v) => v],
        "setting-description": ["description", (v) => v],
        "setting-ram": ["ramsize", (v) => `${v}M`],
        "setting-screen-preset": ["screen", (v) => v],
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
        "setting-host-3d-backend": ["host_3d_backend", (v) => (v === "cpu" ? "cpu" : "auto")],
        "setting-disk-transfer-mode": ["disk_transfer_mode", normalizeDiskTransferMode],
        "setting-auto_confirm_repair": ["auto_confirm_repair", (v) => v],
        "setting-init_grab": ["init_grab", (v) => v],
        "setting-mousewheelmode": ["mousewheelmode", (v) => v],
        "setting-mousewheellines": ["mousewheellines", (v) => v],
        "setting-mousegrabscale": ["mousegrabscale", (v) => String(normalizeMouseGrabScale(v))],
        "setting-mousegrabramp": ["mousegrabramp", (v) => v],
        "setting-usbmouse16bit": ["usbmouse16bit", (v) => (v === "false" ? "false" : "true")],
        "setting-mousebus": ["mousebus", (v) => (v === "adb" || v === "usb" ? v : "auto")],
        "setting-adbpollhz": ["adbpollhz", (v) => String(normalizeAdbPollHz(v))],
        "setting-swap_opt_cmd": ["swap_opt_cmd", (v) => v],
        "setting-hotkey": ["hotkey", (v) => v],
        "setting-keycodes": ["keycodes", (v) => v],
        "setting-scale_nearest": ["scale_nearest", (v) => v],
        "setting-scale_integer": ["scale_integer", (v) => v],
        "setting-seamless": ["seamless", (v) => (v === "true" ? "true" : "false")],
        "setting-dynamic_resize": ["dynamic_resize", (v) => v],
        "setting-video_mode_list": ["video_mode_list", (v) => (v === "full" || v === "authentic" ? v : "legacy")],
        "setting-nosound": ["nosound", (v) => v],
        "setting-soundin": ["soundin", (v) => (v === "true" ? "true" : "false")],
        "setting-soundindevice": ["soundindevice", (v) => v],
        "setting-camera_enabled": ["camera_enabled", (v) => (v === "true" ? "true" : "false")],
        "setting-camera_device": ["camera_device", (v) => v],
        "setting-ethernet-adapter": ["ethernet_adapter", (v) => v],
        "setting-ether": ["ether", (v) => v],
        "setting-sheepssl": ["sheepssl", (v) => (v === "on" || v === "off" ? v : "auto")],
        "setting-sheepssl-simplify": ["sheepssl_simplify", (v) => (v === "on" || v === "off" ? v : "auto")],
        "setting-printer": ["printer", (v) => (v === "off" ? "off" : "on")],
        "setting-printer_open_preview": ["printer_open_preview", (v) => (v === "true" ? "true" : "false")],
        "setting-fastappletalk": ["fastappletalk", (v) => v],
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
        store.pendingConfigurationSaveCount++;
        const [key, transform] = entry;
        const rawValue = input instanceof HTMLInputElement && input.type === "checkbox"
          ? (input.checked ? "on" : "off")
          : input.value;
        const value = transform(rawValue);
        try {
          await invoke("update_vm_setting", { id: vmId, key, value });
          store.vms = await store.hooks.loadVms();
          await loadVmPrefs(vmId);
          if (key === "ramsize" || key === "unclassic") {
            await store.refreshVmPolicies(vmId, false);
          }
          await emit("vm-updated", { id: vmId });
          if (key === "name" && store.isSettingsWindow) {
            const updatedVm = store.vms.find((vm) => vm.id === vmId);
            if (updatedVm) await getCurrentWindow().setTitle(`Settings for “${updatedVm.name}”`);
          }
          const isRunning = store.runningVmIds.has(vmId);
          const isMetadata = key === "name" || key === "description";
          let appliedLive = false;
          if (isRunning && key === "frameskip") {
            try {
              await invoke("rpc_set_frameskip", { id: vmId, value: Number.parseInt(input.value, 10) });
              appliedLive = true;
            } catch {
              // Persisted value stays valid for next start.
            }
          } else if (isRunning && key === "cpuspeed") {
            const pct = normalizeCpuSpeedPct(input.value);
            try {
              await invoke("rpc_set_cpu_speed", { id: vmId, percent: pct });
              appliedLive = true;
            } catch (err) {
              showToast(`Saved for next start, could not update CPU speed live: ${errorMessage(err)}`, "error", 5000);
            }
          } else if (isRunning && key === "printer_open_preview") {
            appliedLive = true;
          }
          if (key === "allow_mcp_automation") {
            await emit("mcp-settings-changed", {});
            if (isRunning && value === "true") {
              showToast(
                "Host-side MCP tools are active. Use Shut Down and Start for Guest Agent actions.",
                "info",
                5000,
              );
            } else if (isRunning) {
              showToast("Automation (MCP) disabled and active MCP sessions closed", "success", 2500);
            } else {
              showToast("Saved", "success", 1600);
            }
          } else if (appliedLive) {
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
          store.requestRender();
        } catch (err) {
          store.vms = await store.hooks.loadVms();
          await loadVmPrefs(vmId);
          store.requestRender();
          showToast(`Could not save ${key}: ${errorMessage(err)}. Your other settings were saved.`, "error", 6000);
        } finally {
          finishConfigurationSave();
        }
      }
    });
    if (el.tagName === "INPUT" && (el as HTMLInputElement).type !== "number") {
      el.addEventListener("keydown", (e) => {
        if ((e as KeyboardEvent).key === "Enter") {
          (el as HTMLElement).blur();
        }
      });
    }
  });

  const presetSelect = document.getElementById("setting-screen-preset") as HTMLSelectElement | null;
  if (presetSelect) {
    presetSelect.addEventListener("change", () => {
      const customGroup = document.getElementById("custom-res-group");
      if (customGroup) {
        customGroup.style.display = presetSelect.value === "custom" ? "" : "none";
      }
    });
  }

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

/**
 * Settings actions whose async IPC writes must complete before closing a configuration window.
 * Deliberately excludes `pick-setting-printer-dir` and `reset-setting-printer-dir`, which manage
 * their own narrow `pendingConfigurationSaveCount` increments after dialog selection.
 */
export const TRACKED_CONFIGURATION_SAVE_ACTIONS: ReadonlySet<string> = new Set([
  "pick-setting-rom",
  "clear-setting-rom-override",
  "remove-disk",
  "pick-setting-disk",
  "pick-newworld-media",
  "pick-setting-extfs",
  "disconnect-setting-extfs",
  "add-extfs-root",
  "add-extfs-root-ro",
  "remove-extfs-root",
  "pick-setting-cd",
]);

export async function handleSettingsAction(
  action: string,
  target: HTMLElement,
  id: string | undefined,
): Promise<boolean> {
  const tracksSave = store.isSettingsWindow
    && store.selectedVmId !== null
    && TRACKED_CONFIGURATION_SAVE_ACTIONS.has(action);
  if (tracksSave) store.pendingConfigurationSaveCount++;
  try {
    switch (action) {
    case "settings-help": {
      const help = settingsHelpContent(target.dataset.help || "");
      if (!help) return true;
      await openModal<void>({
        id: "settings-help-modal",
        title: help.title,
        body: help.body,
        panelClass: "settings-help-panel",
        opener: target,
        cancelValue: undefined,
        busy: () => null,
        wire: (shell) => {
          const body = shell.query<HTMLElement>(".modal-panel__body");
          body?.setAttribute("tabindex", "0");
          return body;
        },
      });
      return true;
    }

    case "reset-native-nvram": {
      if (!id || !await askConfirm({
        id: "native-nvram-reset-confirm",
        destructive: true,
        title: NATIVE_NVRAM_RESET_CONFIRM.title,
        body: `<p>${escapeHtml(NATIVE_NVRAM_RESET_CONFIRM.body)}</p><p>${escapeHtml(NATIVE_NVRAM_RESET_CONFIRM.diskNote)}</p>`,
        confirmLabel: NATIVE_NVRAM_RESET_CONFIRM.confirmLabel,
        cancelLabel: NATIVE_NVRAM_RESET_CONFIRM.cancelLabel,
        opener: target,
        busy: () => store.storageBusy,
      })) return true;
      try {
        await withStorageBusy(id, "Resetting PRAM", () => invoke("reset_native_nvram", { id }));
        store.vms = await store.hooks.loadVms();
        await store.refreshVmPolicies(id, false);
        await emit("vm-updated", { id });
        showToast("PRAM reset. Previous settings are archived. Mac OS may reapply appearance from the disk.", "success", 8000);
      } catch (err) {
        showToast(`Could not reset PRAM: ${errorMessage(err)}`, "error", 12000);
      }
      store.requestRender();
      return true;
    }

    case "browse-startup-chimes":
      try {
        await openExternal("https://galaxy4productions.com/resources/?dir=audio/The%20Ultimate%20OS%20Sound%20Collection/Mac%20OS");
      } catch (err) {
        showToast(`Could not open the startup-sound archive: ${errorMessage(err)}`, "error", 7000);
      }
      return true;

    case "watch-startup-chime-history":
      try {
        await openExternal("https://www.youtube.com/watch?v=eMe9C4W8fVM");
      } catch (err) {
        showToast(`Could not open the startup-chime history: ${errorMessage(err)}`, "error", 7000);
      }
      return true;

    case "read-startup-chime-history":
      try {
        await openExternal("https://reekes.net/sosumi-story-mac-startup-sound/");
      } catch (err) {
        showToast(`Could not open the startup-chime story: ${errorMessage(err)}`, "error", 7000);
      }
      return true;

    case "use-default-startup-sound": {
      const vmId = id || store.selectedVmId;
      if (!vmId) return true;
      try {
        await invoke("use_default_startup_sound", { id: vmId });
        store.vms = await store.hooks.loadVms();
        showToast("Using the SheepStation startup chime", "success", 2500);
        store.requestRender();
      } catch (err) {
        showToast(`Could not restore the SheepStation chime: ${errorMessage(err)}`, "error", 7000);
      }
      return true;
    }

    case "choose-startup-sound": {
      const vmId = id || store.selectedVmId;
      if (!vmId) return true;
      const path = await pickFile("Choose a Startup Chime", [
        { name: "WAV or AIFF Audio", extensions: ["wav", "wave", "aif", "aiff", "aifc"] },
      ]);
      if (path) {
        try {
          await invoke("set_startup_sound", { id: vmId, path });
          store.vms = await store.hooks.loadVms();
          showToast("Startup chime copied into this Mac", "success", 3000);
          store.requestRender();
        } catch (err) {
          showToast(`Could not set startup chime: ${errorMessage(err)}`, "error", 7000);
        }
      }
      return true;
    }

    case "clear-startup-sound": {
      const vmId = id || store.selectedVmId;
      if (!vmId) return true;
      try {
        await invoke("set_startup_sound", { id: vmId, path: null });
        store.vms = await store.hooks.loadVms();
        showToast("Startup chime disabled for this Mac", "success", 2500);
        store.requestRender();
      } catch (err) {
        showToast(`Could not remove startup chime: ${errorMessage(err)}`, "error", 7000);
      }
      return true;
    }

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
        busy: () => store.storageBusy,
      })) {
        try {
          await withStorageBusy(
            id,
            revert ? "Reverting this Mac's disk" : "Deleting the snapshot",
            () => invoke(revert ? "revert_newclassic_snapshot" : "delete_newclassic_snapshot", { id }),
          );
          store.vms = await store.hooks.loadVms();
          await store.refreshVmPolicies(id, false);
          await emit("vm-updated", { id });
          showToast(revert ? "Reverted to before the last New Classic session." : "Snapshot deleted.", "success", 6000);
        } catch (err) {
          showToast(`${revert ? "Revert" : "Delete"} failed: ${errorMessage(err)}`, "error", 12000);
        }
        store.requestRender();
      }
      return true;
    }

    case "switch-section":
      captureDebugEnvVars();
      store.settingsSection = target.dataset.section || "general";
      if (store.settingsSection === "storage" && store.selectedVmId) {
        await refreshVmBackups(store.selectedVmId);
      }
      store.requestRender();
      return true;

    case "pick-setting-rom": {
      const path = await pickFile("Select ROM File", [{ name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] }]);
      if (path && store.selectedVmId) {
        try {
          const vm = store.vms.find((entry) => entry.id === store.selectedVmId);
          if (vm?.machine_target === "newworld") {
            await invoke("set_newworld_rom_override", { id: store.selectedVmId, path });
          } else {
            await invoke("update_vm_setting", { id: store.selectedVmId, key: "rom", value: path });
          }
          store.vms = await store.hooks.loadVms();
          await loadVmPrefs(store.selectedVmId);
          await store.refreshVmPolicies(store.selectedVmId, false);
          await emit("vm-updated", { id: store.selectedVmId });
          store.requestRender();
        } catch (err) {
          showToast(`Could not use that ROM: ${errorMessage(err)}`, "error", 10000);
        }
      }
      return true;
    }

    case "clear-setting-rom-override": {
      if (!store.selectedVmId) return true;
      try {
        await invoke("set_newworld_rom_override", { id: store.selectedVmId, path: null });
        store.vms = await store.hooks.loadVms();
        await loadVmPrefs(store.selectedVmId);
        await store.refreshVmPolicies(store.selectedVmId, false);
        await emit("vm-updated", { id: store.selectedVmId });
        store.requestRender();
      } catch (err) {
        showToast(`Could not use the boot media's ROM: ${errorMessage(err)}`, "error", 10000);
      }
      return true;
    }

    case "resize-disk": {
      const diskPath = target.dataset.disk;
      if (diskPath) {
        const currentGb = await invoke<number>("disk_size_gb", { path: diskPath })
          .then((gb) => Number(gb))
          .catch(() => null);
        const currently = currentGb === null
          ? "This disk"
          : `This disk is ${currentGb.toFixed(1)} GB. It`;
        const newSizeStr = await askText({
          id: "resize-disk-prompt",
          title: `Resize ${fileName(diskPath)}`,
          label: "New size in GB",
          confirmLabel: "Resize",
          initial: currentGb === null ? "" : String(Math.ceil(currentGb + 1)),
          inputAttrs: 'type="number" min="1" max="100" step="0.1"',
          opener: target,
          busy: () => store.storageBusy,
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
              await invoke("resize_disk", { id: store.selectedVmId, path: diskPath, sizeGb: newSizeGb });
              showToast(`Disk resized to ${newSizeGb} GB`, "success");
            } catch (err) {
              showToast(`Resize failed: ${errorMessage(err)}`, "error");
            }
          } else {
            showToast("Invalid size — enter a number between 0.1 and 100", "error");
          }
        }
      }
      return true;
    }

    case "remove-disk": {
      const index = parseInt(target.dataset.index || "0");
      if (store.selectedVmId && await askConfirm({
        id: "remove-disk-confirm",
        title: "Detach This Disk?",
        confirmLabel: "Detach",
        opener: target,
        busy: () => store.storageBusy,
        body: `
          <p>The disk image file stays where it is on your Mac and nothing inside it is
            deleted.</p>
          <p class="ss-text-muted">Mac OS will no longer see this disk the next time this Mac
            starts.</p>`,
      })) {
        try {
          await invoke("remove_vm_disk", { id: store.selectedVmId, index });
          await loadVmPrefs(store.selectedVmId);
          store.vms = await store.hooks.loadVms();
          await emit("vm-updated", { id: store.selectedVmId });
          showToast("Disk detached — the image file was kept", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not detach that disk: ${errorMessage(err)}. Shut down this Mac and try again.`, "error", 6000);
        }
      }
      return true;
    }

    case "pick-setting-disk": {
      const path = await pickFile("Select Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "img", "hfv", "image", "dmg"] },
      ]);
      if (path && store.selectedVmId) {
        try {
          await invoke("add_vm_disk", { id: store.selectedVmId, path, isCdrom: false });
          store.vms = await store.hooks.loadVms();
          await loadVmPrefs(store.selectedVmId);
          await emit("vm-updated", { id: store.selectedVmId });
          showToast("Disk added", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Failed to add disk: ${errorMessage(err)}`, "error");
        }
      }
      return true;
    }

    case "pick-newworld-media": {
      const path = await pickFile("Select New World Boot Media", [
        { name: "Classic Mac Media", extensions: ["dsk", "img", "hfv", "image", "dmg", "iso", "toast", "cdr"] },
      ]);
      if (path && store.selectedVmId) {
        const vmId = store.selectedVmId;
        store.settingsMediaCheck = {
          vmId,
          state: "checking",
          detail: "Checking media, assets, launch profile, and emulator…",
        };
        store.pendingFocusSelector = "#settings-media-status";
        store.requestRender();
        try {
          await invoke("set_newworld_media", { id: vmId, path });
          store.vms = await store.hooks.loadVms();
          await store.refreshVmPolicies(vmId, false);
          await emit("vm-updated", { id: vmId });
          store.settingsMediaCheck = {
            vmId,
            state: "valid",
            detail: "Boot media, profile, assets, and emulator are ready.",
          };
          store.pendingFocusSelector = '[data-action="pick-newworld-media"]';
          showToast("New World boot media validated and updated", "success");
          store.requestRender();
        } catch (err) {
          store.settingsMediaCheck = {
            vmId,
            state: "error",
            detail: errorMessage(err),
          };
          store.pendingFocusSelector = "#settings-media-status";
          showToast(explainedErrorText("Media rejected.", explainMediaError(err)), "error", 10000);
          store.requestRender();
        }
      }
      return true;
    }

    case "view-logs":
      if (store.selectedVmId) {
        try {
          await invoke("open_vm_logs_folder", { id: store.selectedVmId });
        } catch (err) {
          showToast(`Failed to open logs folder: ${errorMessage(err)}`, "error");
        }
      }
      return true;

    case "guest-runtime-insert":
    case "guest-runtime-eject":
    case "guest-updates-download":
    case "guest-updates-cached":
    case "guest-updates-insert":
    case "guest-updates-eject":
    case "guest-depot-insert":
    case "guest-depot-eject": {
      if (store.selectedVmId && store.diskService?.ready) {
        const kind = action.startsWith("guest-runtime") ? "runtime" : action.startsWith("guest-updates") ? "updates" : "depot";
        const source = action === "guest-updates-download" ? "download" : action === "guest-updates-cached" ? "cached" : undefined;
        await changeSoftwareDisc(store.selectedVmId, kind, !action.endsWith("-eject"), store.diskService.token, undefined, source);
      }
      return true;
    }

    case "guest-disk-access":
    case "guest-disk-save": {
      const vmId = store.selectedVmId;
      const token = store.diskService?.token;
      if (!vmId || !token) return true;
      if (action === "guest-disk-save") {
        const folder = await openDialog({ title: "Save SheepDisk.txt in Folder", directory: true, multiple: false });
        if (typeof folder === "string") await refreshDiskService(vmId, "save", token, folder);
      } else {
        await refreshDiskService(vmId, target.dataset.mode, token);
      }
      return true;
    }

    case "pick-setting-extfs": {
      const folderResult = await openDialog({ title: "Select Shared Folder", directory: true, multiple: false });
      const folderPath = typeof folderResult === "string" ? folderResult : null;
      if (folderPath && store.selectedVmId) {
        try {
          await invoke("set_shared_folder", { id: store.selectedVmId, path: folderPath });
          await loadVmPrefs(store.selectedVmId);
          store.vms = await store.hooks.loadVms();
          await emit("vm-updated", { id: store.selectedVmId });
          showToast("Shared folder connected for the next start", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not connect shared folder: ${errorMessage(err)}`, "error", 10000);
        }
      }
      return true;
    }

    case "pick-setting-printer-dir": {
      const folderResult = await openDialog({ title: "Choose Prints Folder", directory: true, multiple: false });
      const folderPath = typeof folderResult === "string" ? folderResult : null;
      if (folderPath && store.selectedVmId) {
        store.pendingConfigurationSaveCount += 1;
        try {
          await invoke("update_vm_setting", { id: store.selectedVmId, key: "printer_dir", value: folderPath });
          await loadVmPrefs(store.selectedVmId);
          await emit("vm-updated", { id: store.selectedVmId });
          showToast("Prints folder updated for the next start", "success");
          store.requestRender();
        } catch (err) {
          showToast(`Could not update prints folder: ${errorMessage(err)}`, "error", 8000);
        } finally {
          finishConfigurationSave();
        }
      }
      return true;
    }

    case "reset-setting-printer-dir": {
      if (!store.selectedVmId) return true;
      store.pendingConfigurationSaveCount += 1;
      try {
        await invoke("update_vm_setting", { id: store.selectedVmId, key: "printer_dir", value: "" });
        await loadVmPrefs(store.selectedVmId);
        await emit("vm-updated", { id: store.selectedVmId });
        showToast("Prints folder reset to default", "success");
        store.requestRender();
      } catch (err) {
        showToast(`Could not reset prints folder: ${errorMessage(err)}`, "error", 8000);
      } finally {
        finishConfigurationSave();
      }
      return true;
    }

    case "install-pdf-converter":
      await runInstallPdfConverter();
      return true;

    case "remove-pdf-converter": {
      if (store.pdfConverterBusy) return true;
      store.pdfConverterBusy = "remove";
      store.requestRender();
      try {
        store.engineStatus = await invoke<EmulatorStatus>("remove_pdf_converter");
        showToast("Removed SheepStation PDF converter", "success");
      } catch (err) {
        showToast(`Could not remove PDF converter: ${errorMessage(err)}`, "error", 8000);
      } finally {
        store.pdfConverterBusy = null;
        store.requestRender();
      }
      return true;
    }

    case "disconnect-setting-extfs": {
      if (!store.selectedVmId) return true;
      try {
        await invoke("set_shared_folder", { id: store.selectedVmId, path: null });
        await loadVmPrefs(store.selectedVmId);
        store.vms = await store.hooks.loadVms();
        await emit("vm-updated", { id: store.selectedVmId });
        showToast("Shared folder disconnected for the next start", "success");
        store.requestRender();
      } catch (err) {
        showToast(`Could not disconnect shared folder: ${errorMessage(err)}`, "error", 10000);
      }
      return true;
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
      if (folderPath && store.selectedVmId) {
        try {
          const added = await invoke<{ liveMounted: boolean }>("add_shared_folder_root", {
            id: store.selectedVmId,
            path: folderPath,
            label: null,
            readOnly,
          });
          await loadVmPrefs(store.selectedVmId);
          store.vms = await store.hooks.loadVms();
          await emit("vm-updated", { id: store.selectedVmId });
          showToast(
            added.liveMounted
              ? "Shared folder mounted inside Unix"
              : "Shared folder added for the next start",
            "success",
          );
          store.requestRender();
        } catch (err) {
          showToast(`Could not add shared folder: ${errorMessage(err)}`, "error", 10000);
        }
      }
      return true;
    }

    case "remove-extfs-root": {
      const targetPath = target.dataset.path;
      if (!targetPath || !store.selectedVmId) return true;
      try {
        await invoke("remove_shared_folder_root", { id: store.selectedVmId, path: targetPath });
        await loadVmPrefs(store.selectedVmId);
        store.vms = await store.hooks.loadVms();
        await emit("vm-updated", { id: store.selectedVmId });
        showToast("Shared folder removed", "success");
        store.requestRender();
      } catch (err) {
        showToast(`Could not remove shared folder: ${errorMessage(err)}`, "error", 10000);
      }
      return true;
    }

    case "pick-setting-cd": {
      const path = await pickFile("Select CD Image", [
        { name: "CD Images", extensions: ["iso", "toast", "cdr", "dmg"] },
      ]);
      if (path && store.selectedVmId) {
        try {
          await invoke("update_vm_setting", { id: store.selectedVmId, key: "cdrom", value: path });
          store.vms = await store.hooks.loadVms();
          await loadVmPrefs(store.selectedVmId);
          await emit("vm-updated", { id: store.selectedVmId });
          store.requestRender();
        } catch (err) {
          showToast(`Failed to set CD image: ${errorMessage(err)}`, "error", 6000);
        }
      }
      return true;
    }

    default:
      return false;
    }
  } finally {
    if (tracksSave) finishConfigurationSave();
  }
}

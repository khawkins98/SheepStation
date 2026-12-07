import type { GuestVmRuntimeStatus, VmProfile } from "./ipc-types.ts";
import type { GuestVmChoice } from "../settings/guest-vm-choice.ts";
import { escapeAttr } from "./escape.ts";
import { fileName } from "./format.ts";

export function systemDiskPath(vm: VmProfile): string | undefined {
  return vm.system_disk || vm.disk_paths[0];
}

/**
 * The Console's System Disk slot label ("Ken's Test Mac 9.dsk · Idle"). Always the file named by
 * the Mac's metadata: a Fresh Install made since #2653 is named after the Mac, older Macs keep
 * `system.dsk`, and a restored disk lives at `disks/restored-….dsk`, so no name is assumed.
 */
export function systemDiskLabel(vm: VmProfile): string {
  return fileName(systemDiskPath(vm) || "System disk");
}

/**
 * What the footer says about Virtual Memory.
 *
 * Two different things are reported, and the copy keeps them apart:
 * - Stopped: the Mac's own setting for its next start (`configured`, the three-way reading of
 *   the manifest's `guest_virtual_memory`, #3451; null when SheepStation does not manage Virtual Memory for this Mac,
 *   i.e. Old World). It is a setting, not a runtime state, and a stale receipt from a previous
 *   run is deliberately ignored. #2531: "Not running" read as "Virtual Memory is not running"
 *   rather than "this Mac is off", so the stopped label now names the setting instead.
 * - Running: only the emulator's receipt. Policy and publication are separate receipts; neither
 *   proves completed VM activation, and launch flags are never read as "on" or "off".
 *
 * The labels are plain words for a newcomer. The receipt names (`forced-zero`, `hybrid`, the
 * shadow-publication boundary, #1897) stay in Mac Settings → Diagnostics, where they are evidence.
 */
export function virtualMemorySummary(
  running: boolean,
  status?: GuestVmRuntimeStatus | null,
  configured: GuestVmChoice | null = null,
): { label: string; detail: string } {
  if (!running) {
    if (configured === null) return { label: "Not set here", detail: "SheepStation does not manage Virtual Memory for this Mac. Its status appears after this Mac starts." };
    if (configured === "on") return { label: "On", detail: "This Mac's setting for its next start: Mac OS uses Virtual Memory when its Memory control panel asks for it. Change it in Settings → Mac Memory." };
    if (configured === "off") return { label: "Off", detail: "This Mac's setting for its next start: Mac OS starts without Virtual Memory even if its Memory control panel asks for it. Change it in Settings → Mac Memory." };
    return { label: "Follow Mac OS", detail: "This Mac's setting for its next start (the default): Mac OS uses the Virtual Memory setting in its own Memory control panel. Change it in Settings → Mac Memory." };
  }
  if (!status) return { label: "Unknown", detail: "SheepStation has not yet heard from this Mac about Virtual Memory for this run." };
  if (status.vmState === "forced-zero") return { label: "Forced off", detail: "Mac OS sees Virtual Memory as having failed to start, so it may show memory alerts and turn extensions off." };
  if (status.vmState === "switched-off") return { label: "Off", detail: "Virtual Memory is switched off for this run, as the Memory control panel would." };
  if (status.vmState === "hybrid") return { label: "Kept off", detail: "Mac OS runs without Virtual Memory. If its Memory control panel asks for it, SheepStation declines and Mac OS starts as if it were switched off." };
  if (status.observed) return { label: "Starting", detail: "Mac OS has begun starting its Virtual Memory for this run. SheepStation sees the start, not when it finishes." };
  if (status.vmState === "guest-controlled") return { label: "Mac OS decides", detail: "Mac OS uses its own Memory control panel setting. SheepStation has not seen Virtual Memory start." };
  // Before StartVM emits `[VM-STATE] state=`, use the startup `[VM-STATE] policy=` receipt
  // published before instruction 0 so Follow Mac OS and Off do not show "Unknown".
  if (!status.vmState) {
    if (status.vmPolicy === "guest-controlled") return { label: "Mac OS decides", detail: "Mac OS uses its own Memory control panel setting. SheepStation has not seen Virtual Memory start." };
    if (status.vmPolicy === "hybrid") return { label: "Kept off", detail: "Mac OS runs without Virtual Memory. If its Memory control panel asks for it, SheepStation declines and Mac OS starts as if it were switched off." };
    if (status.requested) return { label: "Requested", detail: "Virtual Memory was requested at startup. SheepStation has not seen it start." };
  }
  return { label: "Unknown", detail: "SheepStation has not received a Virtual Memory status it recognises. Startup settings alone do not show whether Virtual Memory is on or off." };
}

export function renderConsoleResources(
  vm: VmProfile,
  running: boolean,
  status: GuestVmRuntimeStatus | null | undefined,
  diskGiB: number | null | undefined,
  configuredVm: GuestVmChoice | null = null,
): string {
  // "Memory" and "MB", the words Settings → Mac Memory's Memory menu and the Library use for the
  // same number. The footer alone said "RAM … MiB", so one setting had two names on screen.
  const memory = Number.isFinite(vm.ram_mb) && vm.ram_mb > 0 ? `${vm.ram_mb.toLocaleString("en-US")} MB` : "Unknown";
  // "None" only when the Mac has no system disk at all; a disk whose size could not be read stays
  // "Unknown", never zero (#2531: a Mac with no disk yet used to read "Unknown").
  // The image itself is the source of truth; the recorded creation size (#2646) only fills in
  // while the image has not been read yet, so a resized or replaced disk still shows its own size.
  const recorded = typeof vm.system_disk_bytes === "number" && vm.system_disk_bytes > 0 ? vm.system_disk_bytes / 1024 ** 3 : null;
  const shownGiB = typeof diskGiB === "number" && Number.isFinite(diskGiB) && diskGiB > 0 ? diskGiB : diskGiB === undefined ? recorded : null;
  const capacity = !systemDiskPath(vm)
    ? "None"
    : shownGiB !== null ? `${shownGiB.toLocaleString("en-US", { maximumFractionDigits: 2 })} GiB` : "Unknown";
  const virtualMemory = virtualMemorySummary(running, status, configuredVm);
  return `<dl class="console-resources" aria-label="Mac resources">
    <div title="Memory allocated to this Mac; not current memory usage"><dt>Memory</dt><dd>${escapeAttr(memory)}</dd></div>
    <div title="Logical system disk image capacity; not free space or host storage used"><dt>System disk</dt><dd>${escapeAttr(capacity)}</dd></div>
    <div title="${escapeAttr(virtualMemory.detail)}"><dt>Virtual Memory</dt><dd>${escapeAttr(virtualMemory.label)}<span class="ss-sr-only">. ${escapeAttr(virtualMemory.detail)}</span></dd></div>
  </dl>`;
}

export interface SamePidRestartActions {
  refreshLaunchTimes: () => Promise<void>;
  refreshGuestVmRuntimeStatus: (vmId: string) => Promise<unknown>;
  refreshShutdownWatch: (vmId: string) => Promise<boolean>;
  render: () => void;
}

/**
 * Handle same-PID restart in the Library / main window.
 *
 * Awaits launch times and guest VM runtime status for the selected VM (#3360).
 * Gates full DOM re-renders on shutdown stall state changes to prevent unnecessary render churn.
 */
export async function handleLibrarySamePidRestart(
  payload: { id?: string; runId?: number } | undefined,
  selectedVmId: string | null | undefined,
  actions: SamePidRestartActions,
): Promise<void> {
  await actions.refreshLaunchTimes();
  if (selectedVmId && (!payload?.id || payload.id === selectedVmId)) {
    await actions.refreshGuestVmRuntimeStatus(selectedVmId);
    const stallChanged = await actions.refreshShutdownWatch(selectedVmId);
    if (stallChanged) actions.render();
  }
}

/**
 * Handle same-PID restart in the standalone Settings window.
 *
 * Awaits launch times and guest VM runtime status for the Settings window's Mac (#3514),
 * re-rendering whenever the Virtual Memory receipt or shutdown-watch state changed.
 */
export async function handleSettingsSamePidRestart(
  payload: { id?: string; runId?: number } | undefined,
  settingsVmId: string,
  actions: SamePidRestartActions,
): Promise<void> {
  if (payload?.id && payload.id !== settingsVmId) return;
  await actions.refreshLaunchTimes();
  const statusChanged = Boolean(await actions.refreshGuestVmRuntimeStatus(settingsVmId));
  const stallChanged = await actions.refreshShutdownWatch(settingsVmId);
  if (statusChanged || stallChanged) actions.render();
}

import { OS93_DISC_GUIDANCE, usesOs93SetupCd } from "../shared/os93-setup.ts";
import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { openDialog } from "../native-dialog.ts";
import { RUNTIME_STEPS, UPDATE_STEPS, type DiskService } from "../settings/guest-services.ts";
import { errorCode, errorMessage } from "../shared/command-error.ts";
import { volumeNameFor } from "../shared/disc-titles.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { formatMb } from "../shared/format.ts";
import {
  guestToolsInsertedMessage,
  guestToolsReadiness,
  shouldPromptGuestTools,
  TRANSIENT_SHEEPSTATION_DISC_SENTINEL,
  type GuestToolsStatus,
} from "../shared/guest-tools.ts";
import {
  renameOfferLines,
  renameOfferPlan,
  renameOfferSummary,
  renameReport,
  stagedRenameReport,
  type NameChange,
} from "../shared/hfs-names.ts";
import type {
  HostMediaDevicesSnapshot,
  MachineCapabilityStatus,
  MachineTypeStatus,
  MediaCaptureStatus,
  VmProfile,
} from "../shared/ipc-types.ts";
import { openModal, wireModalChoice, type ModalShell } from "../shared/modal-shell.ts";
import { REFUSALS } from "../shared/refusals.ts";
import { askConfirm } from "../shared/ask.ts";
import { humanizeStageError } from "../shared/stage-error.ts";
import { showToast } from "../shared/toast.ts";
import {
  type ForgetVolumeChoice,
  type WritablePersistencePlan,
  writablePersistencePlan,
} from "../shared/volume-dialogs.ts";
import {
  needsWritablePersistencePrompt,
  strandedVolumeMessage,
  volumeActionToast,
  volumeIsStranded,
  volumeStateLabel,
  type VolumeActionResult,
  type WritableVolumesStatus,
} from "../shared/writable-volumes.ts";
import {
  WORK_DISK_NAME_MAX,
  validateWorkDiskForm,
  workDiskLimits,
  type WorkDiskLimits,
  type WorkDiskRequest,
} from "../shared/work-disk-form.ts";
import { store } from "../state/app-store.ts";
import {
  bringLibraryWindowToFront,
  closeSoftwareCancellation,
  saveDiscTitle,
  setStorageBusyLabel,
  suspendStorageBusy,
  withSoftwareProgress,
  withStorageBusy,
} from "../state/ui-helpers.ts";

export async function recoverStrandedVolumes(id: string, status: WritableVolumesStatus): Promise<void> {
  const now = Date.now();
  const live = new Set(status.volumes.map((volume) => volume.path));
  for (const path of [...store.volumeUnmountedSince.keys()]) {
    if (!live.has(path)) store.volumeUnmountedSince.delete(path);
  }
  for (const volume of status.volumes) {
    const unmounted = status.measured && volume.present && volume.mountState === "not-mounted";
    if (!unmounted) {
      store.volumeUnmountedSince.delete(volume.path);
      continue;
    }
    const since = store.volumeUnmountedSince.get(volume.path) ?? now;
    store.volumeUnmountedSince.set(volume.path, since);
    if (!volumeIsStranded(volume, status, since, now)) continue;
    store.volumeUnmountedSince.delete(volume.path);
    let recovered = false;
    try {
      const result = await invoke<VolumeActionResult>("detach_writable_volume", {
        id,
        path: volume.path,
      });
      recovered = result.ok;
    } catch {
      recovered = false;
    }
    showToast(strandedVolumeMessage(volume.label, recovered), "error", 15000);
    await refreshWritableVolumes(id);
  }
}

export async function refreshWritableVolumes(id: string): Promise<WritableVolumesStatus | null> {
  try {
    const status = await invoke<WritableVolumesStatus>("get_writable_volumes", { id });
    store.writableVolumesByVm.set(id, status);
    return status;
  } catch {
    return store.writableVolumesByVm.get(id) ?? null;
  }
}

export async function refreshWritableVolumesAndRender(id: string): Promise<void> {
  const status = await refreshWritableVolumes(id);
  if (status) await recoverStrandedVolumes(id, status);
  store.requestRender();
}

export function writableVolumesFor(id: string | null): WritableVolumesStatus | null {
  return id ? store.writableVolumesByVm.get(id) ?? null : null;
}

export function workDiskVolume(id: string | null) {
  return writableVolumesFor(id)?.volumes.find((volume) => volume.kind === "work-disk") ?? null;
}

export function workDiskStatusText(vm: VmProfile, isRunning: boolean): string {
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

export function volumeLabelFor(id: string, path: string): string {
  return writableVolumesFor(id)?.volumes.find((volume) => volume.path === path)?.label ?? "this disk";
}

export function showWorkDiskModal(vmId: string, opener: HTMLElement | null): Promise<WorkDiskRequest | null> {
  const limits = workDiskLimits(writableVolumesFor(vmId));
  return openModal<WorkDiskRequest | null>({
    id: "work-disk-modal",
    title: "Create a Work Disk",
    cancelValue: null,
    opener,
    busy: () => store.storageBusy,
    body: `
      <p class="ss-text-muted">A Work Disk is a second hard drive for this Mac. It keeps what you
        put on it, and it works at the same time as an inserted disc. If the Mac is
        running and cannot use the disk yet, you will be told to shut it down and start it again.</p>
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
      shell.query<HTMLElement>('[data-modal="create"]')!.addEventListener("click", () => {
        if (shell.isBlocked()) return;
        submitWorkDiskForm(shell, limits);
      });
      for (const field of ["#work-disk-name", "#work-disk-size"]) {
        shell.query<HTMLInputElement>(field)?.addEventListener("input", () => {
          const error = shell.query<HTMLElement>(".modal-panel__error");
          if (error) error.hidden = true;
        });
      }
      return shell.query<HTMLInputElement>("#work-disk-name");
    },
  });
}

function submitWorkDiskForm(shell: ModalShell<WorkDiskRequest | null>, limits: WorkDiskLimits): void {
  const nameField = shell.query<HTMLInputElement>("#work-disk-name")!;
  const sizeField = shell.query<HTMLInputElement>("#work-disk-size")!;
  const errorEl = shell.query<HTMLElement>(".modal-panel__error")!;
  const result = validateWorkDiskForm(nameField.value, sizeField.value, limits);
  if (!result.ok) {
    errorEl.textContent = result.message;
    errorEl.hidden = false;
    shell.focus(result.field === "name" ? nameField : sizeField);
    return;
  }
  errorEl.hidden = true;
  shell.resolveWith(result.request);
}

export function showRenameModal(vm: VmProfile, opener: HTMLElement | null): Promise<string | null> {
  return openModal<string | null>({
    id: "rename-mac-modal",
    title: `Rename “${vm.name}”`,
    cancelValue: null,
    opener,
    busy: () => store.storageBusy,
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

function submitRename(shell: ModalShell<string | null>): void {
  if (shell.isBlocked()) return;
  const field = shell.query<HTMLInputElement>("#rename-mac-name");
  const name = (field?.value || "").trim();
  if (!name) {
    shell.focus(field);
    return;
  }
  shell.resolveWith(name);
}

export function showHandOverModal(volumeLabel: string, opener: HTMLElement | null): Promise<boolean> {
  return openModal<boolean>({
    id: "hand-over-modal",
    title: "Open on This Computer",
    cancelValue: false,
    opener,
    busy: () => store.storageBusy,
    body: `
      <p>This takes <strong>${escapeHtml(volumeLabel)}</strong> off the Mac and opens its contents
        in a folder on this computer.</p>
      <p>While it is here it is NOT on the Mac -- like carrying a disk between two machines.
        Choose “Put Back on the Mac” when you are done.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="hand-over">Open on This Computer</button>
      </div>`,
    onSubmit: (shell) => shell.resolveWith(true),
    wire: (shell) => wireModalChoice(shell, "hand-over", true),
  });
}

export function showForgetVolumeModal(volumeLabel: string, opener: HTMLElement | null): Promise<ForgetVolumeChoice> {
  return openModal<ForgetVolumeChoice>({
    id: "forget-volume-modal",
    title: "Remove This Disk",
    cancelValue: "cancel",
    opener,
    busy: () => store.storageBusy,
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

export function showWritablePersistenceModal(
  volumeLabel: string,
  opener: HTMLElement | null,
): Promise<WritablePersistencePlan["action"] extends never ? never : "cancel" | "session" | "remember"> {
  return openModal<"cancel" | "session" | "remember">({
    id: "writable-persistence-modal",
    title: "Keep This Disk After Shut Down?",
    cancelValue: "cancel",
    opener,
    busy: () => store.storageBusy,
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

export async function resolveWritablePersistenceForAttach(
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
  const choice = duringBusy
    ? await suspendStorageBusy(() =>
        showWritablePersistenceModal(volumeLabel, opener?.isConnected ? opener : null))
    : await showWritablePersistenceModal(volumeLabel, opener?.isConnected ? opener : null);
  return writablePersistencePlan(choice);
}

export function showShortenNamesModal(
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
    busy: () => store.storageBusy,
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

export function volumeRowUnderPointer(position: { x: number; y: number }): string | null {
  const ratio = window.devicePixelRatio || 1;
  const element = document.elementFromPoint(position.x / ratio, position.y / ratio);
  const row = element?.closest<HTMLElement>("[data-volume-row]");
  return row?.dataset.volumeRow || null;
}

export function highlightVolumeDropRow(path: string | null): void {
  document.querySelectorAll<HTMLElement>("[data-volume-row]").forEach((row) => {
    row.classList.toggle("writable-volume--drop", row.dataset.volumeRow === path);
  });
}

export function invalidateMachineTypeStatus(vmId: string): void {
  store.machineTypeStatusByVm.delete(vmId);
  if (store.currentView === "settings" && store.selectedVmId === vmId) {
    void refreshMachineTypeStatus(vmId);
  }
}

export async function refreshMachineTypeStatus(vmId: string, rerender = true): Promise<MachineTypeStatus | null> {
  const seq = (store.machineTypeStatusSeq.get(vmId) ?? 0) + 1;
  store.machineTypeStatusSeq.set(vmId, seq);
  try {
    const status = await invoke<MachineTypeStatus>("get_machine_type_status", { id: vmId });
    if (store.machineTypeStatusSeq.get(vmId) !== seq) return store.machineTypeStatusByVm.get(vmId) ?? null;
    const before = JSON.stringify(store.machineTypeStatusByVm.get(vmId) ?? null);
    store.machineTypeStatusByVm.set(vmId, status);
    const changed = before !== JSON.stringify(status);
    if (rerender && changed) store.requestRender();
    return status;
  } catch {
    return null;
  }
}

export function invalidateMachineCapabilityStatus(vmId: string): void {
  store.machineCapabilityStatusByVm.delete(vmId);
  if (store.currentView === "settings" && store.selectedVmId === vmId) {
    void refreshMachineCapabilityStatus(vmId);
  }
}

export async function refreshMachineCapabilityStatus(
  vmId: string,
  rerender = true,
): Promise<MachineCapabilityStatus | null> {
  const seq = (store.machineCapabilityStatusSeq.get(vmId) ?? 0) + 1;
  store.machineCapabilityStatusSeq.set(vmId, seq);
  try {
    const status = await invoke<MachineCapabilityStatus>("get_machine_capability_status", { id: vmId });
    if (store.machineCapabilityStatusSeq.get(vmId) !== seq) {
      return store.machineCapabilityStatusByVm.get(vmId) ?? null;
    }
    const before = JSON.stringify(store.machineCapabilityStatusByVm.get(vmId) ?? null);
    store.machineCapabilityStatusByVm.set(vmId, status);
    const changed = before !== JSON.stringify(status);
    if (rerender && changed) store.requestRender();
    return status;
  } catch {
    return null;
  }
}

export async function refreshHostMediaDevices(rerender = true): Promise<HostMediaDevicesSnapshot | null> {
  if (store.hostMediaDevicesLoading) return store.hostMediaDevicesSnapshot;
  store.hostMediaDevicesLoading = true;
  store.hostMediaDevicesLastFetchedAt = Date.now();
  try {
    const next = await invoke<HostMediaDevicesSnapshot>("list_host_media_devices");
    const changed = JSON.stringify(store.hostMediaDevicesSnapshot) !== JSON.stringify(next);
    store.hostMediaDevicesSnapshot = next;
    if (rerender && changed) store.requestRender();
    return next;
  } catch {
    return null;
  } finally {
    store.hostMediaDevicesLoading = false;
  }
}

export async function refreshMediaCaptureStatus(vmId: string): Promise<void> {
  if (!store.runningVmIds.has(vmId)) return;
  try {
    const status = await invoke<MediaCaptureStatus>("get_vm_media_capture", { id: vmId });
    const prev = store.mediaCaptureByVm.get(vmId);
    store.mediaCaptureByVm.set(vmId, status);
    if (JSON.stringify(prev) !== JSON.stringify(status) && store.currentView === "library" && store.selectedVmId === vmId) {
      store.requestRender();
    }
  } catch {
    // RPC may still be coming up.
  }
}

export async function refreshGuestToolsStatus(vmId: string, rerender = true): Promise<GuestToolsStatus | null> {
  const seq = (store.guestToolsStatusSeq.get(vmId) ?? 0) + 1;
  store.guestToolsStatusSeq.set(vmId, seq);
  try {
    const status = await invoke<GuestToolsStatus>("guest_tools_status", { id: vmId });
    if (store.guestToolsStatusSeq.get(vmId) !== seq) return store.guestToolsStatusByVm.get(vmId) ?? null;
    const before = JSON.stringify(store.guestToolsStatusByVm.get(vmId) ?? null);
    store.guestToolsStatusByVm.set(vmId, status);
    const changed = before !== JSON.stringify(status);
    if (rerender && changed) store.requestRender();
    if (changed && store.runningVmIds.has(vmId)) void store.hooks.syncSdl3ChromeForVm(vmId);
    maybePromptGuestTools(vmId);
    return status;
  } catch {
    return null;
  }
}

export function maybePromptGuestTools(vmId: string): void {
  if (store.toolsAfterInstall.pending(vmId)) return;
  if (import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1") return;
  if (store.isSettingsWindow || store.isAssistantWindow || store.currentView !== "library") return;
  if (store.guestToolsPromptOpen || store.storageBusy || document.querySelector(".modal-overlay")) return;
  const vm = store.vms.find((candidate) => candidate.id === vmId);
  if (!vm) return;
  const status = store.guestToolsStatusByVm.get(vmId);
  if (!shouldPromptGuestTools(vm, store.runningVmIds.has(vmId), status, store.guestToolsPromptedThisSession.has(vmId))) {
    return;
  }
  void showGuestToolsPrompt(vm);
}

export async function showGuestToolsPrompt(vm: VmProfile): Promise<void> {
  if (vm.os93_setup) return;
  store.guestToolsPromptOpen = true;
  const promptState: { checkbox: HTMLInputElement | null } = { checkbox: null };
  try {
    await bringLibraryWindowToFront();
    if (
      store.currentView !== "library"
      || !store.runningVmIds.has(vm.id)
      || store.storageBusy
      || document.querySelector(".modal-overlay")
    ) {
      return;
    }
    const currentVm = store.vms.find((v) => v.id === vm.id);
    const currentStatus = store.guestToolsStatusByVm.get(vm.id);
    if (!currentVm || !shouldPromptGuestTools(currentVm, true, currentStatus, false)) return;
    store.guestToolsPromptedThisSession.add(currentVm.id);
    const choice = await openModal<"insert" | "not-now">({
      id: "guest-tools-prompt-modal",
      title: `Set Up SheepStation Disc for ${currentVm.name}?`,
      describedBy: "guest-tools-prompt-desc",
      cancelValue: "not-now",
      busy: () => store.storageBusy,
      body: `
        <div id="guest-tools-prompt-desc">
          <p>The SheepStation Disc installs the SheepStation certificate for <code>https://</code> browsing, syncs this Mac's time zone, and includes Mac OS apps and setup tools.</p>
          <p>It includes Desktop Setup, System Preset, OS Upgrades, SheepBatchImage, and Get Classic Software on one disc you can run inside Mac OS.</p>
        </div>
        <label class="guest-tools-prompt-remember"><input type="checkbox" id="guest-tools-dont-ask"> Don't ask again for this Mac</label>
        <div class="modal-panel__actions">
          <button class="btn btn-secondary" data-modal="cancel">Not Now</button>
          <button class="btn btn-primary" data-modal="insert">Insert SheepStation Disc</button>
        </div>`,
      wire: (shell) => {
        promptState.checkbox = shell.query<HTMLInputElement>("#guest-tools-dont-ask");
        return wireModalChoice(shell, "insert", "insert");
      },
    });
    if (promptState.checkbox?.checked) {
      try {
        await invoke("set_guest_tools_prompt_dismissed", { id: vm.id, dismissed: true });
        store.vms = await store.hooks.loadVms();
        await emit("vm-updated", { id: vm.id });
      } catch (err) {
        showToast(`Could not save your SheepStation Disc preference. ${errorMessage(err)}`, "error", 8000);
      }
    }
    if (choice === "insert") {
      await insertGuestTools(vm.id);
    }
  } finally {
    store.guestToolsPromptOpen = false;
  }
}

export function reloadGuestToolsStatus(vmId: string, rerender = true): Promise<GuestToolsStatus | null> {
  store.guestToolsStatusByVm.delete(vmId);
  return refreshGuestToolsStatus(vmId, rerender);
}

export function guestToolsReadinessFor(vm: VmProfile) {
  const status = store.guestToolsStatusByVm.get(vm.id);
  const running = store.runningVmIds.has(vm.id);
  const readiness = guestToolsReadiness(
    vm,
    running,
    status,
    running && store.transientDiscAttachedVmIds.has(vm.id),
    running && store.unclassicDiskAttachedVmIds.has(vm.id),
  );
  return {
    ...readiness,
    ...(status?.available && status.updateAvailable ? { updateAvailable: true } : {}),
  };
}

export function notifyIfUnclassicOpticalBlocked(id: string): boolean {
  if (!store.runningVmIds.has(id) || !store.unclassicDiskAttachedVmIds.has(id)) return false;
  showToast(REFUSALS.opticalUnclassicDiskHolds.consequence, "info", 8000);
  return true;
}

export async function insertGuestTools(id: string, expectedRunId?: number): Promise<void> {
  store.toolsAfterInstall.clear(id);
  await withStorageBusy(id, "Inserting SheepStation Disc…", async () => {
    try {
      const updated = await invoke<VmProfile>("insert_guest_tools", { id, expectedRunId });
      const status = await reloadGuestToolsStatus(id, false) ?? store.guestToolsStatusByVm.get(id);
      if (updated.runtime_optical_media) {
        saveDiscTitle(updated.runtime_optical_media, status?.volumeName || "SheepStation");
      }
      store.vms = await store.hooks.loadVms();
      await emit("vm-updated", { id });
      showToast(expectedRunId && (status?.discVersion ?? 0) >= 9
        ? "SheepStation Disc inserted. If the wizard doesn’t open, double-click SheepStation Setup on the disc."
        : guestToolsInsertedMessage(status), "success", 10000);
    } catch (err) {
      showToast(`Could not insert SheepStation Disc. ${errorMessage(err)}`, "error", 10000);
    }
  }, "Preparing the SheepStation Disc for this Mac.");
}

export async function detachTransientSheepstationDisc(id: string): Promise<void> {
  await withStorageBusy(id, "Detaching SheepStation Disc…", async () => {
    try {
      const live = store.runningVmIds.has(id);
      const run = live
        ? (await invoke<Record<string, { runId: number }>>("get_vm_launch_times"))[id]
        : undefined;
      await invoke("eject_runtime_optical", {
        id,
        expectedPath: TRANSIENT_SHEEPSTATION_DISC_SENTINEL,
        expectedRunId: run?.runId,
      });
      store.transientDiscAttachedVmIds.delete(id);
      store.vms = await store.hooks.loadVms();
      await emit("vm-updated", { id });
      showToast("SheepStation Disc detached.", "success");
      store.requestRender();
    } catch (err) {
      showToast(`Could not detach SheepStation Disc: ${errorMessage(err)}`, "error", 10000);
    }
  }, "Unmounting the SheepStation Disc from this Mac.");
}

export function confirmForceEject(opener?: HTMLElement): Promise<boolean> {
  return askConfirm({
    id: "force-eject-confirm",
    title: "Force the Disc Out?",
    confirmLabel: "Force Eject",
    cancelLabel: "Keep Disc",
    destructive: true,
    opener,
    busy: () => store.storageBusy,
    body: `
      <p>Quit any app running from the CD. Select the CD in Finder and press
      <strong>Command-Y</strong> (Put Away). Wait for its icon to disappear
      before inserting another disc.</p>
      <p class="ss-text-muted">Use Force Eject only for a stuck disc.
      Mac OS may still show the old CD or report a read error.</p>`,
  });
}

export async function changeSoftwareDisc(
  id: string,
  kind: "runtime" | "updates" | "depot",
  insert: boolean,
  token?: string,
  expectedRunId?: number,
  updateSource?: "download" | "cached",
): Promise<void> {
  const name = { updates: "Sheep Updates", depot: "Sheep Depot", runtime: "runtime installer" }[kind];
  try {
    if (!token) {
      const session = await invoke<DiskService | null>("guest_services_status", { id });
      if (!session?.ready) throw new Error("Check Guest Services in Mac Settings. Shared Folders must be disconnected.");
      token = session.token;
      if (insert && kind === "updates" && expectedRunId !== undefined && session.private_updates) {
        updateSource = "download";
      }
    }
    const mac = store.vms.find((vm) => vm.id === id);
    if (!mac) return;
    if (insert && kind === "runtime" && !await askConfirm({
      id: "runtime-media-confirm",
      title: `Is “${mac.name}” running English Mac OS 9.2.2?`,
      body: `<p>Choose your private <strong>System Profile</strong> or <strong>Sheep Workshop</strong> disc. Every application in this Mac can read it.</p>
        <p>Keep a backup made while the Mac was shut down. If you need one, cancel and use Guest Services later.</p>
        <p>Inserting the disc starts no installation. You decide whether to update CarbonLib or run Apple’s AppleScript installer, review its license and restart.</p>`,
      confirmLabel: "Yes, Choose Disc…",
      busy: () => store.storageBusy,
    })) return;
    const source = insert && !updateSource ? await openDialog({
      title: `Choose a trusted ${name} disc for ${mac.name}`,
      multiple: false,
      filters: [{ name, extensions: ["dsk"] }],
    }) : null;
    if (insert && !updateSource && typeof source !== "string") return;
    if (!insert && !await confirmForceEject()) return;
    const changeDisc = () => invoke<void>("guest_depot", { id, kind, token, source, expectedRunId, updateSource });
    if (updateSource) {
      if (store.storageBusy) {
        if (expectedRunId === undefined) return;
        throw new Error("Wait for the current storage operation to finish.");
      }
      await withStorageBusy(
        id,
        updateSource === "download" ? "Downloading and verifying Sheep Updates…" : "Verifying cached Sheep Updates…",
        changeDisc,
        "The disc will be inserted after verification. Installation starts only when you choose it in Mac OS.",
      );
    } else {
      await changeDisc();
    }
    await emit("vm-updated", { id });
    if (store.selectedVmId === id) await store.hooks.refreshDiskService(id);
    if (insert && kind === "runtime") showToast(RUNTIME_STEPS, "success", 25000);
    else if (insert && kind === "updates") showToast(UPDATE_STEPS, "success", 25000);
    else showToast(`${name} ${insert ? "inserted" : "ejected"}`, "success");
  } catch (error) {
    const recovery = updateSource === "download"
      ? " In Mac Settings → Guest Services, retry the download, insert a verified cached copy, or choose a local disc."
      : "";
    showToast(`Could not ${insert ? "insert" : "eject"} ${name}. ${errorMessage(error)}${recovery}`, "error", 12000);
  }
}

export function reportStagedRenames(changes: NameChange[] | undefined): void {
  const report = stagedRenameReport(changes ?? []);
  if (report) showToast(report, "info", 15000);
}

export async function stageAndInsert(
  id: string,
  sourcePath: string,
  opts?: {
    title?: string;
    sourceCached?: boolean;
    skipBusy?: boolean;
    writable?: boolean;
    operationId?: string;
    allowFile?: boolean;
    onFailure?: (headline: string, detail?: string) => void;
  },
): Promise<void> {
  if (usesOs93SetupCd(store.vms.find((vm) => vm.id === id))) {
    showToast(OS93_DISC_GUIDANCE, "info");
    return;
  }
  const run = async () => {
    try {
      const requestedVolumeName = opts?.title ? volumeNameFor(opts.title) : undefined;
      const staged = await invoke<{
        path: string; volume: string; cached: boolean; kind: string; renamed?: NameChange[];
      }>("stage_software", {
        path: sourcePath,
        volumeName: requestedVolumeName,
        operationId: opts?.operationId,
        allowFile: opts?.allowFile === true,
      });
      await closeSoftwareCancellation(opts?.operationId);
      const displayName = requestedVolumeName ?? staged.volume;
      saveDiscTitle(staged.path, displayName);
      if (opts?.writable) {
        const incomingPath = await invoke<string>("resolve_writable_volume_path", {
          id,
          sourcePath: staged.path,
          label: displayName,
        });
        const persistence = await resolveWritablePersistenceForAttach(
          id,
          incomingPath,
          displayName,
          null,
          true,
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
          id,
          sourcePath: staged.path,
          label: displayName,
          readOnly: false,
          sessionOnly: persistence.sessionOnly,
        });
        store.vms = await store.hooks.loadVms();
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
      store.vms = await store.hooks.loadVms();
      await emit("vm-updated", { id });
      const verb = opts?.sourceCached !== undefined
        ? (opts.sourceCached ? "Inserted" : "Downloaded and inserted")
        : "Inserted";
      showToast(`${verb} "${displayName}" -- look for it on the Mac's desktop.`, "success");
      reportStagedRenames(staged.renamed);
    } catch (err) {
      if (errorCode(err) === "cancelled" || errorMessage(err).includes("__SHEEP_CANCELLED__")) {
        showToast("Software preparation was cancelled. Incomplete work was removed.", "info");
        return;
      }
      const { headline, detail } = humanizeStageError(errorMessage(err));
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
    await withStorageBusy(
      id,
      label,
      () => withSoftwareProgress(operationId, run),
      "Unpacking and building a disc Mac OS can read.",
    );
  }
}

export function announceVolumeAction(result: VolumeActionResult, fallback = "Done."): void {
  const { message, tone, durationMs } = volumeActionToast({
    ...result,
    message: result.message || (result.ok ? fallback : ""),
  });
  showToast(message, tone, durationMs);
}

export async function copyFilesOntoVolume(
  id: string,
  path: string,
  files: string[],
  opener: HTMLElement | null = null,
): Promise<void> {
  let renamed: NameChange[] = [];
  try {
    renamed = await invoke<NameChange[]>("preview_drop_name_changes", { files });
  } catch (err) {
    showToast(`Could not check those filenames: ${errorMessage(err)}`, "error", 10000);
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
      if (renamed.length > 0) showToast(renameReport(renamed), "info", 10000);
      await refreshWritableVolumes(id);
    }, "Putting the disk away for a moment, writing, and giving it straight back.");
  } catch (err) {
    showToast(`Could not copy onto that disk: ${errorMessage(err)}`, "error", 10000);
  }
  store.requestRender();
}

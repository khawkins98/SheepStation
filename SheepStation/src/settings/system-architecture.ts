import { requiresQualifiedRamConfiguration } from "./ram-policy.ts";
/**
 * Settings → Advanced → System architecture (#2871, #2851).
 *
 * Owned by the Mac's manifest (`system_architecture` in the library's vms.json). Absent is
 * Coherent Memory, the default, so every existing Mac keeps running exactly as before. The
 * backend writes the emulator's `architecture` pref from it at launch (SheepStation/src-tauri/
 * src/system_architecture.rs), and the startup log's `[ARCHITECTURE]` line names what ran.
 *
 * New Classic availability is mirrored from the backend's newclassic_unavailable_reason(); the
 * backend re-checks at save and at launch, so this copy only decides what the UI offers.
 * Its words come from the handbook's "New Classic (experimental)" section (known gaps, #2851
 * PK-14); keep the two in step when New Classic gains a feature.
 *
 * Since 2026-11-07 (Ken, "middle path") New Classic writes the Mac's real disk, and the backend
 * takes an APFS snapshot of it before each New Classic session (src-tauri/src/
 * newclassic_snapshot.rs). This module also renders the snapshot's Revert and Delete controls.
 */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { formatLastBooted } from "../shared/format.ts";
import type { VmProfile } from "../shared/ipc-types.ts";

export type SystemArchitecture = "coherent" | "newclassic";

export interface SystemArchitectureChoice {
  value: SystemArchitecture;
  title: string;
  badge: string;
  /** The select's option text: short enough for the editor's control column. */
  option: string;
  description: string;
}

export const SYSTEM_ARCHITECTURE_CHOICES: readonly SystemArchitectureChoice[] = [
  {
    value: "coherent",
    title: "Coherent Memory",
    badge: "Default · recommended",
    option: "Coherent Memory (default)",
    description: "The real Mac OS kernel, with one consistent memory map that Mac OS and the emulator always agree on. The supported way to run Mac OS 9.2.2, including Virtual Memory (128, 256, 512 or 768 MB; and 64 or 1024 MB with Virtual Memory off).",
  },
  {
    value: "newclassic",
    title: "New Classic",
    badge: "Experimental",
    option: "New Classic (experimental)",
    description: "A lightweight kernel rebuilt by the host, in the spirit of Apple's Classic environment. It starts quickly, but much is missing or unverified: no ATI 3D acceleration, USB, CD drive or Mac OS virtual memory, and only the first partition of the system disk; shared folder and Internet (NAT) networking are experimental (VDE/AppleTalk and app-launched sessions are unverified); some apps still crash (including Photoshop 7.0.1); the clock can jitter; and it stops if Mac OS asks for something it does not provide yet. Changes you make while using it are kept on this Mac's disk. Before each New Classic session SheepStation takes an instant snapshot of the disk, so you can revert to how it was before the last New Classic session.",
  },
];

/** What Settings shows as selected. Legacy "routed" and unknown stored values migrate on read to the default, as at launch. */
export function currentSystemArchitecture(vm: Pick<VmProfile, "machine_target" | "system_architecture">): SystemArchitecture {
  if (vm.machine_target !== "newworld") return "coherent";
  return vm.system_architecture === "newclassic" ? "newclassic" : "coherent";
}

/** Why this Mac cannot use New Classic, or null when it can. Mirrors the backend. */
export function newClassicUnavailableReason(vm: VmProfile): string | null {
  if (vm.machine_target !== "newworld") return "New Classic runs Mac OS 9.2.2 only, on a New World Mac.";
  if (vm.storage_topology !== "native-separate-v1") {
    return "New Classic needs a Mac with its own Mac OS 9.2.2 system disk. Create one with Fresh Install or by importing a disk.";
  }
  if (vm.newworld_boot_role !== "installed") {
    return "Finish installing Mac OS 9.2.2 and start this Mac once first. New Classic has no CD drive, so it cannot run the installer.";
  }
  if (vm.guest_virtual_memory === true) return "Set Virtual Memory to Follow Mac OS or Off first. New Classic does not support Mac OS virtual memory.";
  return null;
}

export const NEW_CLASSIC_WARNING = {
  title: "Use New Classic for this Mac?",
  body: "New Classic is experimental. Several features are missing. It writes to this Mac's real disk, so your changes are kept. Before each New Classic session SheepStation takes an instant snapshot of the disk; Settings → Advanced can revert to it. The snapshot holds only the state before the LAST New Classic session. You can switch back to Coherent Memory at any time while the Mac is shut down.",
  confirmLabel: "Use New Classic",
  cancelLabel: "Keep Current",
} as const;

/**
 * Decide what to store when the user picks a value. Choosing New Classic asks once; anything but
 * an explicit yes keeps the current choice. Returns the value to save, or null for no change.
 */
export async function resolveSystemArchitectureChange(
  current: SystemArchitecture,
  requested: SystemArchitecture,
  confirmNewClassic: () => Promise<boolean>,
): Promise<SystemArchitecture | null> {
  if (requested === current) return null;
  if (requested === "newclassic" && !(await confirmNewClassic())) return null;
  return requested;
}

/**
 * One native select (the same control as every other Advanced choice) plus a list that explains
 * all three choices in plain words, so each explanation is readable before choosing. The select
 * is described by the list and, when New Classic is unavailable, by the reason. Locked while
 * running, because the emulator reads the choice at launch.
 *
 * The list sits outside the grid row so its long New Classic text wraps at the editor width.
 */
export function renderSystemArchitectureGroup(vm: VmProfile, isRunning: boolean): string {
  const current = currentSystemArchitecture(vm);
  const newClassicReason = newClassicUnavailableReason(vm);
  const newClassicLocked = newClassicReason !== null && current !== "newclassic";
  const options = SYSTEM_ARCHITECTURE_CHOICES.map((choice) => {
    const locked = (choice.value === "newclassic" && newClassicLocked) || (requiresQualifiedRamConfiguration(vm) && choice.value !== "coherent");
    return `<option value="${choice.value}" ${choice.value === current ? "selected" : ""} ${locked ? "disabled" : ""}>${escapeHtml(choice.option)}</option>`;
  }).join("");
  // Not `setting-*`: those ids name controls (the disclosure inventory counts them).
  const described = ["system-architecture-choices", ...(newClassicLocked ? ["system-architecture-newclassic-reason"] : [])].join(" ");
  return `
    <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""} data-id="${escapeAttr(vm.id)}">
      <div class="form-group">
        <label for="setting-system-architecture">Architecture</label>
        <select class="input" id="setting-system-architecture" aria-describedby="${described}" ${isRunning ? "disabled" : ""}>${options}</select>
      </div>
      <dl class="system-architecture-choices" id="system-architecture-choices">
        ${SYSTEM_ARCHITECTURE_CHOICES.map((choice) => `
        <dt>${escapeHtml(choice.title)} <span class="managed-badge">${escapeHtml(choice.badge)}</span></dt>
        <dd>${escapeHtml(choice.description)}</dd>`).join("")}
      </dl>
      ${newClassicLocked ? `<p class="ss-text-muted system-architecture-reason" id="system-architecture-newclassic-reason">New Classic is not available for this Mac: ${escapeHtml(newClassicReason)}</p>` : ""}
      <p class="ss-text-muted">Takes effect the next time this Mac starts. The startup log names the architecture that ran.</p>
      ${requiresQualifiedRamConfiguration(vm) ? '<p class="ss-text-muted">Choose 256 MB in Mac Memory before changing the architecture.</p>' : ""}
      ${renderNewClassicSnapshotControls(vm, isRunning)}
    </fieldset>`;
}

/** What the "before last New Classic session" snapshot controls show (#2871). */
export interface NewClassicSnapshotState {
  /** Render the controls at all: a snapshot exists, or New Classic is the current choice. */
  visible: boolean;
  canRevert: boolean;
  canDelete: boolean;
  summary: string;
}

/**
 * The backend records the snapshot in the manifest (`newclassic_snapshot`), so this reads it
 * without a filesystem call; the backend re-checks the file, the running state and the storage
 * lock on every action. A snapshot outlives a switch back to Coherent (those launches
 * leave it alone), so the controls stay visible while one exists.
 */
export function newClassicSnapshotState(
  vm: Pick<VmProfile, "machine_target" | "system_architecture" | "newclassic_snapshot">,
  isRunning: boolean,
): NewClassicSnapshotState {
  const snapshot = vm.machine_target === "newworld" ? vm.newclassic_snapshot ?? null : null;
  if (!snapshot) {
    return {
      visible: currentSystemArchitecture(vm) === "newclassic",
      canRevert: false,
      canDelete: false,
      summary: "No snapshot yet. SheepStation takes one automatically each time New Classic starts.",
    };
  }
  const when = formatLastBooted(snapshot.taken_at);
  return {
    visible: true,
    canRevert: !isRunning,
    canDelete: !isRunning,
    summary: `Snapshot taken ${when ? `on ${when}, ` : ""}just before the last New Classic session started. It holds only that one moment.`,
  };
}

export const NEW_CLASSIC_REVERT_CONFIRM = {
  title: "Revert to Before the Last New Classic Session?",
  body: "This Mac's disk goes back to exactly how it was just before the last New Classic session started. Everything changed since then is discarded, including anything done later in Coherent Memory. This cannot be undone. The snapshot is used up by the revert; the next New Classic start takes a new one.",
  confirmLabel: "Revert",
  cancelLabel: "Cancel",
} as const;

export const NEW_CLASSIC_DELETE_CONFIRM = {
  title: "Delete the New Classic Snapshot?",
  body: "This Mac's disk is not changed. You will no longer be able to revert to how the disk was before the last New Classic session. The next New Classic start takes a new snapshot.",
  confirmLabel: "Delete Snapshot",
  cancelLabel: "Keep Snapshot",
} as const;

export function renderNewClassicSnapshotControls(vm: VmProfile, isRunning: boolean): string {
  const state = newClassicSnapshotState(vm, isRunning);
  if (!state.visible) return "";
  const id = escapeAttr(vm.id);
  return `
      <div class="newclassic-snapshot" id="newclassic-snapshot">
        <p class="newclassic-snapshot__summary" id="newclassic-snapshot-summary">${escapeHtml(state.summary)}</p>
        <div class="newclassic-snapshot__actions">
          <button type="button" class="btn btn-secondary btn-sm" data-action="revert-newclassic-snapshot" data-id="${id}" aria-describedby="newclassic-snapshot-summary" ${state.canRevert ? "" : "disabled"}>Revert to before last New Classic session…</button>
          <button type="button" class="btn btn-quiet btn-sm" data-action="delete-newclassic-snapshot" data-id="${id}" aria-describedby="newclassic-snapshot-summary" ${state.canDelete ? "" : "disabled"}>Delete Snapshot…</button>
        </div>
      </div>`;
}

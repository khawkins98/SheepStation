import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { formatLastBooted } from "../shared/format.ts";
import type {
  NewClassicSnapshotDto,
  SystemArchitecturePolicyDto,
  VmProfile,
} from "../shared/ipc-types.ts";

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
 * One native select (the same control as every other Advanced choice) plus a list explaining
 * each choice. Availability and refusal reasons come from the Rust backend
 * (`system_architecture.rs` via `get_vm_policies` / `get_system_architecture_policy`).
 */
export function renderSystemArchitectureGroup(
  vm: VmProfile,
  isRunning: boolean,
  policy?: SystemArchitecturePolicyDto | null,
): string {
  const current = policy
    ? (policy.effective === "newclassic" ? "newclassic" : "coherent")
    : currentSystemArchitecture(vm);
  const newClassicReason = policy?.newclassicUnavailableReason ?? null;
  const newClassicLocked = newClassicReason !== null && current !== "newclassic";
  const requires256 = Boolean(policy?.requires256MbForChange);
  const options = policy && policy.choices.length > 0
    ? policy.choices
        .map(
          (choice) =>
            `<option value="${escapeAttr(choice.value)}" ${choice.value === current ? "selected" : ""} ${choice.available ? "" : "disabled"}>${escapeHtml(choice.optionLabel)}</option>`,
        )
        .join("")
    : SYSTEM_ARCHITECTURE_CHOICES.map((choice) => {
        const locked = choice.value === "newclassic" && current !== "newclassic";
        return `<option value="${choice.value}" ${choice.value === current ? "selected" : ""} ${locked ? "disabled" : ""}>${escapeHtml(choice.option)}</option>`;
      }).join("");
  const choicesForList = policy && policy.choices.length > 0
    ? policy.choices.map((c) => ({ title: c.title, badge: c.badge, description: c.description }))
    : SYSTEM_ARCHITECTURE_CHOICES;
  // Not `setting-*`: those ids name controls (the disclosure inventory counts them).
  const described = ["system-architecture-choices", ...(newClassicLocked ? ["system-architecture-newclassic-reason"] : [])].join(" ");
  return `
    <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""} data-id="${escapeAttr(vm.id)}">
      <div class="form-group">
        <label for="setting-system-architecture">Architecture</label>
        <select class="input" id="setting-system-architecture" aria-describedby="${described}" ${isRunning ? "disabled" : ""}>${options}</select>
      </div>
      <dl class="system-architecture-choices" id="system-architecture-choices">
        ${choicesForList.map((choice) => `
        <dt>${escapeHtml(choice.title)} <span class="managed-badge">${escapeHtml(choice.badge)}</span></dt>
        <dd>${escapeHtml(choice.description)}</dd>`).join("")}
      </dl>
      ${newClassicLocked ? `<p class="ss-text-muted system-architecture-reason" id="system-architecture-newclassic-reason">New Classic is not available for this Mac: ${escapeHtml(newClassicReason!)}</p>` : ""}
      <p class="ss-text-muted">Takes effect the next time this Mac starts. The startup log names the architecture that ran.</p>
      ${requires256 ? '<p class="ss-text-muted">Choose 256 MB in Mac Memory before changing the architecture.</p>' : ""}
      ${renderNewClassicSnapshotControls(vm, isRunning, policy?.snapshot ?? null)}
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
      summary: newClassicSnapshotSummary(null),
    };
  }
  return {
    visible: true,
    canRevert: !isRunning,
    canDelete: !isRunning,
    summary: newClassicSnapshotSummary(snapshot.taken_at),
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

export function newClassicSnapshotSummary(takenAt: string | null | undefined): string {
  if (!takenAt) {
    return "No snapshot yet. SheepStation takes one automatically each time New Classic starts.";
  }
  const when = formatLastBooted(takenAt);
  return `Snapshot taken ${when ? `on ${when}, ` : ""}just before the last New Classic session started. It holds only that one moment.`;
}

export function renderNewClassicSnapshotControls(
  vm: VmProfile,
  isRunning: boolean,
  snapshotPolicy?: NewClassicSnapshotDto | null,
): string {
  const state: NewClassicSnapshotState = snapshotPolicy
    ? {
        visible: snapshotPolicy.visible,
        canRevert: snapshotPolicy.canRevert,
        canDelete: snapshotPolicy.canDelete,
        summary: newClassicSnapshotSummary(snapshotPolicy.takenAt),
      }
    : newClassicSnapshotState(vm, isRunning);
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

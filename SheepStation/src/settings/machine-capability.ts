import { escapeHtml } from "../shared/escape.ts";
import type { MachineCapabilityStatus, SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import { findActiveSuspendedSnapshot } from "../shared/snapshots.ts";

export type MachineCapabilitySetting = "faithful" | "enhanced";

export interface MachineCapabilityChoice {
  value: MachineCapabilitySetting;
  label: string;
}

export const MACHINE_CAPABILITY_CHOICES: readonly MachineCapabilityChoice[] = [
  { value: "faithful", label: "Classic Mac OS 9.2.2 (Faithful)" },
  { value: "enhanced", label: "SheepStation OS 9.3 (Enhanced)" },
];

export type CapabilitySnapshotGuard =
  | { allowed: true; requiresConfirmation: boolean; savedSnapshotCount: number }
  | { allowed: false; reason: string };

export function supportsEnhancedCapability(
  vm: Pick<VmProfile, "machine_target" | "system_architecture">,
): boolean {
  return vm.machine_target === "newworld" && vm.system_architecture !== "newclassic";
}

export function currentMachineCapability(
  vm: Pick<VmProfile, "machine_target" | "system_architecture" | "machine_capability">,
): MachineCapabilitySetting {
  if (!supportsEnhancedCapability(vm)) return "faithful";
  return vm.machine_capability === "enhanced" ? "enhanced" : "faithful";
}

export function machineCapabilityLabel(value: MachineCapabilitySetting): string {
  return value === "enhanced"
    ? "SheepStation OS 9.3 (Enhanced)"
    : "Classic Mac OS 9.2.2 (Faithful)";
}

export function machineCapabilityUnavailableReason(
  vm: Pick<VmProfile, "machine_target" | "system_architecture">,
  status?: MachineCapabilityStatus | null,
): string | null {
  if (status && !status.supported && status.unavailableReason) {
    return status.unavailableReason;
  }
  if (vm.machine_target !== "newworld") {
    return "Enhanced capability is available only for New World Macs.";
  }
  if (vm.system_architecture === "newclassic") {
    return "Enhanced capability is unavailable under New Classic. Choose Coherent Memory first.";
  }
  return null;
}

export function evaluateCapabilitySnapshotGuard(
  snapshots: SnapshotSummary[],
): CapabilitySnapshotGuard {
  if (findActiveSuspendedSnapshot(snapshots)) {
    return {
      allowed: false,
      reason:
        "Resume and shut down this Mac, or delete its Suspended snapshot, before changing its capability profile. Cross-capability restore is refused.",
    };
  }
  if (snapshots.length > 0) {
    return {
      allowed: true,
      requiresConfirmation: true,
      savedSnapshotCount: snapshots.length,
    };
  }
  return {
    allowed: true,
    requiresConfirmation: false,
    savedSnapshotCount: 0,
  };
}

export function machineCapabilityHelpText(
  vm: Pick<VmProfile, "machine_target" | "system_architecture" | "machine_capability">,
  running: boolean,
  status?: MachineCapabilityStatus | null,
): string {
  const unavailable = machineCapabilityUnavailableReason(vm, status);
  if (unavailable) {
    return unavailable;
  }
  const effective = status?.effectiveNextStart ?? currentMachineCapability(vm);
  const parts: string[] = [];
  if (running) {
    parts.push("Shut down this Mac to change its capability profile.");
    if (status?.runningAs) {
      parts.push(`Currently running as ${machineCapabilityLabel(status.runningAs)}.`);
    }
  } else {
    parts.push(
      effective === "enhanced"
        ? "Next start enables Enhanced capabilities. This does not install OS 9.3; choose a universal 9.2.2 CD in the Library for companion setup. Switching back to Faithful keeps all guest files and disks intact."
        : "Next start uses Classic Mac OS 9.2.2 (Faithful). Switching keeps all guest files and disks intact.",
    );
  }
  return parts.join(" ");
}

export function renderMachineCapabilityControl(
  vm: VmProfile,
  running: boolean,
  status?: MachineCapabilityStatus | null,
): string {
  if (vm.machine_target !== "newworld") {
    return `<p class="ss-text-muted">${escapeHtml(machineCapabilityHelpText(vm, running, status))}</p>`;
  }
  const selected: MachineCapabilitySetting = status?.configured ?? currentMachineCapability(vm);
  const unavailable = machineCapabilityUnavailableReason(vm, status);
  const controlDisabled = running || Boolean(unavailable && selected === "faithful");
  const options = MACHINE_CAPABILITY_CHOICES.map((choice) => {
    const optionDisabled = choice.value === "enhanced" && Boolean(unavailable);
    return `<option value="${choice.value}" ${choice.value === selected ? "selected" : ""} ${optionDisabled ? "disabled" : ""}>${escapeHtml(choice.label)}</option>`;
  }).join("");
  const enhancedOptions = selected === "enhanced" && !unavailable
    ? `<div class="setup-callout" data-enhanced-capability-options>
        <strong>SheepStation OS 9.3 capabilities enabled</strong>
        <p class="ss-text-muted">Enhanced capabilities enable native Rust apps and Spare Mac. To install OS 9.3, select this Mac in the Library and choose your universal Mac OS 9.2.2 CD for companion setup. Hybrid, WebView, Automation (MCP), and Shared Folders remain separately opt-in.</p>
      </div>`
    : `<p class="ss-text-muted" data-faithful-capability-note>OS 9.3 enhanced features are hidden while in Faithful mode. Installed guest files and disks remain intact.</p>`;
  return `
    <div class="form-group">
      <label for="setting-machine-capability">Capability profile</label>
      <select class="input" id="setting-machine-capability" aria-describedby="machine-capability-help" ${controlDisabled ? "disabled" : ""}>
        ${options}
      </select>
      <p class="ss-text-muted" id="machine-capability-help">${escapeHtml(machineCapabilityHelpText(vm, running, status))}</p>
      ${enhancedOptions}
    </div>`;
}

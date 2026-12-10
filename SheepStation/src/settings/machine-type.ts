import { escapeHtml } from "../shared/escape.ts";
import type { MachineTypeStatus, VmProfile } from "../shared/ipc-types.ts";

export type MachineTypeSetting = "auto" | "laptop" | "desktop";
export type ResolvedMachineType = "laptop" | "desktop";

export interface MachineTypeChoice {
  value: MachineTypeSetting;
  label: string;
}

export const MACHINE_TYPE_CHOICES: readonly MachineTypeChoice[] = [
  { value: "auto", label: "Automatic" },
  { value: "laptop", label: "Laptop (PowerBook)" },
  { value: "desktop", label: "Desktop (Power Mac)" },
];

export function supportsPowerBookProfile(
  vm: Pick<VmProfile, "machine_target" | "system_architecture">,
): boolean {
  return vm.machine_target === "newworld" && vm.system_architecture !== "newclassic";
}

/**
 * Legacy saved Macs without `machine_type` stay Desktop unless the user
 * switches them explicitly; only New World Coherent Macs support Laptop mode.
 */
export function currentMachineType(
  vm: Pick<VmProfile, "machine_target" | "system_architecture" | "machine_type">,
): MachineTypeSetting {
  if (!supportsPowerBookProfile(vm)) return "desktop";
  if (vm.machine_type === "auto") return "auto";
  if (vm.machine_type === "laptop") return "laptop";
  return "desktop";
}

export function resolveMachineTypeLabel(value: ResolvedMachineType): string {
  return value === "laptop" ? "Laptop (PowerBook)" : "Desktop (Power Mac)";
}

export function machineTypeHelpText(
  vm: Pick<VmProfile, "machine_target" | "system_architecture" | "machine_type">,
  running: boolean,
  status?: MachineTypeStatus | null,
): string {
  if (vm.machine_target !== "newworld") {
    return "Old World Macs always emulate a Desktop Power Macintosh.";
  }
  if (vm.system_architecture === "newclassic") {
    return "New Classic Macs always emulate a Desktop Power Macintosh.";
  }
  const configured = currentMachineType(vm);
  const nextStart: ResolvedMachineType = status?.effectiveNextStart
    ?? (configured === "laptop"
      ? "laptop"
      : configured === "desktop"
        ? "desktop"
        : (status?.hostHasInternalBattery ? "laptop" : "desktop"));
  const parts: string[] = [];
  if (configured === "auto") {
    if (status) {
      parts.push(`Automatic resolves to ${resolveMachineTypeLabel(nextStart)} on this computer.`);
    } else {
      parts.push("Automatic uses Laptop on Macs with a built-in battery, and Desktop otherwise.");
    }
  } else {
    parts.push(`Configured as ${resolveMachineTypeLabel(nextStart)}.`);
  }
  if (running && status?.runningAs) {
    if (status.runningAs !== nextStart) {
      parts.push(
        `Currently running as ${resolveMachineTypeLabel(status.runningAs)}; changes apply on next start.`,
      );
    } else {
      parts.push(`Currently running as ${resolveMachineTypeLabel(status.runningAs)}.`);
    }
  } else if (running) {
    parts.push("Changes apply on next start.");
  }
  return parts.join(" ");
}

export function renderMachineTypeControl(
  vm: VmProfile,
  running: boolean,
  status?: MachineTypeStatus | null,
): string {
  if (!supportsPowerBookProfile(vm)) {
    return `<p class="ss-text-muted">${escapeHtml(machineTypeHelpText(vm, running, status))}</p>`;
  }
  const selected = currentMachineType(vm);
  const options = MACHINE_TYPE_CHOICES.map((choice) => {
    const label = choice.value === "auto" && status
      ? `Automatic (${status.hostHasInternalBattery ? "Laptop" : "Desktop"})`
      : choice.label;
    return `<option value="${choice.value}" ${choice.value === selected ? "selected" : ""}>${escapeHtml(label)}</option>`;
  }).join("");
  return `
    <div class="form-group">
      <label for="setting-machine-type">Machine type</label>
      <select class="input" id="setting-machine-type" aria-describedby="machine-type-help">
        ${options}
      </select>
      <p class="ss-text-muted" id="machine-type-help">${escapeHtml(machineTypeHelpText(vm, running, status))}</p>
    </div>`;
}

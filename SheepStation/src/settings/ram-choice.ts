/**
 * Settings UI renderer for Mac Memory (`#98 6B`).
 *
 * Eligibility and refusal copy come from the Rust backend (`ram_policy.rs` via
 * `get_vm_policies` / `get_ram_policy`); this module only renders the backend DTO.
 */
import { escapeHtml } from "../shared/escape.ts";
import type { RamPolicyDto, VmProfile } from "../shared/ipc-types.ts";
import { NEW_WORLD_RAM_MB, OLD_WORLD_RAM_MB } from "./ram-policy.ts";

export { MIN_UNCLASSIC_RAM_MB } from "./ram-policy.ts";

export function renderRamOptions(vm: VmProfile, policy?: RamPolicyDto | null): string {
  if (policy && policy.sizes.length > 0) {
    return policy.sizes
      .map(
        (entry) =>
          `<option value="${entry.mb}" ${entry.mb === vm.ram_mb ? "selected" : ""} ${entry.available ? "" : "disabled"}>${entry.mb} MB</option>`,
      )
      .join("");
  }
  const sizes = vm.machine_target === "newworld" ? NEW_WORLD_RAM_MB : OLD_WORLD_RAM_MB;
  return sizes
    .map((m) => {
      const disabled = vm.machine_target === "newworld" && m !== 256 && m !== vm.ram_mb;
      return `<option value="${m}" ${m === vm.ram_mb ? "selected" : ""} ${disabled ? "disabled" : ""}>${m} MB</option>`;
    })
    .join("");
}

export function renderRamHelp(vm: VmProfile, policy?: RamPolicyDto | null): string {
  if (vm.machine_target !== "newworld") return "";
  const text =
    policy?.helpText
    ?? "256 MB is the default. Memory options finish loading from SheepStation.";
  return `<p class="ss-text-muted" id="ram-help">${escapeHtml(text)}</p>`;
}

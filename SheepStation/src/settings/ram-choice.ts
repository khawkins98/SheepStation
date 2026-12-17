/** Settings availability only: the backend and engine recheck the launch. */
import { escapeHtml } from "../shared/escape.ts";
import type { VmProfile } from "../shared/ipc-types.ts";
import { currentSystemArchitecture } from "./system-architecture.ts";
import { NEW_WORLD_RAM_MB, isRestrictedRamMb } from "./ram-policy.ts";

export const MIN_UNCLASSIC_RAM_MB = 128;

export function restrictedRamUnavailableReason(vm: VmProfile): string | null {
  if (vm.storage_topology !== "native-separate-v1" || vm.newworld_boot_role !== "installed" || !vm.system_disk
      || (vm.os_target && vm.os_target !== "macos922")) {
    return "Memory sizes other than 256 MB require an installed Mac OS 9.2.2 Mac with its own system disk.";
  }
  if (vm.rom_override || vm.media_rom?.family !== "v02.28") {
    return "Memory sizes other than 256 MB require the Mac OS 9.2.2 ROM from the system disk. Use 256 MB for a custom ROM.";
  }
  if (currentSystemArchitecture(vm) !== "coherent") {
    return "Memory sizes other than 256 MB require Coherent Memory. Choose 256 MB before changing the architecture.";
  }
  return null;
}

/** Per-size availability (#2871 Phase B): 128, 256, 512 and 768 MB work under Coherent Virtual Memory; 64 MB and 1024 MB stay off-only. */
export function ramSizeUnavailableReason(vm: VmProfile, sizeMb: number): string | null {
  if (vm.machine_target !== "newworld" || !isRestrictedRamMb(sizeMb)) return null;
  const base = restrictedRamUnavailableReason(vm);
  if (base) return base;
  if (sizeMb === 64 && vm.guest_virtual_memory === true) {
    return "64 MB does not support Virtual Memory. Set Virtual Memory to Follow Mac OS or Off, or choose 128, 256, 512 or 768 MB.";
  }
  if (sizeMb === 1024 && vm.guest_virtual_memory === true) {
    return "1024 MB does not support Virtual Memory (Mac OS 9 disables Virtual Memory at 1 GB). Set Virtual Memory to Follow Mac OS or Off, or choose 128, 256, 512 or 768 MB.";
  }
  if (sizeMb < MIN_UNCLASSIC_RAM_MB && vm.unclassic?.enabled) {
    return "64 MB is not enough memory for UnClassic. Turn off UnClassic, or choose 128, 256, 512, 768 or 1024 MB.";
  }
  return null;
}

/** Why Virtual Memory cannot be turned on for this Mac, or null when allowed. */
export function guestVmRamUnavailableReason(vm: VmProfile): string | null {
  if (vm.machine_target !== "newworld") return null;
  // New Classic has no guest Virtual Memory support (#2851); 256 MB is its only valid RAM size,
  // so delegating to ramSizeUnavailableReason(..., 256) alone would wrongly return null here.
  if (currentSystemArchitecture(vm) === "newclassic") {
    return "New Classic does not support Mac OS virtual memory.";
  }
  return ramSizeUnavailableReason({ ...vm, guest_virtual_memory: true }, vm.ram_mb);
}

export function renderRamOptions(vm: VmProfile): string {
  const sizes = vm.machine_target === "newworld" ? NEW_WORLD_RAM_MB : [64, 128, 256, 512];
  return sizes.map(m => `<option value="${m}" ${m === vm.ram_mb ? "selected" : ""} ${ramSizeUnavailableReason(vm, m) ? "disabled" : ""}>${m} MB</option>`).join("");
}

export function renderRamHelp(vm: VmProfile): string {
  if (vm.machine_target !== "newworld") return "";
  const base = restrictedRamUnavailableReason(vm);
  const text = base
    || (vm.unclassic?.enabled
      ? "UnClassic requires at least 128 MB (128, 256, 512, 768 or 1024 MB). Turn off UnClassic to run with 64 MB."
      : vm.guest_virtual_memory === true
        ? "With Virtual Memory set to On, Coherent Memory supports 128, 256, 512 or 768 MB. 64 MB and 1024 MB do not support Virtual Memory."
        : "256 MB is the default. 128, 256, 512 and 768 MB support Virtual Memory on Coherent Memory; at 64 MB and 1024 MB Mac OS runs without Virtual Memory.");
  return `<p class="ss-text-muted" id="ram-help">${escapeHtml(text)}</p>`;
}

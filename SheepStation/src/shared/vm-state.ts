import { usesOs93SetupCd } from "./os93-setup.ts";
/**
 * Pure predicates over a VmProfile: no DOM, no IPC, no module state.
 *
 * Shared so that the settings renderer can be extracted without importing the Library it is
 * rendered by. Moved out of main.ts unchanged (#814).
 */
import type { VmProfile } from "./ipc-types.ts";

/**
 * The Mac generation, named the way Apple's engineers named it.
 *
 * "Old World" and "New World" are real and load-bearing -- they decide the ROM, who owns the media,
 * and which launch path runs -- but they are Apple hardware jargon from 1998, and users told us so:
 * neither of two reviewers could say what either meant, and one wanting "Mac OS 9" could not tell
 * which of two cards would give it to them when both mentioned Mac OS 9.
 *
 * So the term survives only where it is explained (Mac Settings → Overview, beside "Fixed for
 * this Mac"). Everywhere a user is choosing or scanning, use `machineTargetSummary` instead, which
 * says what they actually get.
 */
export function machineTargetLabel(vm: VmProfile): string {
  return vm.machine_target === "newworld" ? "New World" : "Old World";
}

/** What this Mac runs, for surfaces where the user is choosing or scanning rather than configuring. */
export function machineTargetSummary(vm: VmProfile): string {
  return vm.machine_target === "newworld" ? "Mac OS 9.2.2" : "System 7–9.0.4";
}

/** One sentence explaining the generation, for a title attribute or a help line. */
export function machineTargetExplanation(vm: VmProfile): string {
  return vm.machine_target === "newworld"
    ? "New World: the Power Mac G4 era. Runs Mac OS 9.2.2 with a ROM and launch profile SheepStation manages."
    : "Old World: Power Macintosh models up to 1998. Runs System 7.5 through Mac OS 9.0.4 using a ROM file you supply.";
}

export function hasPersistentNewWorldDisk(vm: VmProfile): boolean {
  return vm.machine_target === "newworld" && (
    vm.storage_topology === "native-separate-v1" ||
    vm.installer_partition != null ||
    vm.installed_partition != null ||
    vm.active_boot_partition != null
  );
}

export function newWorldInstallPhase(vm: VmProfile): "source" | "installer" | "pending" | "failed" | "installed" {
  if (!hasPersistentNewWorldDisk(vm)) return "source";
  if (vm.storage_topology === "native-separate-v1") {
    if (vm.newworld_boot_role === "installed") return "installed";
    if (vm.newworld_boot_role === "target-failed") return "failed";
    if (vm.newworld_boot_role === "target-pending") return "pending";
    return "installer";
  }
  return vm.installed_partition != null && vm.active_boot_partition === vm.installed_partition
    ? "installed"
    : "installer";
}

/** Startup installer selection lives separately from discs inserted while the Mac runs. */
export function startupInstallerPath(vm: VmProfile): string | null {
  return vm.storage_topology === "native-separate-v1" && (usesOs93SetupCd(vm) || newWorldInstallPhase(vm) === "installer")
    ? vm.installer_media || null
    : null;
}

/**
 * Whether this Mac provisions the runtime optical device and is ready to use it.
 *
 * Single source of truth (#920) for a condition that used to be retyped separately for the
 * Console footer/buttons and the native menu sync -- the two computations drifted apart from
 * the Rust backend's own restatement of the same fact (`VmProfile::optical_device_topology_reason`
 * in core/src/vm.rs), and the drift showed up as a misleading message: a combined-disk
 * (legacy) NewWorld Mac -- like this fork's own "Fresh Dogfood" VM -- was told to wait for "a
 * managed NewWorld installation" to be "verified", which it already was; the actual reason is
 * that device 1 is provisioned only by the native-separate-storage boot launch (`sheep boot
 * --system ...`), and the legacy combined-disk boot path never wires up a second ATA device.
 *
 * #1065 provisions that same device-1 model for combined-disk NewWorld launches while leaving
 * their combined image at device 0. Old World remains separate and uses its existing driver.
 */
export type OpticalDeviceReadiness =
  | { ready: true }
  | { ready: false; reason: "oldworld" | "not-installed" | "os93-setup" };

export function opticalDeviceReadiness(vm: VmProfile): OpticalDeviceReadiness {
  if (vm.machine_target !== "newworld") return { ready: false, reason: "oldworld" };
  if (usesOs93SetupCd(vm)) return { ready: false, reason: "os93-setup" };
  if (newWorldInstallPhase(vm) !== "installed") return { ready: false, reason: "not-installed" };
  return { ready: true };
}

/**
 * Refusal copy for a not-ready `OpticalDeviceReadiness` now lives in `shared/refusals.ts`,
 * which carries two layers -- the plain consequence and the exact mechanism -- and names the
 * guard expression each one fronts. The single-string version that used to live here led with
 * the mechanism ("no separate ATA device 1") and never said what the user could not do.
 */

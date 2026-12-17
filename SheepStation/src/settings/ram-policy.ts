/** Product choices stay explicit; a size calculation alone does not qualify a Mac. */
import type { VmProfile } from "../shared/ipc-types.ts";

export const NEW_WORLD_RAM_MB = [64, 128, 256, 512, 768, 1024] as const;

export function isRestrictedRamMb(size: number): boolean {
  return NEW_WORLD_RAM_MB.some(m => m === size) && size !== 256;
}

/** Keep Old World settings independent of the supported New World boot contract. */
export function requiresQualifiedRamConfiguration(
  vm: Pick<VmProfile, "machine_target" | "ram_mb">,
): boolean {
  return vm.machine_target === "newworld" && isRestrictedRamMb(vm.ram_mb);
}

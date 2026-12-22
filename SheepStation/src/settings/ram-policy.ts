/** Product choices stay explicit; backend `ram_policy.rs` (`get_vm_policies`) is the single authority. */

export const NEW_WORLD_RAM_MB = [64, 128, 256, 512, 768, 1024] as const;
export const OLD_WORLD_RAM_MB = [64, 128, 256, 512] as const;
export const MIN_UNCLASSIC_RAM_MB = 128;

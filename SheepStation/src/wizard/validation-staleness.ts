/**
 * Whether a Setup Assistant media check answered a question that is no longer being asked.
 *
 * The checks are slow IPC calls, and the user can change their mind while one is in flight. The
 * guards used to compare target, path and ROM override only. Switching the setup method
 * (Fresh Install / existing system disk) keeps the path, so a late installer result marked the
 * media ready for an "existing disk" setup with no disk chosen: Continue enabled, then Create
 * did nothing. The mirror case sent `create_vm` an empty disk path. Every input that selects
 * which check runs belongs in this key; add new ones here, not at the call sites.
 */
export interface WizardValidationKey {
  machineTarget: string;
  targetDiskMode: string;
  path: string;
  romOverride: string | null;
}

export function wizardValidationIsStale(asked: WizardValidationKey, now: WizardValidationKey): boolean {
  return asked.machineTarget !== now.machineTarget
    || asked.targetDiskMode !== now.targetDiskMode
    || asked.path !== now.path
    || asked.romOverride !== now.romOverride;
}

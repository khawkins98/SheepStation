/**
 * The New Mac wizard's default and its "is there anything to lose?" test (#2530).
 *
 * Mac OS 9.2.2 is the one supported product path (#2503), so the wizard opens with it already
 * chosen and runs its support check at once: a newcomer can press Next without first clicking the
 * only recommended card. Old World stays in the Advanced fold, unchanged.
 */

/** The target and capability the wizard preselects when it opens. */
export const DEFAULT_WIZARD_TARGET = "newworld" as const;
export const DEFAULT_WIZARD_CAPABILITY = "enhanced" as const;

export interface WizardProgressState {
  machineTarget: string;
  machineCapability?: "faithful" | "enhanced";
  romPath: string;
  romOverride: boolean;
  diskPath: string;
  cdPath: string;
  targetDiskPath: string;
}

/**
 * Whether cancelling the wizard should ask "Discard This Setup?".
 *
 * Counts only things the user chose: a step advance, a ROM they picked, or a file they picked.
 * It deliberately does NOT count `romPath` on the 9.2.2 path by itself, because the support check
 * fills that in with the registry's default ROM without the user doing anything. Before #2530
 * nothing was preselected, so an untouched wizard had no ROM path; now the preselection runs the
 * check on open, and counting that path would make Escape on an untouched wizard ask for
 * confirmation (the failure confirms.spec.ts guards). An Old World ROM path is always the user's
 * own pick, so it still counts.
 *
 * What this does not establish: that the choices are valid, or that anything was written to disk.
 */
export function wizardHasProgress(step: number, state: WizardProgressState): boolean {
  if (step > 0) return true;
  const userChoseRom = state.romOverride || (state.machineTarget === "oldworld" && Boolean(state.romPath));
  return userChoseRom || Boolean(state.diskPath) || Boolean(state.cdPath) || Boolean(state.targetDiskPath);
}

/**
 * Whether choosing `requested` on step 1 has nothing to do.
 *
 * Re-choosing the card that is already selected would otherwise clear the step and re-run the
 * support check, so Next would flicker to disabled for a beat right after the wizard opened with
 * 9.2.2 preselected. A failed check (`targetReady === false`) is the exception: clicking the card
 * again is the user's way to retry it.
 */
export function isWizardTargetReselect(
  current: string,
  targetReady: boolean | null,
  requested: string,
): boolean {
  return current === requested && targetReady !== false;
}

/**
 * Whether choosing the same experience tier (`machineTarget` + `machineCapability`) has nothing to do.
 */
export function isWizardExperienceReselect(
  currentTarget: string,
  currentCapability: "faithful" | "enhanced",
  targetReady: boolean | null,
  requestedTarget: string,
  requestedCapability: "faithful" | "enhanced",
): boolean {
  return currentTarget === requestedTarget
    && currentCapability === requestedCapability
    && targetReady !== false;
}

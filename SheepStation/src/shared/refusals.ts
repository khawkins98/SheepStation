/**
 * Why a control is unavailable, in two layers.
 *
 * The refusals in this app were precise and unreadable: *"This Mac uses combined storage,
 * which has no separate ATA device 1 -- only a Native Separate Storage installation provisions
 * one."* True, and it names three implementation concepts before it says what the user cannot
 * do.
 *
 * Every refusal therefore carries BOTH: a plain sentence about the consequence, and the exact
 * mechanism in a muted detail line. **The mechanism is never deleted.** This repo's
 * methodology is built on instruments certifying what they measured, and a refusal string is
 * an instrument -- it tells a user, and a future agent reading a screenshot, why the app said
 * no. Copy that names the wrong mechanism sends both down a false path.
 *
 * That is not hypothetical here. Drafting this section produced two refusals naming the wrong
 * mechanism -- "can't take a disc while it's running" when the guard is device-1 exclusivity
 * and fires whether running or stopped, and "the Work Disk is using this connection" when it
 * is the Exchange disk that occupies device 1. Both were caught in review, neither by the
 * author. Hence `guard`: every entry names the expression it fronts, so the claim can be
 * checked against the code rather than believed.
 *
 * See the IA spec, section 3.6.
 */
export interface Refusal {
  /** What the user cannot do, and what to do instead. No implementation nouns. */
  consequence: string;
  /** The exact mechanism, shown as muted detail. Never omitted. */
  mechanism: string;
  /**
   * The guard expression this copy fronts, as it appears in the source.
   *
   * Not decoration: it is what makes the consequence sentence checkable. A reviewer reads the
   * guard, then asks whether the plain sentence is true of it.
   */
  guard: string;
}

export const REFUSALS = {
  /** `opticalDeviceReadiness`: `vm.machine_target !== "newworld"` (shared/vm-state.ts). */
  opticalSetup: {
    consequence: "Setup ejects both discs after the Mac restarts from the hard disk. If the Apple CD stays on the desktop, eject it in Finder.",
    mechanism: "Normal insert and swap controls are unavailable while companion setup is active.",
    guard: "usesOs93SetupCd(vm)",
  },
  opticalOldWorld: {
    consequence:
      "This Mac's CD drive is set up in its settings rather than swapped while it runs. "
      + "Open CD/DVD settings to choose a disc image.",
    mechanism:
      "Old World Macs reach CD-ROM media through their own driver path, not the runtime "
      + "optical device this control uses.",
    guard: 'vm.machine_target !== "newworld"',
  },

  /** `opticalDeviceReadiness`: `newWorldInstallPhase(vm) !== "installed"`. */
  opticalNotInstalled: {
    consequence: "Finish installing Mac OS on this Mac, and its disc drive becomes available.",
    // Same mechanism as before, in fewer implementation nouns: "installed" is the install phase
    // SheepStation records only after the system disk starts Mac OS to a settled Finder desktop
    // without the installer CD.
    mechanism:
      "The disc drive is switched on once this Mac has started Mac OS from its own system disk, "
      + "without the installer, and reached the Finder desktop.",
    guard: 'newWorldInstallPhase(vm) !== "installed"',
  },

  /**
   * `canUseOptical`: `!vm.exchange_disk` (main.ts), mirrored in the Console footer.
   *
   * NOT the Work Disk. The Work Disk deliberately takes no ATA device and no CD tray -- a
   * Work Disk and a disc coexisting is the measured point of that mechanism. An earlier draft
   * of this copy named it anyway.
   */
  opticalExchangeDiskHolds: {
    consequence:
      "The removable disk is in the drive. Disconnect it while this Mac is stopped, and you "
      + "can put a disc in instead.",
    mechanism:
      "A disc and a removable disk share one connection, and the removable disk currently "
      + "holds it. A Work Disk is different: it needs no drive and can be used at the same "
      + "time as a disc.",
    guard: "vm.exchange_disk",
  },

  /**
   * `opticalUnclassicDisk`: `running && unclassicDiskAttached` (main.ts).
   *
   * When UnClassic attaches `UnClassic.dsk` onto ATA device 1 at startup (no CD or removable disk
   * was attached), device 1 is occupied for the rest of that run. Shutting down frees it for a disc.
   */
  opticalUnclassicDiskHolds: {
    consequence:
      "UnClassic is using the second disk slot. Shut down to insert a disc for next start.",
    mechanism:
      "UnClassic attaches its volume onto ATA device 1 when no disc or removable disk is "
      + "attached at startup, so a disc cannot be inserted during this run (shortcuts copied "
      + "onto your startup disk still launch UnClassic).",
    guard: "running && unclassicDiskAttachedVmIds.has",
  },

  /** Advanced: `ensure_shared_folder_change_allowed` refuses while running (main.rs). */
  sharedFolderRunning: {
    consequence: "Shut this Mac down to change its shared folder.",
    mechanism:
      "The folder is handed to the emulator when it starts, so a change part-way through "
      + "would not reach Mac OS.",
    guard: "ensure_shared_folder_change_allowed: running",
  },
} as const satisfies Record<string, Refusal>;

export type RefusalKey = keyof typeof REFUSALS;

/** Both layers, ready to render: the plain sentence first, the mechanism as muted detail. */
export function refusalText(key: RefusalKey): { consequence: string; mechanism: string } {
  const refusal = REFUSALS[key];
  return { consequence: refusal.consequence, mechanism: refusal.mechanism };
}

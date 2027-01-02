import type { VmProfile, UpgradeDiscStatus } from "./ipc-types.ts";

export function wantsOs93(w: { machineTarget: string; machineCapability: string; osTarget: string }): boolean {
  return w.machineTarget === "newworld" && w.machineCapability === "enhanced" && w.osTarget === "macos922";
}

export function os93Installer(w: { machineTarget: string; machineCapability: string; osTarget: string; targetDiskMode: string; diskPath: string; cdPath: string }): string | null {
  return wantsOs93(w) ? (w.targetDiskMode === "existing" ? w.cdPath : w.diskPath) || null : null;
}

/** Optical ownership only: an interrupted HD boot must retain normal disc controls. */
export function usesOs93SetupCd(vm: Pick<VmProfile, "os93_setup" | "newworld_boot_role"> | null | undefined): boolean {
  return Boolean(vm?.os93_setup && (vm.newworld_boot_role === "installer" || vm.os93_setup === "checking"));
}

/** Snapshot bundles cannot preserve an unverified setup. A disk backup can. */
export function os93SnapshotRestriction(vm: Pick<VmProfile, "os93_setup" | "os93_setup_deferred" | "newworld_boot_role" | "disposable">): string | null {
  if (vm.os93_setup_deferred) {
    if (vm.disposable) return "To save snapshots or suspend, finish OS 9.3 setup on the original Mac and create a new Spare Mac.";
    return "To save snapshots or suspend, finish OS 9.3 setup in Enhanced mode or restore a disk backup from before setup.";
  }
  if (!vm.os93_setup) return null;
  if (needsOs93RetryCd(vm)) return "Choose Retry with CD in the Library after shutdown to finish OS 9.3 setup before using snapshots.";
  return "Finish OS 9.3 setup and shut down normally before using snapshots or suspending.";
}

export const OS93_DISC_GUIDANCE = "Setup ejects both discs after the Mac restarts from the hard disk.";
export const OS93_EJECT_FALLBACK = "If the Apple CD stays on the desktop, eject it in Finder.";

export function os93DiscLabel(vm: Pick<VmProfile, "os93_setup">): string {
  return vm.os93_setup === "checking" ? "Setup discs eject automatically" : "OS 9.3 setup CD";
}

/** A normal launch of this Mac has no companion. Only Retry with CD stages it again. */
export function needsOs93RetryCd(vm: Pick<VmProfile, "os93_setup" | "newworld_boot_role">): boolean {
  return vm.os93_setup === "incomplete" && !usesOs93SetupCd(vm);
}

// The wizard knows whether the disk is new. After a restart a pending Mac
// may already have 9.2.2, so the Library must allow for either case.
export function os93Steps(mode: "create" | "existing" | "none" = "none"): string {
  const first = mode === "existing"
    ? "Start from the universal Mac OS 9.2.2 CD and skip Apple's installer."
    : mode === "create"
      ? "Run Mac OS Install from the universal Mac OS 9.2.2 CD. When it finishes, choose <strong>Quit</strong>."
      : "Start from the universal Mac OS 9.2.2 CD. On a new disk, run Mac OS Install and choose <strong>Quit</strong>. If 9.2.2 is already installed, skip Apple's installer.";
  return `<ol class="os93-setup-steps">
    <li>${first}</li>
    <li>On the read-only companion, open <strong>Install SheepStation OS 9.3</strong>. Confirm the hard disk and options, then choose <strong>Install</strong> and <strong>Restart</strong>.</li>
    <li>Leave both discs in place. ${OS93_DISC_GUIDANCE}${mode === "existing" ? "" : " Setup Assistant may appear on a new Mac."}</li>
  </ol>`;
}

export const OS93_STEPS = os93Steps();

export function canBeginOs93(vm: VmProfile, status?: UpgradeDiscStatus): boolean {
  return vm.machine_target === "newworld"
    && vm.machine_capability === "enhanced" && vm.system_architecture !== "newclassic" && vm.storage_topology === "native-separate-v1"
    && !vm.disposable && !status?.alreadyUpgraded
    && (Boolean(vm.os93_setup) || (status?.eligible === true && status.currentOsVersion === "9.2.2"));
}

export function os93SetupConflict(w: { machineTarget: string; machineCapability: string; osTarget: string; nativeNvram: boolean; romOverride: boolean; ramMb: number }): string | null {
  if (!wantsOs93(w)) return null;
  if (w.romOverride) return "OS 9.3 setup needs the automatic v02.28 ROM from your universal 9.2.2 CD. Turn off the custom ROM override.";
  if (w.ramMb !== 256) return "OS 9.3 setup needs 256 MB of Mac memory.";
  if (!w.nativeNvram) return "Turn on Remember PRAM settings so the companion can select the hard disk for Restart.";
  return null;
}

/** Recorded inspection wins over a remembered boot version, including after restore. */
export function installedOsLabel(vm: Pick<VmProfile, "os_version">, status?: Pick<UpgradeDiscStatus, "currentOsVersion" | "alreadyUpgraded">): string {
  const detected = vm.os_version || "";
  if (!status) return detected;
  // Upgrade eligibility reports a fallback 9.2.2 baseline even for an
  // unidentified Mac. Only a verified package can rename the operating system.
  if (status.currentOsVersion === "unknown") return "OS version unknown";
  if (status.alreadyUpgraded) return `SheepStation OS ${status.currentOsVersion}`;
  if (detected.startsWith("SheepStation OS ") && status.currentOsVersion === "9.2.2") return "Mac OS 9.2.2";
  return detected;
}

/**
 * Format the Library row `.vm-row__meta` subtitle without duplicating the
 * `OS 9.3 ...` badge or showing a conflicting `Mac OS 9.2.2` line underneath it.
 * Only `"Mac OS <base>"` strings are used as a parenthetical base so unset or
 * already-rewritten labels never produce malformed bases.
 */
export function libraryRowOsSubtitle(
  vm: Pick<VmProfile, "os_version">,
  status?: Pick<UpgradeDiscStatus, "currentOsVersion" | "alreadyUpgraded">,
): string {
  if (status?.alreadyUpgraded && status.currentOsVersion !== "unknown") {
    const trimmed = vm.os_version?.trim() ?? "";
    if (trimmed.startsWith("Mac OS ")) {
      const base = trimmed.slice("Mac OS ".length).trim();
      if (base) return `SheepStation OS (${base} base)`;
    }
    return "SheepStation OS";
  }
  return installedOsLabel(vm, status);
}

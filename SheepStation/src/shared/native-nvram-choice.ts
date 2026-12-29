/**
 * "Remember PRAM settings": native NVRAM for Mac OS 9.2.2 Macs (#2681).
 *
 * On (the default for an eligible new Mac) gives the Mac its own NVRAM device. The backend
 * writes only a typed creation intent (vm.rs create_profile / set_native_nvram ->
 * nvram_ownership::begin_new_device), and every launch then starts the emulator with
 * NS_NVRAM_NATIVE_WIRE=1 plus the typed device handoff, so Mac OS keeps PRAM settings across
 * Restart and quit like a real Mac. Mac OS writes its own factory defaults on first start;
 * SheepStation seeds no PRAM bytes and imports nothing from the standard (legacy) PRAM file.
 *
 * Off keeps the device and its saved settings on disk, untouched, and starts the Mac on the
 * standard PRAM file instead; turning it back on uses the same saved settings again.
 *
 * Eligibility mirrors vm.rs native_nvram_unavailable_reason (the backend re-checks it and
 * returns the same sentences): a New World Mac with its own system disk, Mac OS 9.2.2, and the
 * ROM read from the installer or disk.
 */

export const NATIVE_NVRAM_LABEL = "Remember PRAM settings (recommended)";

export const NATIVE_NVRAM_NOTE =
  "PRAM is the small memory where Mac OS keeps settings such as the highlight colour, the "
  + "startup disk, and sound and time settings. With this on, the Mac keeps them across Restart "
  + "and quit, like a real Mac. You can change this later in the Mac's Settings -> PRAM.";

export const NATIVE_NVRAM_SETTING_LABEL = "Remember PRAM settings";

export const NATIVE_NVRAM_HELP = {
  on: "On: this Mac keeps PRAM settings (highlight colour, startup disk, sound and time settings) "
    + "across Restart and quit, like a real Mac.",
  offRetained: "Off: Mac OS uses standard PRAM settings that are not kept the way a real Mac keeps "
    + "them. The settings this Mac saved while it was on are kept, and come back if you turn it on again.",
  offNew: "Off: Mac OS uses standard PRAM settings that are not kept the way a real Mac keeps them. "
    + "Turning it on gives this Mac its own PRAM, starting from Mac OS's factory settings.",
} as const;

/** Confirmation copy for each Settings change. Exported so tests pin the wording. */
export const NATIVE_NVRAM_CONFIRM = {
  onNew: {
    title: "Turn On Remember PRAM Settings?",
    body: "This Mac gets its own PRAM, like a real Mac. Mac OS starts from its factory PRAM settings, "
      + "so you may need to set the highlight colour, startup disk, sound and time settings again once. "
      + "Settings saved while it was off won't carry over.",
    confirmLabel: "Turn On",
  },
  onRetained: {
    title: "Turn On Remember PRAM Settings?",
    body: "Mac OS goes back to the PRAM settings this Mac saved when this was last on. "
      + "Settings changed while it was off won't carry over.",
    confirmLabel: "Turn On",
  },
  off: {
    title: "Turn Off Remember PRAM Settings?",
    body: "Mac OS will start with standard PRAM settings and won't keep changes the way a real Mac does. "
      + "This Mac's saved PRAM settings are kept and come back if you turn this on again. "
      + "Settings changed while it is off won't carry over.",
    confirmLabel: "Turn Off",
  },
  cancelLabel: "Cancel",
} as const;

/** #2681 decision (a): restoring a disk backup leaves the Mac's PRAM store as it is. */
export const NATIVE_NVRAM_RESTORE_NOTE = "Restoring the disk doesn't change this Mac's PRAM settings.";

/** Shown after Duplicate when the source Mac had Remember PRAM settings on. */
export const NATIVE_NVRAM_DUPLICATE_NOTE =
  "Mac duplicated. The copy has its own disks. Settings that Mac OS keeps in PRAM, such as sound volume and time zone, start fresh in the copy.";

export interface NativeNvramWizardFacts {
  machineTarget: "" | "oldworld" | "newworld";
  osTarget: string;
  romOverride: boolean;
  targetDiskMode: "none" | "create" | "existing";
}

/** Why the wizard cannot offer it, or null when it can (same sentences as the backend). */
export function nativeNvramUnavailableReason(facts: NativeNvramWizardFacts): string | null {
  if (facts.machineTarget !== "newworld") return "It is available only for Mac OS 9.2.2 Macs.";
  if (facts.targetDiskMode !== "create" && facts.targetDiskMode !== "existing") {
    return "It needs a Mac with its own system disk.";
  }
  if (facts.osTarget !== "" && facts.osTarget !== "macos922") return "It is available only for Mac OS 9.2.2.";
  if (facts.romOverride) return "It needs the Mac OS 9.2.2 ROM from the installer or disk, not a custom ROM.";
  return null;
}

/** Whether the wizard should offer the (ticked by default) choice for these selections. */
export function nativeNvramOffered(facts: NativeNvramWizardFacts): boolean {
  return nativeNvramUnavailableReason(facts) === null;
}

/**
 * The `nativeNvram` value to send with `create_vm`. Always explicit: true only when offered
 * and ticked. A tick left over from before an earlier step changed to an unsupported
 * selection (for example a custom ROM) is never sent.
 */
export function nativeNvramRequestValue(facts: NativeNvramWizardFacts, chosen: boolean): boolean {
  return chosen === true && nativeNvramOffered(facts);
}

export interface NativeNvramProfile {
  machine_target: string;
  storage_topology?: string | null;
  os_target?: string | null;
  rom_override?: string | null;
  media_rom?: { family: string } | null;
  native_nvram_device?: string | null;
  native_nvram_disabled?: boolean | null;
}

export type NativeNvramSettingState =
  | { kind: "on" }
  | { kind: "off-retained" }
  | { kind: "off-new" }
  | { kind: "unavailable"; reason: string };

/** The Settings switch's state for one Mac (mirrors vm.rs native_nvram_status). */
export function nativeNvramSettingState(vm: NativeNvramProfile): NativeNvramSettingState {
  if (vm.native_nvram_device) return vm.native_nvram_disabled ? { kind: "off-retained" } : { kind: "on" };
  if (vm.machine_target !== "newworld") return { kind: "unavailable", reason: "It is available only for Mac OS 9.2.2 Macs." };
  if (vm.storage_topology !== "native-separate-v1") return { kind: "unavailable", reason: "It needs a Mac with its own system disk." };
  if (vm.os_target && vm.os_target !== "macos922") return { kind: "unavailable", reason: "It is available only for Mac OS 9.2.2." };
  if ((vm.rom_override && vm.rom_override !== "") || vm.media_rom?.family !== "v02.28") {
    return { kind: "unavailable", reason: "It needs the Mac OS 9.2.2 ROM from the installer or disk, not a custom ROM." };
  }
  return { kind: "off-new" };
}

/** Which confirmation a requested change needs, or null when nothing changes. */
export function nativeNvramConfirmFor(
  state: NativeNvramSettingState,
  requested: "on" | "off",
): (typeof NATIVE_NVRAM_CONFIRM)["onNew" | "onRetained" | "off"] | null {
  if (requested === "on") {
    if (state.kind === "off-new") return NATIVE_NVRAM_CONFIRM.onNew;
    if (state.kind === "off-retained") return NATIVE_NVRAM_CONFIRM.onRetained;
    return null;
  }
  return state.kind === "on" ? NATIVE_NVRAM_CONFIRM.off : null;
}

export function nativeNvramHelp(state: NativeNvramSettingState): string {
  switch (state.kind) {
    case "on": return NATIVE_NVRAM_HELP.on;
    case "off-retained": return NATIVE_NVRAM_HELP.offRetained;
    case "off-new": return NATIVE_NVRAM_HELP.offNew;
    case "unavailable": return `Unavailable. ${state.reason}`;
  }
}


/** Reset replaces only the native device; disk preferences may reapply appearance. */
export const NATIVE_NVRAM_RESET_CONFIRM = {
  title: "Reset This Mac's PRAM?",
  body: "Mac OS goes back to its factory PRAM settings (highlight colour, startup disk, sound and time settings) "
    + "the next time this Mac starts with Remember PRAM settings on. The old settings are archived, not deleted. "
    + "This does not change the Mac's disks or its Remember PRAM settings choice.",
  diskNote: "Mac OS may reapply appearance settings from its own Preferences file on the disk, so the colour may not change.",
  confirmLabel: "Reset PRAM",
  cancelLabel: "Cancel",
} as const;

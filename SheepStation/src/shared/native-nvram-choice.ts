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
 * Every eligible Mac is meant to have it. One without a device and without a recorded Off (a Mac
 * from before this was the default, or an imported one) gets it at its next cold start
 * (core/src/vm/native_nvram_start.rs); `native_nvram_disabled` records the user's Off with or
 * without a device.
 *
 * Eligibility mirrors vm.rs native_nvram_unavailable_reason (the backend re-checks it and
 * returns the same sentences): a New World Mac with its own system disk, Mac OS 9.2.2, and the
 * ROM read from the installer or disk.
 */

export const NATIVE_NVRAM_LABEL = "Remember PRAM settings (recommended)";

/**
 * What Off means, in ordinary words; used wherever a user can choose it. Why each part is true:
 * - Forgotten: without the device Mac OS has no NVRAM service and reads every PRAM byte as zero
 *   (docs/newworld-boot/NVRAM.md).
 * - Clock: it has no clock service either, and only while it sleeps does Mac OS read the clock
 *   itself (same page, measured on the desktop machine type).
 * - OS 9.3: vm/os93.rs require_os93_machine refuses setup without the device.
 */
const OFF_MEANS =
  "Mac OS forgets these settings at every restart, the clock shows 12:00 AM while the Mac sleeps "
  + "(it is right again after waking), and SheepStation OS 9.3 cannot be installed.";

export const NATIVE_NVRAM_NOTE =
  "PRAM is the small memory where Mac OS keeps settings such as the highlight colour, the "
  + "startup disk, sound and the time zone. With this on, the Mac keeps them when you restart or "
  + `shut down, like a real Mac. With this off, ${OFF_MEANS} `
  + "You can change this later in Mac Settings -> PRAM.";

export const NATIVE_NVRAM_SETTING_LABEL = "Remember PRAM settings";

export const NATIVE_NVRAM_HELP = {
  on: "On: this Mac keeps PRAM settings (highlight colour, startup disk, sound and time zone) "
    + "when you restart or shut down, like a real Mac.",
  onNextStart: "On from the next start: this Mac then gets its own PRAM and keeps settings such as "
    + "the highlight colour, startup disk, sound and time zone when you restart or shut down. "
    + "Mac OS starts from its factory settings, so you may need to set them again once.",
  offRetained: "Off: Mac OS keeps settings such as the highlight colour, startup disk, sound and time "
    + `zone in PRAM. While this is off, ${OFF_MEANS} `
    + "The settings this Mac saved while it was on are kept, and come back if you turn it on again.",
  offNew: "Off: Mac OS keeps settings such as the highlight colour, startup disk, sound and time "
    + `zone in PRAM. While this is off, ${OFF_MEANS} `
    + "Turning it on gives this Mac its own PRAM, starting from Mac OS's factory settings.",
} as const;

/** Confirmation copy for each Settings change. Exported so tests pin the wording. */
export const NATIVE_NVRAM_CONFIRM = {
  onNew: {
    title: "Turn On Remember PRAM Settings?",
    body: "This Mac gets its own PRAM, like a real Mac. Mac OS starts from its factory PRAM settings, "
      + "so you may need to set the highlight colour, startup disk, sound and time zone again once. "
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
    body: "Mac OS keeps settings such as the highlight colour, startup disk, sound and time zone in PRAM. "
      + `While this is off, ${OFF_MEANS} `
      + "This Mac's saved PRAM settings are kept and come back if you turn this on again. Until then, "
      + "a suspended state or snapshot saved while it was on cannot be opened.",
    confirmLabel: "Turn Off",
  },
  offBeforeFirst: {
    title: "Leave Remember PRAM Settings Off?",
    body: "Mac OS keeps settings such as the highlight colour, startup disk, sound and time zone in PRAM. "
      + `While this is off, ${OFF_MEANS} `
      + "SheepStation won't turn it on by itself. You can turn it on here at any time.",
    confirmLabel: "Leave Off",
  },
  cancelLabel: "Cancel",
} as const;

/** #2681 decision (a): restoring a disk backup leaves the Mac's PRAM store as it is. */
export const NATIVE_NVRAM_RESTORE_NOTE = "Restoring the disk doesn't change this Mac's PRAM settings.";

/** What a start did to a Mac that had no device (supervisor.rs report_nvram_at_start). */
export interface NativeNvramAtStart {
  id: string;
  name: string;
  /** Null when the Mac got its device; otherwise why it did not and started as before. */
  error: string | null;
}

/** Told once: the event is sent by the one start that changed something, or could not. */
export function nativeNvramStartNotice(event: NativeNvramAtStart): string {
  return event.error === null
    ? `“${event.name}” now has its own PRAM. Mac OS keeps settings such as the highlight colour, `
      + "startup disk, sound and time zone when you restart or shut down. It starts from its factory "
      + "settings, so you may need to set them again once. To turn this off, shut the Mac down and "
      + "choose Mac Settings -> PRAM."
    : `SheepStation could not turn on Remember PRAM settings for “${event.name}”. `
      + `The Mac starts as before, and the next start tries again. ${event.error}`;
}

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
 * The `nativeNvram` value to send with `create_vm`: the user's choice where it was offered, and
 * null (no choice, the backend decides) where it was not. False is recorded as the user's Off,
 * so it must never stand for "not offered"; nor is a tick left over from before an earlier step
 * changed to an unsupported selection (for example a custom ROM) sent as a yes.
 */
export function nativeNvramRequestValue(facts: NativeNvramWizardFacts, chosen: boolean): boolean | null {
  return nativeNvramOffered(facts) ? chosen === true : null;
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
  | { kind: "on-next-start" }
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
  return vm.native_nvram_disabled ? { kind: "off-new" } : { kind: "on-next-start" };
}

/** Whether the Settings select shows On. */
export function nativeNvramShownOn(state: NativeNvramSettingState): boolean {
  return state.kind === "on" || state.kind === "on-next-start";
}

/** Which confirmation a requested change needs, or null when nothing changes. */
export function nativeNvramConfirmFor(
  state: NativeNvramSettingState,
  requested: "on" | "off",
): (typeof NATIVE_NVRAM_CONFIRM)["onNew" | "onRetained" | "off" | "offBeforeFirst"] | null {
  if (requested === "on") {
    if (state.kind === "off-new") return NATIVE_NVRAM_CONFIRM.onNew;
    if (state.kind === "off-retained") return NATIVE_NVRAM_CONFIRM.onRetained;
    return null;
  }
  if (state.kind === "on-next-start") return NATIVE_NVRAM_CONFIRM.offBeforeFirst;
  return state.kind === "on" ? NATIVE_NVRAM_CONFIRM.off : null;
}

export function nativeNvramHelp(state: NativeNvramSettingState): string {
  switch (state.kind) {
    case "on": return NATIVE_NVRAM_HELP.on;
    case "on-next-start": return NATIVE_NVRAM_HELP.onNextStart;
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

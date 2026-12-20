/**
 * How an absent SheepShaver preference is read.
 *
 * Every function here answers one question: when this VM's prefs file does NOT contain the key,
 * what is the emulator actually going to do? That is the only correct default for the UI to show,
 * and it is not the same answer for every key -- which is exactly why this module exists.
 *
 * WHY IT IS SEPARATE, AND PURE. These rules used to be inline ternaries in the settings renderer.
 * They were guarded by a test that asserted on the *source text* of the file they lived in, so
 * when the renderer was extracted (#814) the test stopped finding its subject and failed in the
 * shape of a stale assertion rather than a caught regression. It sat red while a real one shipped:
 * #855, where Follow Window Size displayed On for Macs the emulator would never follow for. Pure
 * functions with no DOM, no `invoke`, and no module state can be asserted on their behaviour
 * instead -- see pref-policy.test.ts.
 *
 * Callers pass the raw stored string, which is "" when the key is absent (see prefs-cache.getPref).
 * Distinguishing absent from present-and-false is the whole job, so none of these take a boolean.
 */

/**
 * Hardware Cursor: absent means ON for New World, OFF for Old World.
 *
 * Safe to infer, because the absent case is seeded elsewhere: `hardcursor` is written by
 * create_profile AND by normalize_newworld_prefs (vm.rs), so a New World Mac missing the key is a
 * Mac that normalization will give the key to. The Old World default keeps the software cursor --
 * that default was established on a 9.2.2 guest and there is no evidence for it elsewhere.
 */
export function hardwareCursorOn(storedHardcursor: string, isNewWorld: boolean): boolean {
  return storedHardcursor ? storedHardcursor === "true" : isNewWorld;
}

/**
 * Follow Window Size: absent means OFF -- always, and independently of the mode list.
 *
 * NOT safe to infer, and the asymmetry with hardwareCursorOn is the point. `dynamic_resize` is
 * deliberately absent from NEWWORLD_USER_PREF_DEFAULTS and is never seeded by
 * normalize_newworld_prefs, while prefs_items.cpp defaults it to false and
 * VideoRequestDynamicMode() drops every request when it is off ("resize following disabled" in
 * the RPC log). So the set of Macs an absent-key fallback would apply to is *exactly* the set the
 * emulator will not follow for: any inference here reports a policy that is not in use. Reading a
 * full `video_mode_list` as On is the specific version of that mistake which shipped in #828 and
 * was fixed in #855 -- the same commit had already reverted it for Available Resolutions.
 *
 * Creation writes the key explicitly, so Macs made from now on still show and get On.
 */
export function followWindowSizeOn(storedDynamicResize: string): boolean {
  return storedDynamicResize === "true";
}

/** Available Resolutions: absent means the legacy list, matching PrefsAddString("video_mode_list", "legacy"). */
export function videoModeListIsFull(storedVideoModeList: string): boolean {
  return storedVideoModeList === "full";
}

/** Available Resolutions policy: "full" | "authentic" | "legacy". Absent means legacy. */
export function videoModeListPolicy(storedVideoModeList: string): "full" | "authentic" | "legacy" {
  if (storedVideoModeList === "full") return "full";
  if (storedVideoModeList === "authentic") return "authentic";
  return "legacy";
}

export type GraphicsAdapterChoice = "default" | "rage128" | "r100" | "sheepstation";

export interface GraphicsAdapterDisplayPolicy {
  /** The startup `screen` preference configures this adapter. */
  managesStartupResolution: boolean;
  /** The generated driver's `video_mode_list` preference configures this adapter. */
  managesAvailableResolutions: boolean;
  /** A settled host-window drag may ask the guest to switch modes. */
  followsHostWindow: boolean;
}

/**
 * Which display controls actually belong to the selected adapter.
 *
 * Both Standard Display ("default") and SheepStation Display ("sheepstation") run on the native
 * PCI framebuffer and consume SheepShaver's startup `screen` and `video_mode_list` VMode IDs.
 * The ATI NDRVs instead own their mode and timing IDs: Rage128Ps follows the window using its
 * live, validated catalogue while its startup and available modes belong to Mac OS Monitors.
 * R100 remains bounded to 640x480; sharing ATI identity does not establish support for the Ps
 * mode-switch contract.
 */
export function graphicsAdapterDisplayPolicy(
  adapter: GraphicsAdapterChoice,
): GraphicsAdapterDisplayPolicy {
  if (adapter === "default" || adapter === "sheepstation") {
    return {
      managesStartupResolution: true,
      managesAvailableResolutions: true,
      followsHostWindow: true,
    };
  }
  return {
    managesStartupResolution: false,
    managesAvailableResolutions: false,
    followsHostWindow: adapter === "rage128",
  };
}

export interface ConsoleFollowInput {
  /** Whether the prefs cache currently holds THIS Mac's prefs. */
  prefsLoadedForThisVm: boolean;
  /** Resolved graphics adapter when available; optional so legacy boolean callers continue to work. */
  adapter?: GraphicsAdapterChoice;
  /** Whether a native ATI adapter owns the visible framebuffer for this Mac. */
  atiGraphics: boolean;
  /** The experimental R100 path has no qualified host resize contract. */
  r100Graphics?: boolean;
  /** Raw stored `dynamic_resize` value; "" when absent. */
  storedDynamicResize: string;
}

/**
 * Whether the Console may ask the guest to change resolution when a window drag settles.
 *
 * The two gates in front of the preference are not preferences themselves:
 *  - Prefs not loaded for this Mac: fail safe to local scaling. Assuming the emulator default here
 *    can resize the guest from an unrelated or stale view.
 *  - R100 remains fixed. Standard Display, SheepStation Display, and Rage128Ps support window
 *    following when `dynamic_resize` is explicitly enabled.
 */
export function consoleShouldFollowGuestSize(input: ConsoleFollowInput): boolean {
  if (!input.prefsLoadedForThisVm) return false;
  if (input.adapter === "r100" || input.r100Graphics) return false;
  return followWindowSizeOn(input.storedDynamicResize);
}

/**
 * Whether the Console should fit its window to the guest framebuffer (#2660).
 *
 * This is the other half of the old single "follow" switch, split out because the two halves have
 * different risks. Only qualified Ps can request native ATI modes (see above). Fitting the
 * window to the framebuffer only resizes the host window: since #2660 the emulator's ATI surface,
 * and therefore the VNC framebuffer, follows the guest's own mode 1:1, so a window fitted to it shows
 * guest pixels without a second resample. With ATI that is safe whatever the preference says.
 */
export function consoleFitsWindowToFramebuffer(input: ConsoleFollowInput): boolean {
  const usesNativeAti = input.adapter
    ? input.adapter === "rage128" || input.adapter === "r100"
    : input.atiGraphics || Boolean(input.r100Graphics);
  if (usesNativeAti) return true;
  return consoleShouldFollowGuestSize(input);
}

export interface FramebufferFitInput {
  /** consoleShouldFollowGuestSize for this VM: the guest mode follows the window. */
  followsGuestSize: boolean;
  /** Last framebuffer size this Console saw for the VM ("WxH"), or undefined for the first. */
  previousSize: string | undefined;
  /** The framebuffer size just observed ("WxH"). */
  size: string;
}

/**
 * Whether one observed framebuffer size should snap the window to it.
 *
 * Follow mode keeps its established behaviour: every observation fits, including the first.
 * ATI-only fitting reacts to a *change* the guest made (Monitors, a game switching modes), not to
 * the first frame after a Console opens, so reopening a Console keeps the frame the user left it in.
 * A boot that starts at the prefs size and is then switched by the ATI driver counts as a change.
 */
export function consoleShouldFitOnFramebufferSize(input: FramebufferFitInput): boolean {
  if (input.followsGuestSize) return true;
  return input.previousSize !== undefined && input.previousSize !== input.size;
}

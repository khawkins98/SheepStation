/**
 * Allowlists and validation for in-guest SheepStation Settings events (Issue #35).
 *
 * Defense-in-depth mirror of the C++ allowlist (`guest_settings_bridge.cpp`) and
 * Rust allowlist (`guest_settings.rs`). Never accepts arbitrary URLs, host file
 * paths, VM IDs, or non-allowlisted settings sections / restart-only keys.
 */

export const GUEST_SETTINGS_ALLOWED_SECTIONS = [
  "general",
  "display",
  "input",
  "network",
  "sound",
  "shared-folder",
  "memory",
  "system-disk",
  "work-disk",
  "optical",
] as const;

export type GuestSettingsSection = (typeof GUEST_SETTINGS_ALLOWED_SECTIONS)[number];

export const GUEST_SETTINGS_ALLOWED_TOGGLES = [
  "audio_mute",
  "resolution_lock",
  "printer_open_preview",
] as const;

export type GuestSettingsToggleKey = (typeof GUEST_SETTINGS_ALLOWED_TOGGLES)[number];

const SECTION_SET: ReadonlySet<string> = new Set(GUEST_SETTINGS_ALLOWED_SECTIONS);
const TOGGLE_SET: ReadonlySet<string> = new Set(GUEST_SETTINGS_ALLOWED_TOGGLES);

export type ParsedGuestSettingsAction =
  | { kind: "open_section"; section: GuestSettingsSection }
  | { kind: "set_toggle"; toggle: GuestSettingsToggleKey; value: boolean };

export function parseGuestSettingsAction(event: {
  kind: unknown;
  target: unknown;
  value?: unknown;
}): ParsedGuestSettingsAction | null {
  if (typeof event.kind !== "string" || typeof event.target !== "string") {
    return null;
  }
  if (event.kind === "open_section") {
    if (!SECTION_SET.has(event.target)) return null;
    return {
      kind: "open_section",
      section: event.target as GuestSettingsSection,
    };
  }
  if (event.kind === "set_toggle") {
    if (!TOGGLE_SET.has(event.target) || typeof event.value !== "boolean") {
      return null;
    }
    return {
      kind: "set_toggle",
      toggle: event.target as GuestSettingsToggleKey,
      value: event.value,
    };
  }
  return null;
}

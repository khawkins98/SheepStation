import { describe, expect, it } from "vitest";
import {
  GUEST_SETTINGS_ALLOWED_SECTIONS,
  GUEST_SETTINGS_ALLOWED_TOGGLES,
  parseGuestSettingsAction,
} from "./guest-settings.ts";

describe("guest settings allowlist parser (Issue #35)", () => {
  it("accepts all 10 allowlisted Mac Settings section IDs", () => {
    for (const section of GUEST_SETTINGS_ALLOWED_SECTIONS) {
      expect(parseGuestSettingsAction({ kind: "open_section", target: section })).toEqual({
        kind: "open_section",
        section,
      });
    }
  });

  it("rejects non-allowlisted section IDs, URLs, paths, and developer-only sections", () => {
    for (const bad of [
      "printer",
      "debug",
      "advanced",
      "compatibility",
      "../network",
      "https://example.com",
      "/etc/passwd",
      "NETWORK",
      "",
    ]) {
      expect(parseGuestSettingsAction({ kind: "open_section", target: bad })).toBeNull();
    }
  });

  it("accepts only the 3 host-parity live toggles with boolean values", () => {
    for (const toggle of GUEST_SETTINGS_ALLOWED_TOGGLES) {
      expect(parseGuestSettingsAction({ kind: "set_toggle", target: toggle, value: true })).toEqual({
        kind: "set_toggle",
        toggle,
        value: true,
      });
      expect(parseGuestSettingsAction({ kind: "set_toggle", target: toggle, value: false })).toEqual({
        kind: "set_toggle",
        toggle,
        value: false,
      });
      expect(parseGuestSettingsAction({ kind: "set_toggle", target: toggle })).toBeNull();
      expect(parseGuestSettingsAction({ kind: "set_toggle", target: toggle, value: "true" })).toBeNull();
    }
  });

  it("rejects restart-only settings and menu_action smuggling", () => {
    for (const bad of ["noclipboard", "mousegrabscale", "mouseedgerelease", "dynamic_resize", "printer"]) {
      expect(parseGuestSettingsAction({ kind: "set_toggle", target: bad, value: true })).toBeNull();
    }
    expect(parseGuestSettingsAction({ kind: "menu_action", target: "mac.forcestop" })).toBeNull();
  });
});

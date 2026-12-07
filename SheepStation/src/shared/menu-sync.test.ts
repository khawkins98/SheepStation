import { describe, expect, it } from "vitest";
import { shouldResendMenuState } from "./menu-sync.ts";

describe("menu state resend", () => {
  it("stays quiet when nothing changed and focus did not move", () => {
    expect(shouldResendMenuState("a", "a", false)).toBe(false);
  });

  it("speaks when this window's own state changed", () => {
    expect(shouldResendMenuState("b", "a", false)).toBe(true);
  });

  /**
   * The case the dedup got wrong. Another window has spoken since, so the native menu no
   * longer shows what this window's key says it shows -- and an unchanged key is exactly
   * when the old code stayed silent.
   */
  it("speaks on regaining focus even when its own state is unchanged", () => {
    expect(shouldResendMenuState("a", "a", true)).toBe(true);
  });

  it("speaks on regaining focus when the state also changed", () => {
    expect(shouldResendMenuState("b", "a", true)).toBe(true);
  });
});

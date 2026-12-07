import { describe, expect, it } from "vitest";
import { lockButtonTitle } from "./console-pointer-lock.ts";

describe("SDL3 pointer capture copy", () => {
  it("includes configured release chord guidance without HTML5 Esc instructions", () => {
    const unlockedTitle = lockButtonTitle(false, "1");
    expect(unlockedTitle).toContain("Click inside display to capture pointer");
    expect(unlockedTitle).toContain("Ctrl+F5");
    expect(unlockedTitle).not.toContain("Esc");

    const lockedTitle = lockButtonTitle(true, "2");
    expect(lockedTitle).toContain("Input captured");
    expect(lockedTitle).toContain("Opt+F5");
    expect(lockedTitle).not.toContain("Esc");
  });
});

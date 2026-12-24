import { describe, expect, it } from "vitest";
import { wizardValidationIsStale, type WizardValidationKey } from "./validation-staleness.ts";

const asked: WizardValidationKey = {
  machineTarget: "newworld",
  targetDiskMode: "create",
  path: "/media/os922.iso",
  romOverride: null,
};

describe("wizardValidationIsStale", () => {
  it("accepts a result for the question still on screen", () => {
    expect(wizardValidationIsStale(asked, { ...asked })).toBe(false);
  });

  it("drops a result when the setup method changed but the path did not", () => {
    // Regression: the installer check finishing after a switch to "existing system disk"
    // enabled Continue with no system disk chosen.
    expect(wizardValidationIsStale(asked, { ...asked, targetDiskMode: "existing" })).toBe(true);
  });

  it("drops a result when the path, ROM override or machine changed", () => {
    expect(wizardValidationIsStale(asked, { ...asked, path: "/media/other.iso" })).toBe(true);
    expect(wizardValidationIsStale(asked, { ...asked, romOverride: "/roms/a.rom" })).toBe(true);
    expect(wizardValidationIsStale(asked, { ...asked, machineTarget: "oldworld" })).toBe(true);
  });
});

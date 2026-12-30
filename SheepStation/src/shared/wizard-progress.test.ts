import { describe, expect, it } from "vitest";
import {
  DEFAULT_WIZARD_CAPABILITY,
  DEFAULT_WIZARD_TARGET,
  isWizardExperienceReselect,
  isWizardTargetReselect,
  wizardHasProgress,
} from "./wizard-progress.ts";

const untouched = {
  machineTarget: DEFAULT_WIZARD_TARGET as string,
  machineCapability: DEFAULT_WIZARD_CAPABILITY,
  romPath: "",
  romOverride: false,
  diskPath: "",
  cdPath: "",
  targetDiskPath: "",
};

describe("wizard default target (#2530, #360)", () => {
  it("preselects SheepStation OS 9.3 (New World enhanced)", () => {
    expect(DEFAULT_WIZARD_TARGET).toBe("newworld");
    expect(DEFAULT_WIZARD_CAPABILITY).toBe("enhanced");
  });
});

describe("wizardHasProgress", () => {
  it("treats a freshly opened wizard as untouched", () => {
    expect(wizardHasProgress(0, untouched)).toBe(false);
  });

  it("does not count the ROM path the 9.2.2 support check fills in", () => {
    expect(wizardHasProgress(0, { ...untouched, romPath: "/roms/Mac OS ROM 9.2.2.rom" })).toBe(false);
  });

  it("counts a step advance", () => {
    expect(wizardHasProgress(1, untouched)).toBe(true);
    expect(wizardHasProgress(2, untouched)).toBe(true);
  });

  it("counts a ROM the user picked", () => {
    expect(wizardHasProgress(0, { ...untouched, romPath: "/r.rom", romOverride: true })).toBe(true);
    expect(wizardHasProgress(0, { ...untouched, machineTarget: "oldworld", romPath: "/r.rom" })).toBe(true);
  });

  it("counts any file the user picked", () => {
    expect(wizardHasProgress(0, { ...untouched, diskPath: "/a.iso" })).toBe(true);
    expect(wizardHasProgress(0, { ...untouched, cdPath: "/b.iso" })).toBe(true);
    expect(wizardHasProgress(0, { ...untouched, targetDiskPath: "/c.dsk" })).toBe(true);
  });

  it("treats choosing Old World or switching experience tier on step 0 as untouched", () => {
    expect(wizardHasProgress(0, { ...untouched, machineCapability: "faithful" })).toBe(false);
    expect(wizardHasProgress(0, { ...untouched, machineTarget: "oldworld", machineCapability: "faithful" })).toBe(false);
  });
});

describe("isWizardExperienceReselect", () => {
  it("treats switching between enhanced and faithful on New World as a distinct change", () => {
    expect(isWizardExperienceReselect("newworld", "enhanced", true, "newworld", "enhanced")).toBe(true);
    expect(isWizardExperienceReselect("newworld", "enhanced", true, "newworld", "faithful")).toBe(false);
    expect(isWizardExperienceReselect("newworld", "faithful", true, "newworld", "enhanced")).toBe(false);
    expect(isWizardExperienceReselect("newworld", "enhanced", false, "newworld", "enhanced")).toBe(false);
  });
});

describe("isWizardTargetReselect", () => {
  it("ignores re-choosing the selected card while the check runs or after it passed", () => {
    expect(isWizardTargetReselect("newworld", null, "newworld")).toBe(true);
    expect(isWizardTargetReselect("newworld", true, "newworld")).toBe(true);
    expect(isWizardTargetReselect("oldworld", true, "oldworld")).toBe(true);
  });

  it("lets re-choosing retry a failed check", () => {
    expect(isWizardTargetReselect("newworld", false, "newworld")).toBe(false);
  });

  it("acts on a switch between targets", () => {
    expect(isWizardTargetReselect("newworld", true, "oldworld")).toBe(false);
    expect(isWizardTargetReselect("oldworld", true, "newworld")).toBe(false);
    expect(isWizardTargetReselect("", null, "newworld")).toBe(false);
  });
});

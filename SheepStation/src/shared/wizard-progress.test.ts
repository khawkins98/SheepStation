import { describe, expect, it } from "vitest";
import { DEFAULT_WIZARD_TARGET, isWizardTargetReselect, wizardHasProgress } from "./wizard-progress.ts";

const untouched = {
  machineTarget: DEFAULT_WIZARD_TARGET as string,
  romPath: "",
  romOverride: false,
  diskPath: "",
  cdPath: "",
  targetDiskPath: "",
};

describe("wizard default target (#2530)", () => {
  it("preselects Mac OS 9.2.2 (New World)", () => {
    expect(DEFAULT_WIZARD_TARGET).toBe("newworld");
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

  it("treats choosing Old World with no ROM yet as untouched, as before", () => {
    expect(wizardHasProgress(0, { ...untouched, machineTarget: "oldworld" })).toBe(false);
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

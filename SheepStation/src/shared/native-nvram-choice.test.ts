import { describe, expect, it } from "vitest";
import {
  NATIVE_NVRAM_CONFIRM,
  NATIVE_NVRAM_HELP,
  NATIVE_NVRAM_RESTORE_NOTE,
  nativeNvramConfirmFor,
  nativeNvramHelp,
  nativeNvramOffered,
  nativeNvramRequestValue,
  nativeNvramSettingState,
  nativeNvramUnavailableReason,
  type NativeNvramProfile,
  type NativeNvramWizardFacts,
} from "./native-nvram-choice";

const fresh: NativeNvramWizardFacts = {
  machineTarget: "newworld",
  osTarget: "macos922",
  romOverride: false,
  targetDiskMode: "create",
};

const legacy922: NativeNvramProfile = {
  machine_target: "newworld",
  storage_topology: "native-separate-v1",
  os_target: "macos922",
  media_rom: { family: "v02.28" },
};

describe("Remember PRAM settings in the wizard (#2681)", () => {
  it("is offered for a new 9.2.2 Mac with its own system disk, created or imported", () => {
    expect(nativeNvramOffered(fresh)).toBe(true);
    expect(nativeNvramOffered({ ...fresh, targetDiskMode: "existing" })).toBe(true);
    expect(nativeNvramOffered({ ...fresh, osTarget: "" })).toBe(true);
  });

  it("names why it is unavailable, in the backend's words", () => {
    expect(nativeNvramUnavailableReason({ ...fresh, machineTarget: "oldworld" })).toMatch(/only for Mac OS 9.2.2 Macs/);
    expect(nativeNvramUnavailableReason({ ...fresh, targetDiskMode: "none" })).toMatch(/own system disk/);
    expect(nativeNvramUnavailableReason({ ...fresh, osTarget: "macos921" })).toMatch(/only for Mac OS 9.2.2\./);
    expect(nativeNvramUnavailableReason({ ...fresh, romOverride: true })).toMatch(/not a custom ROM/);
    expect(nativeNvramUnavailableReason(fresh)).toBeNull();
  });

  it("sends true only for a tick on an offered selection, never a stale one", () => {
    expect(nativeNvramRequestValue(fresh, true)).toBe(true);
    expect(nativeNvramRequestValue(fresh, false)).toBe(false);
    expect(nativeNvramRequestValue({ ...fresh, romOverride: true }, true)).toBe(false);
    expect(nativeNvramRequestValue({ ...fresh, osTarget: "macos921" }, true)).toBe(false);
  });
});

describe("Remember PRAM settings in Configure (#2681)", () => {
  it("derives every state from the manifest fields", () => {
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_device: "a".repeat(32) })).toEqual({ kind: "on" });
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_device: "a".repeat(32), native_nvram_disabled: true }))
      .toEqual({ kind: "off-retained" });
    expect(nativeNvramSettingState(legacy922)).toEqual({ kind: "off-new" });
    expect(nativeNvramSettingState({ ...legacy922, rom_override: "/x.rom" }).kind).toBe("unavailable");
    expect(nativeNvramSettingState({ ...legacy922, media_rom: { family: "v02.27" } }).kind).toBe("unavailable");
    expect(nativeNvramSettingState({ ...legacy922, storage_topology: "legacy-combined-v1" }).kind).toBe("unavailable");
    expect(nativeNvramSettingState({ ...legacy922, os_target: "macos921" }).kind).toBe("unavailable");
    expect(nativeNvramSettingState({ ...legacy922, machine_target: "oldworld" }).kind).toBe("unavailable");
    // A retained device wins over eligibility: it can always be switched On/Off.
    expect(nativeNvramSettingState({ ...legacy922, rom_override: "/x.rom", native_nvram_device: "b".repeat(32) }))
      .toEqual({ kind: "on" });
  });

  it("asks with the right consequence for each change, and not at all for no change", () => {
    expect(nativeNvramConfirmFor({ kind: "off-new" }, "on")).toBe(NATIVE_NVRAM_CONFIRM.onNew);
    expect(nativeNvramConfirmFor({ kind: "off-retained" }, "on")).toBe(NATIVE_NVRAM_CONFIRM.onRetained);
    expect(nativeNvramConfirmFor({ kind: "on" }, "off")).toBe(NATIVE_NVRAM_CONFIRM.off);
    expect(nativeNvramConfirmFor({ kind: "on" }, "on")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "off-retained" }, "off")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "unavailable", reason: "x" }, "on")).toBeNull();
    expect(NATIVE_NVRAM_CONFIRM.off.body).toMatch(/saved PRAM settings are kept/);
    expect(NATIVE_NVRAM_CONFIRM.onNew.body).toMatch(/won't carry over/);
    expect(NATIVE_NVRAM_CONFIRM.onRetained.body).toMatch(/won't carry over/);
  });

  it("tells a restoring user that PRAM is left as it is", () => {
    expect(NATIVE_NVRAM_RESTORE_NOTE).toBe("Restoring the disk doesn't change this Mac's PRAM settings.");
  });

  it("explains the current state", () => {
    expect(nativeNvramHelp({ kind: "on" })).toBe(NATIVE_NVRAM_HELP.on);
    expect(nativeNvramHelp({ kind: "off-retained" })).toBe(NATIVE_NVRAM_HELP.offRetained);
    expect(nativeNvramHelp({ kind: "unavailable", reason: "It needs a Mac with its own system disk." }))
      .toBe("Unavailable. It needs a Mac with its own system disk.");
  });
});


describe("Reset PRAM confirmation", () => {
  it("explains the archive, factory settings, unchanged disk and appearance limit", async () => {
    const { NATIVE_NVRAM_RESET_CONFIRM: copy } = await import("./native-nvram-choice.ts");
    expect(copy.body).toContain("archived, not deleted");
    expect(copy.body).toContain("factory PRAM settings");
    expect(copy.body).toContain("Remember PRAM settings on");
    expect(copy.diskNote).toContain("colour may not change");
  });
});

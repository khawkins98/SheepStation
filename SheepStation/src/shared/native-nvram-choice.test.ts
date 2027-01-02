import { describe, expect, it } from "vitest";
import {
  NATIVE_NVRAM_CONFIRM,
  NATIVE_NVRAM_HELP,
  NATIVE_NVRAM_NOTE,
  NATIVE_NVRAM_RESTORE_NOTE,
  nativeNvramConfirmFor,
  nativeNvramHelp,
  nativeNvramOffered,
  nativeNvramRequestValue,
  nativeNvramSettingState,
  nativeNvramShown,
  nativeNvramStartNotice,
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

  it("sends the user's choice only where it was offered", () => {
    expect(nativeNvramRequestValue(fresh, true)).toBe(true);
    expect(nativeNvramRequestValue(fresh, false)).toBe(false);
    // The backend records false as the user's Off, so "not offered" must not be sent as one.
    for (const ticked of [true, false]) {
      expect(nativeNvramRequestValue({ ...fresh, romOverride: true }, ticked)).toBeNull();
      expect(nativeNvramRequestValue({ ...fresh, osTarget: "macos921" }, ticked)).toBeNull();
    }
  });
});

describe("Remember PRAM settings in Configure (#2681)", () => {
  it("derives every state from the manifest fields", () => {
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_device: "a".repeat(32) })).toEqual({ kind: "on" });
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_device: "a".repeat(32), native_nvram_disabled: true }))
      .toEqual({ kind: "off-retained" });
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_device: "a".repeat(32), system_architecture: "newclassic" }))
      .toEqual({ kind: "on-kept-for-coherent" });
    expect(nativeNvramSettingState(legacy922)).toEqual({ kind: "on-next-start" });
    expect(nativeNvramSettingState({ ...legacy922, native_nvram_disabled: true })).toEqual({ kind: "off-new" });
    // The two Macs that no start of their own gives a device (native_nvram_start.rs native_nvram_due).
    expect(nativeNvramSettingState({ ...legacy922, disposable: true })).toEqual({ kind: "off-new" });
    expect(nativeNvramSettingState({ ...legacy922, system_architecture: "newclassic" })).toEqual({ kind: "on-in-coherent" });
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
    // It has saved settings, so its question is the one that says they are kept.
    expect(nativeNvramConfirmFor({ kind: "on-kept-for-coherent" }, "off")).toBe(NATIVE_NVRAM_CONFIRM.off);
    expect(nativeNvramConfirmFor({ kind: "on-kept-for-coherent" }, "on")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "on-next-start" }, "off")).toBe(NATIVE_NVRAM_CONFIRM.offBeforeFirst);
    expect(nativeNvramConfirmFor({ kind: "on-next-start" }, "on")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "on-in-coherent" }, "off")).toBe(NATIVE_NVRAM_CONFIRM.offBeforeFirst);
    expect(nativeNvramConfirmFor({ kind: "on-in-coherent" }, "on")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "off-new" }, "off")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "on" }, "on")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "off-retained" }, "off")).toBeNull();
    expect(nativeNvramConfirmFor({ kind: "unavailable", reason: "x" }, "on")).toBeNull();
    // The select says On before this question, so the answer turns it off; it does not "leave" it off.
    expect(NATIVE_NVRAM_CONFIRM.offBeforeFirst.title).toBe(NATIVE_NVRAM_CONFIRM.off.title);
    expect(NATIVE_NVRAM_CONFIRM.offBeforeFirst.confirmLabel).toBe("Turn Off");
    expect(NATIVE_NVRAM_CONFIRM.off.body).toMatch(/saved PRAM settings are kept/);
    expect(NATIVE_NVRAM_CONFIRM.onNew.body).toMatch(/won't carry over/);
    expect(NATIVE_NVRAM_CONFIRM.onRetained.body).toMatch(/won't carry over/);
  });

  it("tells a restoring user that PRAM is left as it is", () => {
    expect(NATIVE_NVRAM_RESTORE_NOTE).toBe("Restoring the disk doesn't change this Mac's PRAM settings.");
  });

  it("says what Off means wherever Off can be chosen", () => {
    for (const text of [
      NATIVE_NVRAM_NOTE,
      NATIVE_NVRAM_HELP.offRetained,
      NATIVE_NVRAM_HELP.offNew,
      NATIVE_NVRAM_CONFIRM.off.body,
      NATIVE_NVRAM_CONFIRM.offBeforeFirst.body,
    ]) {
      expect(text).toContain("forgets these settings at every restart");
      expect(text).toContain("the clock can show 12:00 AM while the Mac sleeps (it is right again after waking)");
      expect(text).toContain("SheepStation OS 9.3 cannot be installed");
      expect(text).not.toMatch(/—|NVRAM|device/);
    }
    // The engine refuses a state that holds PRAM the Mac has switched off.
    expect(NATIVE_NVRAM_CONFIRM.off.body).toContain("saved while it was on cannot be opened");
  });

  it("shows a Mac that will get it as on, and lets its user say no first", () => {
    const on = (state: Parameters<typeof nativeNvramShown>[0]) => nativeNvramShown(state).on;
    expect([on({ kind: "on" }), on({ kind: "on-next-start" }), on({ kind: "on-in-coherent" })]).toEqual([true, true, true]);
    expect([on({ kind: "off-new" }), on({ kind: "off-retained" }), on({ kind: "unavailable", reason: "x" })])
      .toEqual([false, false, false]);
  });

  it("tells once what a start changed and where to turn it off, or why it could not", () => {
    const done = nativeNvramStartNotice({ id: "a", name: "My Mac", error: null, setup: false });
    expect(done).toContain("“My Mac” now has its own PRAM");
    expect(done).toContain("set them again once");
    expect(done).toContain("shut the Mac down and choose Mac Settings -> PRAM");
    const setup = nativeNvramStartNotice({ id: "a", name: "My Mac", error: null, setup: true });
    expect(setup).toContain("leave it on");
    expect(setup).not.toContain("turn this off");
    const failed = nativeNvramStartNotice({ id: "a", name: "My Mac", error: "The disk is full.", setup: false });
    expect(failed).toContain("The Mac starts as before, and the next start tries again.");
    expect(failed.endsWith("The disk is full.")).toBe(true);
  });

  it("does not promise a suspended Mac that its next start, which resumes it, changes this", () => {
    expect(NATIVE_NVRAM_HELP.onNextStart).toContain("A suspended Mac first resumes as it was");
  });

  it("explains the current state", () => {
    expect(nativeNvramHelp({ kind: "on-in-coherent" })).toBe(NATIVE_NVRAM_HELP.onInCoherent);
    expect(nativeNvramHelp({ kind: "on-kept-for-coherent" })).toBe(NATIVE_NVRAM_HELP.onKeptForCoherent);
    expect(nativeNvramHelp({ kind: "on-next-start" })).toBe(NATIVE_NVRAM_HELP.onNextStart);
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

import { describe, expect, it } from "vitest";
import {
  explainedErrorText,
  explainImportSettingsError,
  explainMediaError,
  explainStartError,
  startErrorBanner,
  startErrorDialog,
} from "./action-errors.ts";

describe("explainStartError (#2574)", () => {
  // Each string below is one the backend produces today; the source is cited in action-errors.ts.
  const cases: Array<[string, RegExp, RegExp]> = [
    ["Another storage transition is active or ownership cannot be validated: Resource temporarily unavailable (os error 35)", /could not reserve/, /Wait for disk operations.*earlier run of this Mac.*Retry Start/],
    ["SheepShaver binary does not exist: /x/SheepShaver", /cannot find the SheepShaver emulator engine/, /Choose SheepShaver….*SheepStation → Settings…/],
    ["'mac-1' is already running", /already running/, /Open Mac/],
    ["Cannot start: disk 'system.dsk' is in use by 'Other Mac'", /“Other Mac”, is using this Mac's disk “system.dsk”/, /Shut down “Other Mac”/],
    ["This New World Mac is missing its installer ISO", /installer disc image/, /Locate Installer ISO…/],
    ["System disk is missing: /x/system.dsk", /system disk file is missing/, /Mac Settings → Storage & Recovery/],
    ["This New World Mac has no boot media. Choose a bootable HFS, APM, or Mac OS ISO image.", /no disc or disk/, /Mac Settings → Drive 1 · System Disk/],
    ["Native NewWorld preflight failed:\nNo space left on device", /not enough free space/, /Free up space/],
    ["Failed to launch SheepShaver: Operation not permitted (os error 1)", /did not allow SheepShaver/, /Clear Quarantine/],
    ["Cannot read prefs: No such file or directory (os error 2)", /settings file \(prefs\) is missing or unreadable/, /Open Mac Settings and save/],
  ];

  it.each(cases)("names the cause and a next step for %s", (message, cause, next) => {
    const e = explainStartError(message);
    expect(e.cause).toMatch(cause);
    expect(e.nextStep).toMatch(next);
    expect(e.nextStep).not.toMatch(/Configure|Disks & CDs/);
    expect(e.mechanism).toBe(message);
  });

  it("reuses the Boot Media wording for a recognised media refusal", () => {
    const e = explainStartError("Native NewWorld preflight failed:\nsheep boot: Unsupported or ambiguous NewWorld ROM (MD5 abc)");
    expect(e.cause).toBe("This disc image is not a supported Mac OS 9.2.2 installer.");
  });

  // describeMediaRefusal's fallback talks about installing Mac OS; wrong for an installed Mac.
  it("does not use the media fallback for an unrecognised preflight failure", () => {
    const e = explainStartError("Native NewWorld preflight failed:\nsomething new");
    expect(e.cause).toBeNull();
    expect(e.nextStep).toContain("Try starting it again");
  });

  it("keeps an unrecognised error whole, with a generic next step", () => {
    const e = explainStartError(new Error("Injected asynchronous launch failure (UI acceptance)"));
    expect(e.cause).toBeNull();
    expect(e.mechanism).toBe("Error: Injected asynchronous launch failure (UI acceptance)");
    expect(e.nextStep).toMatch(/Try starting it again/);
    expect(e.nextStep).toContain("Mac Settings → Drive 1 · System Disk");
    expect(e.nextStep).not.toMatch(/Configure|Disks & CDs/);
  });

  it("never leaves the mechanism empty", () => {
    expect(explainStartError("").mechanism).toBe("No detail was reported.");
    expect(explainStartError(undefined).mechanism).toBe("No detail was reported.");
  });
});

describe("start error banner and dialog", () => {
  const known = explainStartError("'mac-1' is already running");
  const unknown = explainStartError("Injected asynchronous launch failure (UI acceptance)");

  // smoke.spec.ts launch-recovery asserts the lead and the backend's words in the banner.
  it("keeps the lead and the exact message in the banner", () => {
    const banner = startErrorBanner("This Mac could not start.", unknown);
    expect(banner.startsWith("This Mac could not start. Try starting it again.")).toBe(true);
    expect(banner).toContain("\n\nInjected asynchronous launch failure (UI acceptance)");
  });

  it("puts the next step in the dialog, and the message only where there is no banner", () => {
    expect(startErrorDialog("Start failed.", known, false)).toBe(
      "Start failed. This Mac is already running. Choose Open Mac in the Library to bring its window forward.",
    );
    expect(startErrorDialog("Start failed.", known, true)).toContain("\n\n'mac-1' is already running");
  });
});

describe("explainImportSettingsError (#2574)", () => {
  it("says which file Import… expects when the file is not readable settings", () => {
    const e = explainImportSettingsError("Cannot read prefs: stream did not contain valid UTF-8");
    expect(e.cause).toContain("could not read that file as SheepShaver settings");
    expect(e.nextStep).toContain(".sheepshaver_prefs");
    expect(e.nextStep).toContain("New Mac");
  });

  it("keeps an unrecognised error whole", () => {
    const e = explainImportSettingsError("Failed to create VM directory: Permission denied");
    expect(e.cause).toBeNull();
    expect(explainedErrorText("Import failed.", e)).toBe(
      "Import failed. Check that the file is a SheepShaver preferences file, then try again.\n\n"
      + "Failed to create VM directory: Permission denied",
    );
  });
});

describe("explainMediaError (#2574)", () => {
  it("uses the Boot Media step's words and keeps the exact refusal", () => {
    const text = explainedErrorText("Media rejected.", explainMediaError("sheep rom-from-media: no blessed System Folder"));
    expect(text.startsWith("Media rejected. This disc image can't start a Mac by itself.")).toBe(true);
    expect(text.endsWith("\n\nno blessed System Folder")).toBe(true);
  });

  it("extracts typed CommandError codes and messages cleanly", () => {
    const structured = explainStartError({
      code: "emulator_unavailable",
      message: "Configured engine path is missing",
    });
    expect(structured.cause).toMatch(/cannot find the SheepShaver emulator engine/);
    expect(structured.mechanism).toBe("Configured engine path is missing");
  });
});

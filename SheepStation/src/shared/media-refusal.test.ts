import { describe, expect, it } from "vitest";
import { describeMediaRefusal, importRefusal } from "./media-refusal";

// Each fixture is a message the backend actually produces today: rom-from-media output measured
// 2026-10-19 against a Mac OS 8.6 CD, a 9.1 CD, a 9.0.4 CD, a game CD and a zero-filled file, and
// the capacity strings from core/src/vm.rs.
const WRONG_ROM =
  "sheep rom-from-media: Unsupported or ambiguous NewWorld ROM (MD5 1bf445c27513dba473cca51219184b07). "
  + "Use Mac OS 9.2.2 media with its v02.28 ROM, or explicitly supply an admitted v02.24, v02.27 or "
  + "v02.28 ROM. No separately staged ROM was substituted.";
const NOT_BOOTABLE =
  "sheep rom-from-media: The volume has no blessed System Folder; choose bootable NewWorld media.";
const NOT_HFS =
  "sheep rom-from-media: Cannot read the boot media's ROM: not an HFS 'BD' volume at base 0 (signature 0x0000)";
const NO_SPACE =
  "The 4.00 GiB Mac OS system disk can consume its full logical size. SheepStation also reserves "
  + "0.25 GiB for logs and safe completion, but only 1.20 GiB is available. Free space or choose a smaller disk before creating this Mac.";
const STORAGE_PROBE_ERROR =
  "Could not measure available storage for /Users/example/Library/Application Support/SheepStation/VMs: Permission denied (os error 13)";
const ZIP_ARCHIVE =
  "sheep rom-from-media: The selected file is a compressed ZIP archive, not a disk image. "
  + "Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).";
const SEVENZ_ARCHIVE =
  "sheep rom-from-media: The selected file is a compressed 7z archive, not a disk image. "
  + "Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).";
const TAR_ARCHIVE =
  "sheep rom-from-media: The selected file is a tar archive, not a disk image. "
  + "Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).";

describe("describeMediaRefusal", () => {
  it.each([
    "sheep: unusable launch storage: target is not writable: /Imported Ω.dsk (Permission denied)",
    NOT_HFS,
    WRONG_ROM,
    STORAGE_PROBE_ERROR,
  ])("keeps import refusal context and actual detail: %s", (raw) => {
    const r = describeMediaRefusal(raw, "import");
    expect(r.headline).toContain("system disk for import");
    expect(r.guidance).toContain("original file has not been changed");
    expect(r.guidance).not.toContain("install CD");
    expect(r.linkGuide).toBe(false);
    expect(r.mechanism).toBe(describeMediaRefusal(raw).mechanism);
  });
  it("gives copy-capacity guidance for imports", () => {
    const r = describeMediaRefusal(importRefusal({ availableBytes: 4 * 1024 ** 3, worstCaseAdditionalBytes: 9 * 1024 ** 3, safetyHeadroomBytes: 1024 ** 2 }), "import");
    expect(r.headline).toContain("free space to copy");
    expect(r.guidance).toContain("Free up space");
    expect(r.linkGuide).toBe(false);
  });
  it("points an ambiguous system disk to the ROM picker or a single-partition image", () => {
    const raw = "ROM discovery requires one unambiguous Apple_HFS boot partition. Select its partition or explicitly supply a supported ROM.";
    const refusal = describeMediaRefusal(raw, "import");
    expect(refusal.guidance).toContain("one Mac OS partition");
    expect(refusal.guidance).toContain("Advanced: use a different ROM");
    expect(refusal.mechanism).toBe(raw);
  });
  it("explains that a locked system partition needs a different import image", () => {
    const raw = "import source must have an unlocked ATA/APM system partition: /Disk.dsk";
    const refusal = describeMediaRefusal(raw, "import");
    expect(refusal.guidance).toContain("writable Mac OS partition");
    expect(refusal.mechanism).toBe(raw);
  });
  it.each([
    "sheep: timed out resolving profile 'newworld-native-product-v0228' after 60s",
    "sheep: could not resolve profile 'newworld-native-product-v0228': unavailable",
    "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout.",
    "Failed to run native NewWorld preflight: Permission denied",
  ])("does not blame the installer for a launcher failure: %s", (raw) => {
    const r = describeMediaRefusal(raw);
    expect(r.headline).toBe("SheepStation couldn't finish checking launch prerequisites.");
    expect(r.guidance).toContain("Choose it again to retry");
    expect(r.linkGuide).toBe(false);
    expect(r.mechanism).toBe(raw);
  });
  it("names a non-9.2.2 installer in plain words and says what to choose instead", () => {
    const r = describeMediaRefusal(WRONG_ROM);
    expect(r.headline).toBe("This disc image is not a supported Mac OS 9.2.2 installer.");
    expect(r.guidance).toContain("universal Mac OS 9.2.2 install CD image");
    expect(r.guidance).toContain("unrecognized modified build");
    expect(r.linkGuide).toBe(true);
  });

  it("explains an admitted older ROM refused by the ordinary fresh-install flow", () => {
    const r = describeMediaRefusal("Unsupported installer ROM v02.24. Choose the universal Mac OS 9.2.2 installer with its v02.28 ROM.");
    expect(r.headline).toBe("This disc image is not a supported Mac OS 9.2.2 installer.");
    expect(r.linkGuide).toBe(true);
    expect(r.mechanism).toContain("v02.24");
  });

  it("explains a non-bootable disc such as a game CD", () => {
    const r = describeMediaRefusal(NOT_BOOTABLE);
    expect(r.headline).toBe("This disc image can't start a Mac by itself.");
    expect(r.guidance).toContain("once Mac OS is installed");
  });

  it.each([
    ZIP_ARCHIVE,
    SEVENZ_ARCHIVE,
    "sheep rom-from-media: The selected file is a compressed RAR archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
    "sheep rom-from-media: The selected file is a compressed StuffIt archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
    "sheep rom-from-media: The selected file is a compressed StuffIt X archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
    "sheep rom-from-media: The selected file is a compressed gzip archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
    "sheep rom-from-media: The selected file is a compressed bzip2 archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
    "sheep rom-from-media: The selected file is a compressed XZ archive, not a disk image. Extract the archive first and choose the disc image inside (.iso, .toast, .cdr, or .dmg).",
  ])("tells the user to extract a compressed archive and pick the disc image inside: %s", (raw) => {
    const r = describeMediaRefusal(raw);
    expect(r.headline).toBe("This file is a compressed archive, not a disc image.");
    expect(r.guidance).toContain("Extract the archive first");
    expect(r.guidance).toContain(".iso, .toast, .cdr or .dmg");
    expect(r.linkGuide).toBe(true);
    expect(r.mechanism).toBe(raw.replace(/^sheep rom-from-media:\s*/, ""));
  });

  it("tells the user to extract an uncompressed tar archive and pick the disc image inside", () => {
    const r = describeMediaRefusal(TAR_ARCHIVE);
    expect(r.headline).toBe("This file is an archive, not a disc image.");
    expect(r.guidance).toContain("Extract the archive first");
    expect(r.guidance).toContain(".iso, .toast, .cdr or .dmg");
    expect(r.linkGuide).toBe(true);
    expect(r.mechanism).toBe(TAR_ARCHIVE.replace(/^sheep rom-from-media:\s*/, ""));
  });

  it("explains a file that is not a Mac disc image at all", () => {
    const r = describeMediaRefusal(NOT_HFS);
    expect(r.headline).toBe("SheepStation couldn't read this file as a Mac OS install disc.");
    expect(r.guidance).toContain("incomplete download");
  });

  it("turns the capacity refusal into a free-space instruction", () => {
    const r = describeMediaRefusal(NO_SPACE);
    expect(r.headline).toBe("There is not enough free space on this computer for a new Mac.");
    expect(r.linkGuide).toBe(false);
  });

  it("does not blame the installer when checking host free storage fails", () => {
    const r = describeMediaRefusal(STORAGE_PROBE_ERROR);
    expect(r.headline).toBe("SheepStation couldn't check free storage on this Mac.");
    expect(r.guidance).toContain("installer file may be fine");
    expect(r.linkGuide).toBe(false);
    expect(r.mechanism).toBe(STORAGE_PROBE_ERROR);
  });

  it("asks the user to wait out a file that is still changing", () => {
    const r = describeMediaRefusal("sheep rom-from-media: The source media changed during ROM discovery; retry while stopped.");
    expect(r.headline).toBe("The file changed while SheepStation was checking it.");
  });

  // The guarantee that keeps this module honest: plain words are ADDED, the mechanism is never
  // removed or rewritten -- only the CLI's own "sheep <command>:" prefix is stripped.
  it.each([WRONG_ROM, NOT_BOOTABLE, NOT_HFS, NO_SPACE, ZIP_ARCHIVE, SEVENZ_ARCHIVE, TAR_ARCHIVE, "something nobody anticipated"])(
    "keeps the exact backend mechanism for %#",
    (raw) => {
      const r = describeMediaRefusal(raw);
      expect(r.mechanism).toBe(raw.replace(/^sheep rom-from-media:\s*/, ""));
      expect(r.mechanism).not.toMatch(/^sheep /);
    },
  );

  it("still gives an actionable headline for an unrecognised refusal", () => {
    const r = describeMediaRefusal("something nobody anticipated");
    expect(r.headline).toBe("SheepStation can't use this file to install Mac OS 9.2.2.");
    expect(r.guidance).toContain("universal Mac OS 9.2.2 install CD image");
  });

  it("never renders an empty mechanism", () => {
    expect(describeMediaRefusal("").mechanism).toBe("No detail was reported.");
    expect(describeMediaRefusal(undefined).mechanism).toBe("No detail was reported.");
  });
});

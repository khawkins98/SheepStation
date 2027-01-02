import { describe, expect, it } from "vitest";
import {
  usesOs93SetupCd,
  canBeginOs93,
  installedOsLabel,
  libraryRowOsSubtitle,
  os93Installer,
  os93SetupConflict,
  OS93_STEPS,
} from "./os93-setup.ts";
import { osIconFamilyForVm } from "./os-icons.ts";
import { formatSdl3WindowTitle } from "./sdl3-console.ts";
import type { VmProfile, UpgradeDiscStatus } from "./ipc-types.ts";

const wizard = { machineTarget: "newworld", machineCapability: "enhanced", osTarget: "macos922", targetDiskMode: "create", diskPath: "/universal.iso", cdPath: "", nativeNvram: true, ramMb: 256, romOverride: false };
const mac = { machine_target: "newworld", machine_capability: "enhanced", storage_topology: "native-separate-v1" } as VmProfile;
const status = { currentOsVersion: "9.2.2", eligible: true } as UpgradeDiscStatus;

describe("two-disc OS 9.3 setup", () => {
  it("uses the explicit fresh-install ISO", () => {
    expect(os93Installer(wizard)).toBe("/universal.iso");
    expect(os93Installer({ ...wizard, diskPath: "" })).toBeNull();
  });
  it("requires a separately selected CD for imports, never the existing disk", () => {
    expect(os93Installer({ ...wizard, targetDiskMode: "existing", diskPath: "/system.dsk" })).toBeNull();
    expect(os93Installer({ ...wizard, targetDiskMode: "existing", cdPath: "/cd.iso" })).toBe("/cd.iso");
  });
  it.each([ { machineCapability: "faithful" }, { machineTarget: "oldworld" }, { osTarget: "macos921" } ])("does not opt other experiences into setup: %j", (over) => {
    expect(os93Installer({ ...wizard, ...over, cdPath: "/old.iso" })).toBeNull();
  });
  it("requires supported restart settings without silently changing choices", () => {
    expect(os93SetupConflict(wizard)).toBeNull();
    expect(os93SetupConflict({ ...wizard, nativeNvram: false })).toContain("Remember PRAM");
    expect(os93SetupConflict({ ...wizard, romOverride: true })).toContain("v02.28");
    expect(os93SetupConflict({ ...wizard, ramMb: 512 })).toContain("256 MB");
    expect(os93SetupConflict({ ...wizard, machineCapability: "faithful", nativeNvram: false })).toBeNull();
  });
  it("offers eligible enhanced Macs and persists a retry even when incomplete inspection is ineligible", () => {
    expect(canBeginOs93(mac, status)).toBe(true);
    expect(canBeginOs93(mac)).toBe(false);
    for (const phase of ["pending", "checking", "incomplete"] as const) {
      expect(canBeginOs93({ ...mac, os93_setup: phase })).toBe(true);
      expect(canBeginOs93({ ...mac, os93_setup: phase }, { ...status, alreadyUpgraded: true })).toBe(false);
    }
  });
  it.each([{ machine_capability: "faithful" }, { machine_target: "oldworld" }, { disposable: true }, { storage_topology: "legacy" }])("excludes unsuitable targets: %j", (over) => {
    expect(canBeginOs93({ ...mac, ...over } as VmProfile, status)).toBe(false);
  });
  it("explains Quit, skipping Apple installation, guest confirmation, Restart and ejection", () => {
    for (const text of ["Quit", "skip Apple's installer", "Confirm the hard disk", "Restart", "Leave both discs in place", "Setup ejects both discs after the Mac restarts from the hard disk"]) expect(OS93_STEPS).toContain(text);
  });
});


describe("Apple CD setup ownership", () => {
  it.each(["pending", "checking", "incomplete"] as const)("limits %s ownership to installer or checking", (os93_setup) => {
    for (const role of ["installer", "installed", "target-pending", "target-failed"] as const) {
      expect(usesOs93SetupCd({ os93_setup, newworld_boot_role: role })).toBe(role === "installer" || os93_setup === "checking");
    }
  });
  it("does not claim a drive without setup", () => {
    expect(usesOs93SetupCd(undefined)).toBe(false);
    expect(usesOs93SetupCd({ newworld_boot_role: "installer" })).toBe(false);
  });
});

describe("Library subtitle vs installedOsLabel contract", () => {
  it("formats upgraded Library subtitles with a base version only from Mac OS strings", () => {
    expect(
      libraryRowOsSubtitle(
        { os_version: "Mac OS 9.2.2" },
        { currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true },
      ),
    ).toBe("SheepStation OS (9.2.2 base)");
    expect(
      libraryRowOsSubtitle(
        { os_version: "  Mac OS 9.2.2  " },
        { currentOsVersion: "9.3", alreadyUpgraded: true },
      ),
    ).toBe("SheepStation OS (9.2.2 base)");

    for (const osVersion of [null, undefined, "", "   ", "Mac OS ", "9.2.2", "SheepStation OS 9.3 Beta 1"]) {
      expect(
        libraryRowOsSubtitle(
          { os_version: osVersion },
          { currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true },
        ),
      ).toBe("SheepStation OS");
    }
  });

  it("delegates pending, rollback, Classic Faithful, and unknown statuses to installedOsLabel", () => {
    expect(libraryRowOsSubtitle({ os_version: "Mac OS 9.2.2" })).toBe("Mac OS 9.2.2");
    expect(libraryRowOsSubtitle({ os_version: null })).toBe("");
    expect(
      libraryRowOsSubtitle(
        { os_version: "SheepStation OS 9.3 Beta 1" },
        { currentOsVersion: "9.2.2", alreadyUpgraded: false },
      ),
    ).toBe("Mac OS 9.2.2");
    expect(
      libraryRowOsSubtitle(
        { os_version: "Mac OS 9.0.4" },
        { currentOsVersion: "9.0.4", alreadyUpgraded: false },
      ),
    ).toBe("Mac OS 9.0.4");
    expect(
      libraryRowOsSubtitle(
        { os_version: "Mac OS 8.6" },
        { currentOsVersion: "8.6", alreadyUpgraded: false },
      ),
    ).toBe("Mac OS 8.6");
    expect(
      libraryRowOsSubtitle(
        { os_version: "Mac OS 9.2.2" },
        { currentOsVersion: "unknown", alreadyUpgraded: false },
      ),
    ).toBe("OS version unknown");
    expect(
      libraryRowOsSubtitle(
        { os_version: "Mac OS 9.2.2" },
        { currentOsVersion: "unknown", alreadyUpgraded: true },
      ),
    ).toBe("OS version unknown");
  });

  it("keeps installedOsLabel returning SheepStation OS 9.3 Beta 1 for icons and window titles", () => {
    const vm = { name: "My Mac", os_version: "Mac OS 9.2.2", machine_target: "newworld" as const };
    const upgraded = { currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true };
    expect(installedOsLabel(vm, upgraded)).toBe("SheepStation OS 9.3 Beta 1");
    expect(osIconFamilyForVm(vm, upgraded)).toBe("os93");
    expect(formatSdl3WindowTitle(vm, "Finder", true, null, upgraded)).toBe(
      "SheepStation OS 9.3 Beta 1 — My Mac — Finder",
    );
  });
});

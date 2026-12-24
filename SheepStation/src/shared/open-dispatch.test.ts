import { describe, expect, it, vi } from "vitest";
import {
  classifyOpenedPath,
  dispatchSpecialOpenedPath,
  type OpenDispatchDeps,
  type SheepvmInspectResult,
} from "./open-dispatch.ts";

function makeDeps(overrides: Partial<OpenDispatchDeps> = {}): OpenDispatchDeps {
  return {
    openMacPointer: vi.fn(),
    inspectSheepvmBundle: vi.fn(),
    importSheepvmBundle: vi.fn(),
    confirmQuarantinedSheepvm: vi.fn(async () => false),
    selectMac: vi.fn(async () => {}),
    handleLegacyDrop: vi.fn(async () => {}),
    notifyInfo: vi.fn(),
    notifySuccess: vi.fn(),
    notifyError: vi.fn(),
    ...overrides,
  };
}

describe("classifyOpenedPath", () => {
  it("does not mistake media whose name mentions prefs for a settings file", () => {
    // Regression: any name containing "prefs" was imported as SheepShaver settings.
    for (const name of ["Photoshop Prefs Fix.iso", "prefs.dmg", "My Prefs Backup.dsk", "Preferences.toast"]) {
      expect(classifyOpenedPath(`/Users/alice/${name}`).kind, name).toBe("media");
    }
    expect(classifyOpenedPath("/Users/alice/sheepshaver_prefs.iso").kind).toBe("media");
  });

  it("still recognises real settings file names", () => {
    for (const name of [".sheepshaver_prefs", "prefs", "MacOS9_prefs", ".sheepshaver_prefs.bak"]) {
      expect(classifyOpenedPath(`/Users/alice/${name}`).kind, name).toBe("prefs");
    }
  });

  it("distinguishes .sheepstation pointers, .sheepvm bundles, prefs, and disk images", () => {
    expect(classifyOpenedPath("/Users/alice/Mac 9.sheepstation")).toEqual({
      kind: "pointer",
      path: "/Users/alice/Mac 9.sheepstation",
      basename: "mac 9.sheepstation",
      extension: ".sheepstation",
    });
    expect(classifyOpenedPath("/Users/alice/Classic.sheepvm/")).toEqual({
      kind: "sheepvm",
      path: "/Users/alice/Classic.sheepvm",
      basename: "classic.sheepvm",
      extension: ".sheepvm",
    });
    expect(classifyOpenedPath("/Users/alice/.sheepshaver_prefs")).toMatchObject({
      kind: "prefs",
    });
    for (const ext of [".dsk", ".img", ".hfv", ".iso", ".toast", ".cdr", ".dmg"]) {
      expect(classifyOpenedPath(`/Users/alice/Media${ext}`)).toMatchObject({
        kind: "media",
        extension: ext,
      });
    }
  });
});

describe("dispatchSpecialOpenedPath", () => {
  it("selects library Mac on valid .sheepstation pointer without booting", async () => {
    const deps = makeDeps({
      openMacPointer: vi.fn(async () => ({
        found: true,
        id: "mac-9-1234.sheepvm",
        name: "Mac OS 9.2.2",
        quarantined: false,
        warning: null,
        pointerName: "Mac OS 9.2.2",
      })),
    });

    const outcome = await dispatchSpecialOpenedPath(
      classifyOpenedPath("/tmp/Mac.sheepstation"),
      deps,
    );
    expect(outcome).toBe("handled");
    expect(deps.selectMac).toHaveBeenCalledWith("mac-9-1234.sheepvm");
    expect(deps.notifySuccess).toHaveBeenCalledWith("Selected “Mac OS 9.2.2” (not started).");
    expect(deps.notifyError).not.toHaveBeenCalled();
  });

  it("warns cleanly when .sheepstation pointer is quarantined or has unknown Mac ID", async () => {
    const quarantinedDeps = makeDeps({
      openMacPointer: vi.fn(async () => ({
        found: true,
        id: "mac-9-1234.sheepvm",
        name: "Mac OS 9.2.2",
        quarantined: true,
        warning: "Quarantined pointer warning",
        pointerName: "Mac OS 9.2.2",
      })),
    });
    await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Q.sheepstation"), quarantinedDeps);
    expect(quarantinedDeps.selectMac).toHaveBeenCalledWith("mac-9-1234.sheepvm");
    expect(quarantinedDeps.notifyInfo).toHaveBeenCalledWith("Quarantined pointer warning", 10000);

    const missingDeps = makeDeps({
      openMacPointer: vi.fn(async () => ({
        found: false,
        id: "ghost.sheepvm",
        name: "Ghost Mac",
        quarantined: false,
        warning: "Cannot open “Missing.sheepstation”: Mac “Ghost Mac” is not in your Mac Library.",
        pointerName: "Ghost Mac",
      })),
    });
    await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Missing.sheepstation"), missingDeps);
    expect(missingDeps.selectMac).not.toHaveBeenCalled();
    expect(missingDeps.notifyError).toHaveBeenCalledWith(
      expect.stringContaining("not in your Mac Library"),
      10000,
    );
  });

  it("routes .sheepvm bundles to import flow (never pointer or raw disk stage) and respects quarantine prompt", async () => {
    const quarantinedInspect: SheepvmInspectResult = {
      path: "/tmp/Old.sheepvm",
      suggestedName: "Imported: Old",
      alreadyInLibrary: false,
      existingId: null,
      existingName: null,
      machineTarget: "oldworld",
      quarantined: true,
      quarantineWarning: "Downloaded from internet",
      inBundleFiles: [],
      externalFiles: [],
    };
    const declinedDeps = makeDeps({
      inspectSheepvmBundle: vi.fn(async () => quarantinedInspect),
      confirmQuarantinedSheepvm: vi.fn(async () => false),
    });
    await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Old.sheepvm/"), declinedDeps);
    expect(declinedDeps.importSheepvmBundle).not.toHaveBeenCalled();
    expect(declinedDeps.notifyInfo).toHaveBeenCalledWith("Import cancelled.");

    const acceptedDeps = makeDeps({
      inspectSheepvmBundle: vi.fn(async () => quarantinedInspect),
      confirmQuarantinedSheepvm: vi.fn(async () => true),
      importSheepvmBundle: vi.fn(async () => ({
        alreadyInLibrary: false,
        profile: { id: "imported-old.sheepvm", name: "Imported: Old" },
        quarantined: true,
        copiedFiles: 1,
      })),
    });
    await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Old.sheepvm/"), acceptedDeps);
    expect(acceptedDeps.importSheepvmBundle).toHaveBeenCalledWith("/tmp/Old.sheepvm", true);
    expect(acceptedDeps.selectMac).toHaveBeenCalledWith("imported-old.sheepvm");
    expect(acceptedDeps.notifySuccess).toHaveBeenCalledWith(
      expect.stringContaining("not started"),
    );
  });

  it("delegates disk images and prefs to legacy drop handler", async () => {
    const deps = makeDeps();
    expect(await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Game.dsk"), deps)).toBe(
      "delegate-legacy",
    );
    expect(await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/Install.iso"), deps)).toBe(
      "delegate-legacy",
    );
    expect(await dispatchSpecialOpenedPath(classifyOpenedPath("/tmp/.sheepshaver_prefs"), deps)).toBe(
      "delegate-legacy",
    );
    expect(deps.openMacPointer).not.toHaveBeenCalled();
    expect(deps.inspectSheepvmBundle).not.toHaveBeenCalled();
  });
});

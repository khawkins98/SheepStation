import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const { invokeMock } = vi.hoisted(() => ({
  invokeMock: vi.fn(),
}));

vi.mock("@tauri-apps/api/core", () => ({
  invoke: invokeMock,
}));

vi.mock("@tauri-apps/api/event", () => ({
  emit: vi.fn(async () => {}),
}));

vi.mock("@tauri-apps/api/window", () => ({
  getCurrentWindow: () => ({
    close: vi.fn(async () => {}),
    show: vi.fn(async () => {}),
    unminimize: vi.fn(async () => {}),
    setFocus: vi.fn(async () => {}),
  }),
  availableMonitors: vi.fn(async () => []),
  primaryMonitor: vi.fn(async () => null),
}));

vi.mock("@tauri-apps/api/webviewWindow", () => ({
  WebviewWindow: class {
    static getByLabel = vi.fn(async () => null);
  },
}));

vi.mock("../shared/ask.ts", () => ({
  askConfirm: vi.fn(async () => true),
  askText: vi.fn(async () => null),
  renderConfirmActions: () => "",
}));

vi.mock("../shared/toast.ts", () => ({
  showToast: vi.fn(),
}));

vi.mock("../settings/prefs-cache.ts", async (importOriginal) => {
  const actual = await importOriginal<typeof import("../settings/prefs-cache.ts")>();
  return {
    ...actual,
    getPref: vi.fn(() => ""),
    getPrefs: vi.fn(() => []),
    prefsLoadedFor: vi.fn(() => null),
  };
});

import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import mediaModalsTs from "../library/media-modals.ts?raw";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";
import {
  needsUpgradeDiscStatusBeforeSync,
  pollSdl3FrontApp,
  syncSdl3ChromeForVm,
  syncSdl3WindowTitleForVm,
} from "../sdl3-console/console-controller.ts";
import { clearUpgradeDiscStatusCache } from "../library/upgrade-wizard.ts";
import { store } from "../state/app-store.ts";
import type { UpgradeDiscStatus, VmProfile } from "./ipc-types.ts";
import nativeChrome from "../../../SheepShaver/src/MacOSX/utils_macosx.mm?raw";
import {
  buildRestoredConsoleWindowState,
  buildSdl3ChromePayload,
  dockOsVersionForVm,
  formatSdl3CpuLabel,
  formatSdl3WindowTitle,
  isSdl3StageablePath,
  parseSdl3CpuPercent,
  parseSdl3PresentFrames,
  partitionSdl3DroppedPaths,
  planSdl3NoWorkDiskDrop,
  sdl3WindowFramePayload,
} from "./sdl3-console.ts";

describe("no-Work-Disk drop plan", () => {
  it("inserts only the first ordinary file and reports the rest", () => {
    expect(planSdl3NoWorkDiskDrop([], ["/a/Marathon", "/a/ReadMe", "/a/Notes"]))
      .toEqual({ insert: "/a/Marathon", skipped: 2 });
  });

  it("inserts nothing when a disc image in the same drop takes the drive", () => {
    expect(planSdl3NoWorkDiskDrop(["/a/Game.iso"], ["/a/ReadMe"]))
      .toEqual({ insert: null, skipped: 1 });
  });

  it("is a no-op for an image-only drop", () => {
    expect(planSdl3NoWorkDiskDrop(["/a/Game.iso"], [])).toEqual({ insert: null, skipped: 0 });
  });

  it("opts into lone-file staging only from the Machine-window fallback", () => {
    // Every other stageAndInsert caller (Library drop, picker, catalogue) must keep the
    // `sheep stage` refusal of unrecognised files.
    const allSources = `${mainTs}\n${libraryActionsTs}\n${mediaModalsTs}\n${consoleControllerTs}`;
    const optIns = allSources.match(/allowFile: true/g) ?? [];
    expect(optIns).toHaveLength(1);
    expect(consoleControllerTs).toMatch(
      /planSdl3NoWorkDiskDrop\(stageable, volumeFiles\);\s*if \(plan\.insert\) await stageAndInsert\(vmId, plan\.insert, \{ allowFile: true \}\);/,
    );
  });
});

describe("sdl3 console helpers", () => {
  it("routes both native Guest Tools menus through parent readiness and insertion", () => {
    expect(consoleControllerTs).toContain("const guestTools = guestToolsReadinessFor(vm);");
    expect(consoleControllerTs).toContain("guest_tools_enabled: guestTools.enabled");
    expect(consoleControllerTs).toMatch(/case "devices\.optical\.guesttools":[\s\S]*?await insertGuestTools\(vmId\);/);
    expect(nativeChrome).toContain('[self appendGuestToolsToMenu:_opticalMenu state:dict]');
    expect(nativeChrome).toContain('[self appendGuestToolsToMenu:nextMenu state:dict]');
    expect(nativeChrome).toContain('ssJsonBool(dict, @"guest_tools_enabled", NO)');
    expect(nativeChrome).toContain('actionId:@"devices.optical.guesttools" enabled:enabled');
  });

  it("exposes one Software Library item in menubar and toolbar Drive menus while still routing guest Classic Software requests", () => {
    expect(nativeChrome).toContain(
      '[_opticalMenu addItem:[self makeActionItem:@"Software Library…" actionId:@"devices.optical.library" enabled:YES]];',
    );
    expect(nativeChrome).toContain(
      '[nextMenu addItem:[self makeActionItem:@"Software Library…" actionId:@"devices.optical.library" enabled:YES]];',
    );
    expect(nativeChrome).not.toContain('actionId:@"devices.classicsoftware"');
    expect(consoleControllerTs).toMatch(/case "devices\.classicsoftware":[\s\S]*?triggerVmAction\("show-classic-software", vmId\);/);
  });

  it("guards syncSdl3ChromeForVm from running in auxiliary settings or wizard windows", () => {
    const start = consoleControllerTs.indexOf("export async function syncSdl3ChromeForVm(");
    const body = consoleControllerTs.slice(start, consoleControllerTs.indexOf("const vm = store.vms.find(", start));
    expect(body).toContain('if (store.isSettingsWindow || store.isAssistantWindow || store.currentView !== "library") return;');
  });

  it("exposes Save Snapshot and Suspend & Close in the native Machine menu and routes them", () => {
    expect(nativeChrome).toContain('actionId:@"mac.savesnapshot"');
    expect(nativeChrome).toContain('actionId:@"mac.suspend"');
    expect(consoleControllerTs).toMatch(/case "mac\.savesnapshot":[\s\S]*?triggerVmAction\("save-snapshot", vmId\);/);
    expect(consoleControllerTs).toMatch(/case "mac\.suspend":[\s\S]*?triggerVmAction\("suspend-to-disk", vmId\);/);
    expect(consoleControllerTs).toMatch(/case "hibernate_requested":[\s\S]*?triggerVmAction\("suspend-to-disk", id\);/);
  });

  it("classifies disk images and Mac OS archives as stageable, regular files as volume copies", () => {
    expect(isSdl3StageablePath("/Users/alice/Downloads/ClarisWorks.sit")).toBe(true);
    expect(isSdl3StageablePath("/Users/alice/Downloads/Games.ISO")).toBe(true);
    expect(isSdl3StageablePath("/Users/alice/Downloads/Installer.dsk")).toBe(true);
    expect(isSdl3StageablePath("/Users/alice/Documents/notes.txt")).toBe(false);
    expect(isSdl3StageablePath("/Users/alice/Documents/ProjectFolder")).toBe(false);

    const partitioned = partitionSdl3DroppedPaths([
      "/tmp/SystemSoftware.iso",
      "/tmp/README.txt",
      "/tmp/StuffIt.sit",
      "/tmp/Picture.png",
      "   ",
    ]);
    expect(partitioned).toEqual({
      stageable: ["/tmp/SystemSoftware.iso", "/tmp/StuffIt.sit"],
      volumeFiles: ["/tmp/README.txt", "/tmp/Picture.png"],
    });
  });

  it("maps restored frame plans with optional position to set_vm_window_frame arguments", () => {
    expect(sdl3WindowFramePayload({ width: 1024, height: 768 })).toEqual({
      x: 0,
      y: 0,
      width: 1024,
      height: 768,
      setPos: false,
    });
    expect(sdl3WindowFramePayload({ width: 1024, height: 768, x: 140.4, y: 95.6 })).toEqual({
      x: 140,
      y: 96,
      width: 1024,
      height: 768,
      setPos: true,
    });
  });

  it("formats managed SDL3 window title with Mac name and CurApName without Console suffix", () => {
    expect(
      formatSdl3WindowTitle({ name: "Mac OS 9.2.2", os_version: "Mac OS 9.2.2" }, "SimpleText", true),
    ).toBe("Mac OS 9.2.2 — Mac OS 9.2.2 — SimpleText");
    expect(
      formatSdl3WindowTitle({ name: "My Mac", os_version: null }, "Finder", true),
    ).toBe("My Mac — Finder");
    expect(
      formatSdl3WindowTitle({ name: "My Mac", os_version: null }, null, true),
    ).toBe("My Mac");
  });

  it("serializes chrome sync payload with resolution_locked and formats cpu_pct", () => {
    const payload = buildSdl3ChromePayload({
      vm_id: "mac-1",
      mac_name: "Mac OS 9.2.2",
      os_version: "Mac OS 9.2.2",
      resolution_locked: true,
      host_muted: false,
      mouse_grabbed: true,
      fullscreen: false,
      seamless: true,
      can_restart: true,
      snapshot_busy: false,
      can_use_optical: true,
      has_disc: true,
      optical_label: "Games.iso",
      optical_reason: null,
      guest_tools_enabled: false,
      guest_tools_update_available: true,
      guest_tools_reason: "Eject the current disc first.",
      can_use_writable_volumes: true,
      has_work_disk: true,
      work_disk_on_the_mac: false,
      work_disk_reason: null,
      shared_folder_reason: null,
      resolution_label: "1024×768",
      open_macs: [{ id: "mac-1", name: "Mac OS 9.2.2" }],
    });
    const decoded = JSON.parse(payload) as { resolution_locked: boolean; open_macs: { id: string }[] };
    expect(decoded.resolution_locked).toBe(true);
    expect(decoded.open_macs).toEqual([{ id: "mac-1", name: "Mac OS 9.2.2" }]);
    expect(JSON.parse(payload)).toMatchObject({
      os_version: "Mac OS 9.2.2",
      guest_tools_enabled: false,
      guest_tools_update_available: true,
      guest_tools_reason: "Eject the current disc first.",
    });

    expect(
      dockOsVersionForVm(
        { machine_target: "newworld", os_version: "Mac OS 9.2.2" },
        { alreadyUpgraded: true, currentOsVersion: "9.3 Beta 1" },
      ),
    ).toBe("SheepStation OS 9.3 Beta 1");
    expect(
      dockOsVersionForVm({ machine_target: "newworld", os_version: "Mac OS 9.2.2" }, null),
    ).toBe("Mac OS 9.2.2");
    expect(
      dockOsVersionForVm({ machine_target: "oldworld", os_version: "Mac OS 8.6.0" }, null),
    ).toBe("Mac OS 8.6.0");
    expect(
      dockOsVersionForVm({ machine_target: "oldworld", os_version: null }, null),
    ).toBe("Mac OS 8");
    expect(
      dockOsVersionForVm({ machine_target: "newworld", os_version: null }, null),
    ).toBe("Mac OS 9");

    expect(parseSdl3CpuPercent("blocks=42 pool=10 cpu_pct=37")).toBe(37);
    expect(parseSdl3CpuPercent('{"cpu_pct":128.4}')).toBe(128);
    expect(parseSdl3CpuPercent("blocks=42")).toBeNull();
    expect(parseSdl3PresentFrames("blocks=42 cpu_pct=12 present_frames=9876")).toBe(9876);
    expect(parseSdl3PresentFrames('{"present_frames":42}')).toBe(42);
    expect(parseSdl3PresentFrames("blocks=42")).toBeNull();
    expect(formatSdl3CpuLabel(37)).toBe("CPU 37%");
    expect(formatSdl3CpuLabel(1200)).toBe("CPU 999%");
    expect(formatSdl3CpuLabel(null)).toBe("CPU --%");

    expect(
      buildRestoredConsoleWindowState({ x: 100, y: 120 }, { width: 900, height: 700, x: 150, y: 80 }, false),
    ).toEqual({
      version: 2,
      x: 150,
      y: 80,
      width: 900,
      height: 700,
      fullscreen: false,
    });
    expect(
      buildRestoredConsoleWindowState({ x: 100, y: 120 }, { width: 900, height: 700 }, true),
    ).toEqual({
      version: 2,
      x: 100,
      y: 120,
      width: 900,
      height: 700,
      fullscreen: true,
    });
  });

  it("tracks consoleActivityPollBusy and consoleActivityHoldUntil per VM and cleans both on exit", () => {
    expect(consoleControllerTs).toContain("store.consoleActivityPollBusy.has(vmId)");
    expect(consoleControllerTs).toContain("store.consoleActivityPollBusy.add(vmId)");
    expect(consoleControllerTs).toContain("store.consoleActivityPollBusy.delete(vmId)");
    expect(consoleControllerTs).toContain("store.consoleActivityHoldUntil.set(key,");
    expect(consoleControllerTs).toContain("store.consoleActivityHoldUntil.get(key)");
    expect(libraryActionsTs).toContain("store.consoleActivityPollBusy.delete(id)");
    expect(libraryActionsTs).toContain("store.consoleActivityHoldUntil.delete(`${id}:${kind}`)");
  });
  it("preserves older systems and leaves an undetected Mac unnamed", () => {
    const vm = { name: "Old Mac", os_version: "Mac OS 8.6" };
    const status = { currentOsVersion: "8.6", alreadyUpgraded: false };
    expect(formatSdl3WindowTitle(vm, null, false, null, status)).toContain("Mac OS 8.6");
    expect(formatSdl3WindowTitle({ name: vm.name }, null, false, null, { ...status, currentOsVersion: "9.2.2" })).toBe(vm.name);
  });

  it("uses verified versions and rollback results instead of a remembered boot version", () => {
    const vm = { name: "My Mac", os_version: "Mac OS 9.2.2" };
    expect(formatSdl3WindowTitle(vm, "Finder", true, null, { currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true })).toContain("SheepStation OS 9.3 Beta 1");
    expect(formatSdl3WindowTitle({ ...vm, os_version: "SheepStation OS 9.3 Beta 1" }, "Finder", true, null, { currentOsVersion: "9.2.2", alreadyUpgraded: false })).not.toContain("9.3");
    expect(formatSdl3WindowTitle(vm, "Finder", true, null, { currentOsVersion: "unknown", alreadyUpgraded: false })).toContain("OS version unknown");
  });

});

describe("console-controller upgrade status convergence", () => {
  function makeInstalledMac(over: Partial<VmProfile> = {}): VmProfile {
    return {
      id: "mac-93",
      name: "Studio 9.3",
      rom_path: "",
      ram_mb: 256,
      disk_paths: ["/tmp/mac-93/system.dsk"],
      cd_path: "",
      screen: "win/1024/768",
      machine_target: "newworld",
      ati_graphics: true,
      newworld_boot_role: "installed",
      os_target: "macos922",
      os_version: "Mac OS 9.2.2",
      ...over,
    };
  }

  function makeUpgradeStatus(over: Partial<UpgradeDiscStatus> = {}): UpgradeDiscStatus {
    return {
      bundledAvailable: true,
      unavailableReason: null,
      discId: "org.sheepstation.upgrade-disc",
      discVersion: "9.3.0-beta.1",
      targetOsVersion: "9.3 Beta 1",
      catalogSha256: "a".repeat(64),
      currentOsVersion: "9.3 Beta 1",
      alreadyUpgraded: true,
      eligible: false,
      ineligibleReason: null,
      readMeText: null,
      packages: [],
      guestToolsDiscVersion: 17,
      guestToolsAvailable: true,
      guestToolsStagedOnNextBoot: false,
      ...over,
    };
  }

  let frontAppEl: { textContent: string | null };

  beforeEach(() => {
    invokeMock.mockReset();
    clearUpgradeDiscStatusCache();
    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.currentView = "library";
    store.selectedVmId = "mac-93";
    store.runningVmIds = new Set(["mac-93"]);
    store.vms = [makeInstalledMac()];
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    store.consoleFrontAppByVm.clear();
    store.sdl3FrontAppInFlight.clear();
    store.sdl3WritableVolumesPending.clear();
    store.sdl3GuestToolsStatusPending.clear();
    store.writableVolumesByVm.clear();
    store.guestToolsStatusByVm.clear();
    store.mcpControlByVm.clear();
    store.hooks.render = vi.fn();

    frontAppEl = { textContent: "—" };
    vi.stubGlobal("document", {
      querySelector: vi.fn((selector: string) =>
        selector === ".sdl3-running-panel [data-sdl3-front-app]" ? frontAppEl : null,
      ),
    });
  });

  afterEach(() => {
    clearUpgradeDiscStatusCache();
    store.runningVmIds.clear();
    store.vms = [];
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    store.consoleFrontAppByVm.clear();
    store.sdl3FrontAppInFlight.clear();
    vi.unstubAllGlobals();
  });

  it("identifies installed NewWorld Macs outside setup that need upgrade status before sync", () => {
    const installed = makeInstalledMac();
    expect(needsUpgradeDiscStatusBeforeSync(installed)).toBe(true);
    expect(needsUpgradeDiscStatusBeforeSync({ ...installed, machine_target: "oldworld" })).toBe(false);
    expect(needsUpgradeDiscStatusBeforeSync({ ...installed, newworld_boot_role: "installer" })).toBe(false);
    expect(needsUpgradeDiscStatusBeforeSync({ ...installed, os93_setup: "pending" })).toBe(false);

    store.upgradeDiscStatusByVm.set(installed.id, makeUpgradeStatus());
    expect(needsUpgradeDiscStatusBeforeSync(installed)).toBe(false);
  });

  it("skips title and chrome writes while status is pending, deduplicates fetch, and converges once resolved", async () => {
    const vm = store.vms[0];
    let resolveStatus!: (status: UpgradeDiscStatus) => void;
    const statusPromise = new Promise<UpgradeDiscStatus>((resolve) => {
      resolveStatus = resolve;
    });

    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "get_upgrade_disc_status") return statusPromise;
      if (cmd === "rpc_ui_snapshot") return JSON.stringify({ frontApp: "SimpleText" });
      return null;
    });

    await Promise.all([
      syncSdl3WindowTitleForVm(vm.id),
      syncSdl3ChromeForVm(vm.id),
      pollSdl3FrontApp(vm),
    ]);

    // Front-app state and DOM still updated, while title/chrome writes waited for upgrade status.
    expect(store.consoleFrontAppByVm.get(vm.id)).toBe("SimpleText");
    expect(frontAppEl.textContent).toBe("SimpleText");
    expect(invokeMock.mock.calls.filter(([cmd]) => cmd === "get_upgrade_disc_status")).toHaveLength(1);
    expect(invokeMock).not.toHaveBeenCalledWith("set_vm_window_title", expect.anything());
    expect(invokeMock).not.toHaveBeenCalledWith("sync_vm_sdl3_chrome", expect.anything());

    // Resolving upgrade status converges both window title and Dock OS.
    resolveStatus(makeUpgradeStatus());
    await vi.waitFor(() => {
      expect(invokeMock).toHaveBeenCalledWith("set_vm_window_title", {
        id: vm.id,
        title: "SheepStation OS 9.3 Beta 1 — Studio 9.3 — SimpleText",
      });
      expect(invokeMock).toHaveBeenCalledWith(
        "sync_vm_sdl3_chrome",
        expect.objectContaining({
          id: vm.id,
          stateJson: expect.stringContaining('"os_version":"SheepStation OS 9.3 Beta 1"'),
        }),
      );
    });
  });

  it("retries upgrade status fetch after transient IPC failure without permanently blocking convergence", async () => {
    const vm = store.vms[0];
    let attempt = 0;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "get_upgrade_disc_status") {
        attempt += 1;
        if (attempt === 1) throw new Error("IPC busy");
        return makeUpgradeStatus({ currentOsVersion: "9.3", alreadyUpgraded: true });
      }
      return null;
    });

    await syncSdl3WindowTitleForVm(vm.id);
    // Wait for the failed refreshUpgradeDiscStatus promise to settle and clear pending set.
    await vi.waitFor(() => {
      expect(attempt).toBe(1);
    });
    await Promise.resolve();
    await Promise.resolve();
    expect(invokeMock).not.toHaveBeenCalledWith("set_vm_window_title", expect.anything());

    // Subsequent sync retries and converges title + chrome.
    await syncSdl3WindowTitleForVm(vm.id);
    await vi.waitFor(() => {
      expect(attempt).toBe(2);
      expect(invokeMock).toHaveBeenCalledWith("set_vm_window_title", {
        id: vm.id,
        title: "SheepStation OS 9.3 — Studio 9.3",
      });
      expect(invokeMock).toHaveBeenCalledWith(
        "sync_vm_sdl3_chrome",
        expect.objectContaining({
          id: vm.id,
          stateJson: expect.stringContaining('"os_version":"SheepStation OS 9.3"'),
        }),
      );
    });
  });
});

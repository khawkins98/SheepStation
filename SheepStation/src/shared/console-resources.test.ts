import { describe, expect, it, vi } from "vitest";
import mainTs from "../main.ts?raw";
import {
  handleLibrarySamePidRestart,
  handleSettingsSamePidRestart,
  renderConsoleResources,
  systemDiskLabel,
  systemDiskPath,
  virtualMemorySummary,
  type SamePidRestartActions,
} from "./console-resources.ts";
import type { GuestVmRuntimeStatus, VmProfile } from "./ipc-types.ts";
const receipt = (overrides: Partial<GuestVmRuntimeStatus> = {}): GuestVmRuntimeStatus => ({ runId: 1, requested: false, observed: false, ...overrides });
const profile = { ram_mb: 256, system_disk: "/system.dsk", disk_paths: ["/old.dsk"] } as VmProfile;

describe("Console resource evidence", () => {
  it("does not infer VM on or off from missing receipts or launch flags", () => {
    expect(virtualMemorySummary(true).label).toBe("Unknown");
    expect(virtualMemorySummary(true, receipt()).label).toBe("Unknown");
    expect(virtualMemorySummary(true, receipt({ requested: true })).label).toBe("Requested");
    expect(virtualMemorySummary(true, receipt({ vmPolicy: "guest-controlled" })).label).toBe("Mac OS decides");
    expect(virtualMemorySummary(true, receipt({ vmPolicy: "hybrid" })).label).toBe("Kept off");
    expect(virtualMemorySummary(true, receipt({ vmState: "guest-controlled" })).label).toBe("Mac OS decides");
    expect(virtualMemorySummary(true, receipt({ vmState: "future-state", vmPolicy: "guest-controlled" })).label).toBe("Unknown");
  });
  it("separates publication from completed activation", () => {
    const summary = virtualMemorySummary(true, receipt({ observed: true, vmState: "guest-controlled" }));
    expect(summary.label).toBe("Starting");
    expect(summary.label).not.toMatch(/^On\b/);
    expect(summary.detail).toContain("not when it finishes");
  });
  it("keeps compatibility and failed-startup states distinct from switched off", () => {
    expect(virtualMemorySummary(true, receipt({ vmState: "forced-zero" })).label).toBe("Forced off");
    expect(virtualMemorySummary(true, receipt({ vmState: "hybrid" })).label).toBe("Kept off");
    expect(virtualMemorySummary(true, receipt({ vmState: "switched-off" })).label).toBe("Off");
  });
  it("states this Mac's setting while it is off, never a stale runtime receipt (#2531)", () => {
    // A stopped Mac reports its setting for the next start; a receipt left over from the last
    // run must not leak through as if it described the Mac now.
    expect(virtualMemorySummary(false, receipt({ observed: true }), "off").label).toBe("Off");
    expect(virtualMemorySummary(false, receipt({ vmState: "forced-zero" }), "on").label).toBe("On");
    expect(virtualMemorySummary(false, receipt({ vmState: "hybrid" }), "auto").label).toBe("Follow Mac OS");
    for (const configured of ["auto", "on", "off"] as const) {
      expect(virtualMemorySummary(false, null, configured).detail).toContain("next start");
    }
    // #3451: no stopped label calls Virtual Memory experimental or recommends Off.
    for (const configured of ["auto", "on", "off"] as const) {
      const { label, detail } = virtualMemorySummary(false, null, configured);
      expect(`${label} ${detail}`).not.toMatch(/experimental|recommended/i);
    }
    // Old World: no SheepStation switch, so no claim either way.
    expect(virtualMemorySummary(false, receipt({ observed: true })).label).toBe("Not set here");
    for (const configured of ["auto", "on", "off", null] as const) {
      const { label, detail } = virtualMemorySummary(false, receipt({ observed: true, vmState: "hybrid" }), configured);
      expect(`${label} ${detail}`).not.toMatch(/Not running|publication|receipt|#\d/);
    }
  });
  it("keeps receipt mechanism words out of every footer label and detail", () => {
    const states = [undefined, "forced-zero", "switched-off", "hybrid", "guest-controlled", "future-state"];
    const policies = [undefined, "guest-controlled", "hybrid"];
    for (const vmState of states) {
      for (const vmPolicy of policies) {
        for (const observed of [false, true]) {
          const { label, detail } = virtualMemorySummary(true, receipt({ vmState, vmPolicy, observed, requested: true }));
          expect(`${label} ${detail}`).not.toMatch(/publication|shadow|receipt|launch pair|#\d|forced to zero/);
        }
      }
    }
  });
  it("uses the system disk with the legacy first-disk fallback", () => {
    expect(systemDiskPath(profile)).toBe("/system.dsk");
    expect(systemDiskPath({ ...profile, system_disk: null })).toBe("/old.dsk");
    expect(systemDiskPath({ ...profile, system_disk: null, disk_paths: [] })).toBeUndefined();
  });

  it("labels the System Disk slot from the Mac's metadata, not an assumed system.dsk (#2653)", () => {
    expect(systemDiskLabel({ ...profile, system_disk: "/L/k.sheepvm/Ken's Test Mac 9.dsk" })).toBe("Ken's Test Mac 9.dsk");
    expect(systemDiskLabel(profile)).toBe("system.dsk"); // a pre-#2653 Mac
    expect(systemDiskLabel({ ...profile, system_disk: "/L/k.sheepvm/disks/restored-1.dsk" })).toBe("restored-1.dsk");
    expect(systemDiskLabel({ ...profile, system_disk: null, disk_paths: [] })).toBe("System disk");
  });
  it("labels capacity rather than claiming usage or free space", () => {
    const html = renderConsoleResources(profile, true, receipt(), 4);
    expect(html).toContain("<dt>Memory</dt><dd>256 MB</dd>");
    expect(html).toContain("4 GiB");
    expect(html).toContain("not free space or host storage used");
    expect(html).toContain('aria-label="Mac resources"');
    for (const invalid of [null, undefined, NaN, Infinity, -1, 0]) {
      expect(renderConsoleResources(profile, true, null, invalid)).toContain("<dd>Unknown</dd>");
    }
    // #2646: before the image is read (undefined) the recorded creation size fills in; an
    // unreadable image (null) stays Unknown even with a record, and a read size always wins.
    const sized = { ...profile, system_disk_bytes: 8 * 1024 ** 3 };
    expect(renderConsoleResources(sized, false, null, undefined)).toContain("<dd>8 GiB</dd>");
    expect(renderConsoleResources(sized, false, null, null)).toContain("<dd>Unknown</dd>");
    expect(renderConsoleResources(sized, false, null, 2)).toContain("<dd>2 GiB</dd>");
    // #2531: a Mac with no system disk at all says so, rather than "Unknown".
    expect(renderConsoleResources({ ...profile, system_disk: null, disk_paths: [] }, false, null, undefined)).toContain("<dd>None</dd>");
  });

  function settingsBlockSource(): string {
    const start = mainTs.indexOf('if (params.get("settings")) {');
    const end = mainTs.indexOf("if (inspectorVmId) {", start);
    expect(start).toBeGreaterThan(0);
    expect(end).toBeGreaterThan(start);
    return mainTs.slice(start, end);
  }

  function settingsSamePidRestartSource(): string {
    const block = settingsBlockSource();
    const start = block.indexOf('listen("vm-samepid-restarted", async (event) => {');
    expect(start).toBeGreaterThan(0);
    const end = block.indexOf("\n    }));", start);
    expect(end).toBeGreaterThan(start);
    return block.slice(start, end);
  }

  function librarySamePidRestartSource(): string {
    const branch = mainTs.indexOf("if (inspectorVmId) {");
    const start = mainTs.indexOf('listen("vm-samepid-restarted", async (event) => {', branch);
    expect(start).toBeGreaterThan(branch);
    const end = mainTs.indexOf("\n  });", start);
    expect(end).toBeGreaterThan(start);
    return mainTs.slice(start, end);
  }

  it("handles same-PID restart in Library window: awaits status and gates render", async () => {
    const order: string[] = [];
    let stallChangedResult = true;

    const actions: SamePidRestartActions = {
      refreshLaunchTimes: vi.fn(async () => {
        order.push("launchTimes");
      }),
      refreshGuestVmRuntimeStatus: vi.fn(async (vmId: string) => {
        order.push(`runtimeStatus:${vmId}`);
      }),
      refreshShutdownWatch: vi.fn(async (vmId: string) => {
        order.push(`shutdownWatch:${vmId}`);
        return stallChangedResult;
      }),
      render: vi.fn(() => {
        order.push("render");
      }),
    };

    // 1. Event for different VM refreshes launch times but skips VM-specific status
    await handleLibrarySamePidRestart({ id: "other-vm" }, "selected-vm", actions);
    expect(order).toEqual(["launchTimes"]);

    // 2. Event for matching selected VM refreshes status and renders when stall changed
    order.length = 0;
    await handleLibrarySamePidRestart({ id: "selected-vm" }, "selected-vm", actions);
    expect(order).toEqual([
      "launchTimes",
      "runtimeStatus:selected-vm",
      "shutdownWatch:selected-vm",
      "render",
    ]);

    // 3. When stallChanged is false, render() is NOT called
    order.length = 0;
    stallChangedResult = false;
    await handleLibrarySamePidRestart({ id: "selected-vm" }, "selected-vm", actions);
    expect(order).toEqual([
      "launchTimes",
      "runtimeStatus:selected-vm",
      "shutdownWatch:selected-vm",
    ]);
  });

  it("handles same-PID restart in standalone Settings: refreshes status and renders when status or stall changed", async () => {
    const order: string[] = [];
    let statusChangedResult = true;
    let stallChangedResult = false;

    const actions: SamePidRestartActions = {
      refreshLaunchTimes: vi.fn(async () => {
        order.push("launchTimes");
      }),
      refreshGuestVmRuntimeStatus: vi.fn(async (vmId: string) => {
        order.push(`runtimeStatus:${vmId}`);
        return statusChangedResult;
      }),
      refreshShutdownWatch: vi.fn(async (vmId: string) => {
        order.push(`shutdownWatch:${vmId}`);
        return stallChangedResult;
      }),
      render: vi.fn(() => {
        order.push("render");
      }),
    };

    await handleSettingsSamePidRestart({ id: "other-vm" }, "settings-vm", actions);
    expect(order).toEqual([]);

    await handleSettingsSamePidRestart({ id: "settings-vm" }, "settings-vm", actions);
    expect(order).toEqual([
      "launchTimes",
      "runtimeStatus:settings-vm",
      "shutdownWatch:settings-vm",
      "render",
    ]);

    order.length = 0;
    statusChangedResult = false;
    stallChangedResult = true;
    await handleSettingsSamePidRestart({ id: "settings-vm" }, "settings-vm", actions);
    expect(order).toEqual([
      "launchTimes",
      "runtimeStatus:settings-vm",
      "shutdownWatch:settings-vm",
      "render",
    ]);

    order.length = 0;
    statusChangedResult = false;
    stallChangedResult = false;
    await handleSettingsSamePidRestart({ id: "settings-vm" }, "settings-vm", actions);
    expect(order).toEqual([
      "launchTimes",
      "runtimeStatus:settings-vm",
      "shutdownWatch:settings-vm",
    ]);
  });

  it("wires bounded same-PID restart and debug-env listeners across Settings and Library", () => {
    const settingsRestart = settingsSamePidRestartSource();
    expect(settingsRestart).toContain("handleSettingsSamePidRestart(");
    expect(settingsRestart).toContain("settingsVmId");
    expect(settingsRestart).toContain("refreshLaunchTimes");
    expect(settingsRestart).toContain("refreshGuestVmRuntimeStatus");
    expect(settingsRestart).toContain("refreshShutdownWatch");
    expect(settingsRestart).toContain("render");

    const settingsWindow = settingsBlockSource();
    expect(settingsWindow).toContain("listen(VM_DEBUG_ENV_UPDATED_EVENT");
    expect(settingsWindow).toContain("cleanupSettingsWindow()");
    expect(settingsWindow).toContain("clearInterval(store.statusPollInterval)");
    expect(settingsWindow).toContain("clearInterval(writableVolumesPollInterval)");
    expect(settingsWindow).toContain("settingsUnlistens.pop()?.()");

    const libraryBlock = librarySamePidRestartSource();
    expect(libraryBlock).toContain("handleLibrarySamePidRestart(");
    expect(libraryBlock).toContain("store.selectedVmId");
    expect(libraryBlock).toContain("refreshLaunchTimes");
    expect(libraryBlock).toContain("refreshGuestVmRuntimeStatus");
    expect(libraryBlock).toContain("refreshShutdownWatch");
    expect(libraryBlock).toContain("render");
  });
});

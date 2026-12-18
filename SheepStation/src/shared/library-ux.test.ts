import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "./ipc-types.ts";
import {
  filterAndSortMacs,
  mergeProfileMediaHealth,
  renderLaunchRecoveryBanner,
  renderMediaHealthBadge,
  type MediaHealthSummary,
} from "./library-ux.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function makeMac(overrides: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-1.sheepvm",
    name: "Mac OS 9.2.2",
    rom_path: "/rom",
    ram_mb: 256,
    disk_paths: ["/tmp/mac-1.sheepvm/system.dsk"],
    cd_path: "",
    screen: "win/1024/768",
    machine_target: "newworld",
    ati_graphics: true,
    storage_topology: "native-separate-v1",
    system_disk: "/tmp/mac-1.sheepvm/system.dsk",
    newworld_boot_role: "installed",
    ...overrides,
  };
}

describe("filterAndSortMacs", () => {
  it("matches canonically equivalent names without changing stored names", () => {
    const macs = [makeMac({ name: "Café" }), makeMac({ name: "Cafe\u0301" })];
    for (const query of ["CAFÉ", "Cafe\u0301"]) {
      expect(filterAndSortMacs(macs, {
        query, targetFilter: "all", sortOrder: "default", runningVmIds: new Set(),
      })).toEqual(macs);
    }
    expect(macs[1].name).toBe("Cafe\u0301");
  });

  it("filters by query string, target filter, and sort order without mutating the source array", () => {
    const macA = makeMac({
      id: "alpha.sheepvm",
      name: "Alpha Work",
      machine_target: "newworld",
      os_version: "Mac OS 9.2.2",
      last_booted: "2026-10-01T10:00:00Z",
    });
    const macB = makeMac({
      id: "zeta.sheepvm",
      name: "Zeta Retro",
      machine_target: "oldworld",
      os_version: "Mac OS 8.6",
      storage_topology: undefined,
      system_disk: undefined,
      newworld_boot_role: undefined,
      last_booted: "2026-11-01T10:00:00Z",
    });
    const macC = makeMac({
      id: "beta.sheepvm",
      name: "Beta Games",
      machine_target: "newworld",
      os_version: "Mac OS 9.2.1",
      description: "Photoshop and classic demos",
      last_booted: "2026-12-01T10:00:00Z",
    });
    const source = [macB, macA, macC];
    const snapshot = [...source];
    const running = new Set<string>(["beta.sheepvm"]);

    const byQuery = filterAndSortMacs(source, {
      query: "photoshop",
      targetFilter: "all",
      sortOrder: "default",
      runningVmIds: running,
    });
    expect(byQuery.map((m) => m.id)).toEqual(["beta.sheepvm"]);

    const byOldWorld = filterAndSortMacs(source, {
      query: "",
      targetFilter: "oldworld",
      sortOrder: "default",
      runningVmIds: running,
    });
    expect(byOldWorld.map((m) => m.id)).toEqual(["zeta.sheepvm"]);

    const byNewWorldSorted = filterAndSortMacs(source, {
      query: "",
      targetFilter: "newworld",
      sortOrder: "name-asc",
      runningVmIds: running,
    });
    expect(byNewWorldSorted.map((m) => m.id)).toEqual(["alpha.sheepvm", "beta.sheepvm"]);

    const byRunningFirst = filterAndSortMacs(source, {
      query: "",
      targetFilter: "all",
      sortOrder: "running",
      runningVmIds: running,
    });
    expect(byRunningFirst.map((m) => m.id)).toEqual(["beta.sheepvm", "alpha.sheepvm", "zeta.sheepvm"]);

    const byRecent = filterAndSortMacs(source, {
      query: "",
      targetFilter: "all",
      sortOrder: "recent",
      runningVmIds: running,
    });
    expect(byRecent.map((m) => m.id)).toEqual(["beta.sheepvm", "zeta.sheepvm", "alpha.sheepvm"]);

    // Must never mutate the caller's vms array.
    expect(source).toEqual(snapshot);
  });
});

describe("renderLaunchRecoveryBanner", () => {
  it("includes Create Bug Report… alongside Retry Start and Review Media when errorBanner is shown", () => {
    const html = renderLaunchRecoveryBanner({
      errorBanner: "Failed to start: System disk is missing",
      errorBannerVmId: "mac-1.sheepvm",
      selectedVmId: "mac-1.sheepvm",
      emulatorUnavailable: false,
      buildGuideUrl: "https://example.test/build",
    });
    expect(html).toContain('id="launch-recovery"');
    expect(html).toContain('data-action="launch"');
    expect(html).toContain("Retry Start");
    expect(html).toContain('data-action="open-storage-recovery"');
    expect(html).toContain("Review Media");
    expect(html).toContain('data-action="bug-report"');
    expect(html).toContain('data-id="mac-1.sheepvm"');
    expect(html).toContain("Create Bug Report…");
  });

  it("reveals the failed Mac before offering actions when the selection changed", () => {
    const html = renderLaunchRecoveryBanner({
      errorBanner: "Start timed out", errorBannerVmId: "a", errorMacName: "A & B",
      selectedVmId: "b", emulatorUnavailable: false, buildGuideUrl: "",
    });
    expect(html).toContain("Start timed out");
    expect(html).toContain('data-action="show-recovery-mac" data-id="a"');
    expect(html).toContain("A &amp; B");
    expect(html).not.toMatch(/Retry Start|Review Media|Create Bug Report/);
  });

  it("still renders Create Bug Report… when errorBanner is shown without errorBannerVmId", () => {
    const html = renderLaunchRecoveryBanner({
      errorBanner: "Could not load settings",
      errorBannerVmId: null,
      selectedVmId: "mac-1.sheepvm",
      emulatorUnavailable: false,
      buildGuideUrl: "https://example.test/build",
    });
    expect(html).toContain('data-action="bug-report"');
    expect(html).toContain("Create Bug Report…");

    const emptyHtml = renderLaunchRecoveryBanner({
      errorBanner: "No Macs configured",
      errorBannerVmId: null,
      selectedVmId: null,
      emulatorUnavailable: false,
      buildGuideUrl: "https://example.test/build",
    });
    expect(emptyHtml).not.toContain('data-action="bug-report"');
  });
});

describe("pre-launch inline media health", () => {
  it("surfaces missing, unwritable, and read-only media issues before Start", () => {
    const mac = makeMac();
    const missing: MediaHealthSummary = {
      status: "error",
      issues: [{
        kind: "missing",
        role: "System disk",
        path: "/tmp/mac-1.sheepvm/system.dsk",
        detail: "System disk file is missing: system.dsk",
      }],
    };
    const missingHtml = renderMediaHealthBadge(mergeProfileMediaHealth(mac, missing), mac.id);
    expect(missingHtml).toContain('data-media-health="error"');
    expect(missingHtml).toContain("System disk file is missing: system.dsk");
    expect(missingHtml).toContain('data-action="open-storage-recovery"');
    expect(missingHtml).toContain("Review Media");

    const readOnly: MediaHealthSummary = {
      status: "error",
      issues: [{
        kind: "read-only",
        role: "System disk",
        path: "/tmp/mac-1.sheepvm/system.dsk",
        detail: "System disk is read-only: system.dsk",
      }],
    };
    const roHtml = renderMediaHealthBadge(mergeProfileMediaHealth(mac, readOnly), mac.id);
    expect(roHtml).toContain('data-media-health="error"');
    expect(roHtml).toContain("Read-only media");
    expect(roHtml).toContain("System disk is read-only: system.dsk");

    const unwritable: MediaHealthSummary = {
      status: "error",
      issues: [{
        kind: "unwritable",
        role: "Work disk",
        path: "/tmp/mac-1.sheepvm/work.dsk",
        detail: "Work disk is not writable: work.dsk",
      }],
    };
    const unwritableHtml = renderMediaHealthBadge(mergeProfileMediaHealth(mac, unwritable), mac.id);
    expect(unwritableHtml).toContain('data-media-health="error"');
    expect(unwritableHtml).toContain("Unwritable media");

    const healthy: MediaHealthSummary = { status: "healthy", issues: [] };
    const healthyHtml = renderMediaHealthBadge(mergeProfileMediaHealth(mac, healthy), mac.id);
    expect(healthyHtml).toContain('data-media-health="healthy"');
    expect(healthyHtml).toContain("Media ready");
  });
});

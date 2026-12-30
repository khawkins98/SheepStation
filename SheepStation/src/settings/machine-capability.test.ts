import { beforeAll, describe, expect, it, vi } from "vitest";
import type { MachineCapabilityStatus, SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import {
  currentMachineCapability,
  evaluateCapabilitySnapshotGuard,
  renderMachineCapabilityControl,
} from "./machine-capability.ts";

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

function makeVm(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-1",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/mac-1/system.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    ati_graphics: true,
    ...over,
  };
}

function makeSnapshot(over: Partial<SnapshotSummary> = {}): SnapshotSummary {
  return {
    id: "snap-1",
    name: "Saved Snapshot",
    path: "/tmp/mac-1/snapshots/snap-1",
    snapshotUuid: "uuid-1",
    snapshotDigest: "0".repeat(64),
    createdUnixMs: 1000,
    ramSizeBytes: 256 * 1024 * 1024,
    romVersion: "v02.28",
    profile: "newworld-native-product-v0228",
    machineFormFactor: "desktop",
    machineCapability: "enhanced",
    clockPolicyMode: "host",
    macAddress: "00:11:22:33:44:55",
    diskCount: 1,
    writableDiskCount: 1,
    ...over,
  };
}

describe("machine capability settings", () => {
  it("defaults missing or unsupported profiles to faithful", () => {
    expect(currentMachineCapability(makeVm())).toBe("faithful");
    expect(currentMachineCapability(makeVm({ machine_capability: "enhanced" }))).toBe("enhanced");
    expect(currentMachineCapability(makeVm({ machine_target: "oldworld", machine_capability: "enhanced" }))).toBe("faithful");
    expect(currentMachineCapability(makeVm({ system_architecture: "newclassic", machine_capability: "enhanced" }))).toBe("faithful");
  });

  it("hides enhanced-only options when switched to faithful and disables control while running", () => {
    const enhancedHtml = renderMachineCapabilityControl(
      makeVm({ machine_capability: "enhanced" }),
      false,
    );
    expect(enhancedHtml).toContain('id="setting-machine-capability"');
    expect(enhancedHtml).toContain("data-enhanced-capability-options");
    expect(enhancedHtml).toContain("release-pinned SheepStation Upgrade Disc");
    expect(enhancedHtml).not.toContain("signed");
    expect(enhancedHtml).not.toContain("data-faithful-capability-note");

    const faithfulHtml = renderMachineCapabilityControl(makeVm(), false);
    expect(faithfulHtml).not.toContain("data-enhanced-capability-options");
    expect(faithfulHtml).toContain("data-faithful-capability-note");
    expect(faithfulHtml).toContain("Installed guest files and disks remain intact");

    const runningStatus: MachineCapabilityStatus = {
      configured: "enhanced",
      effectiveNextStart: "enhanced",
      runningAs: "enhanced",
      supported: true,
      unavailableReason: null,
    };
    const runningHtml = renderMachineCapabilityControl(
      makeVm({ machine_capability: "enhanced" }),
      true,
      runningStatus,
    );
    expect(runningHtml).toMatch(/id="setting-machine-capability"[^>]*disabled/);
    expect(runningHtml).toContain("Shut down this Mac to change its capability profile.");
    expect(runningHtml).toContain("Currently running as SheepStation OS 9.3 (Enhanced).");
  });

  it("refuses Suspended snapshots and requires confirmation for non-suspended snapshots", () => {
    expect(evaluateCapabilitySnapshotGuard([])).toEqual({
      allowed: true,
      requiresConfirmation: false,
      savedSnapshotCount: 0,
    });
    expect(evaluateCapabilitySnapshotGuard([makeSnapshot({ name: "Clean checkpoint" })])).toEqual({
      allowed: true,
      requiresConfirmation: true,
      savedSnapshotCount: 1,
    });
    const suspended = evaluateCapabilitySnapshotGuard([makeSnapshot({ name: "Suspended" })]);
    expect(suspended.allowed).toBe(false);
    if (!suspended.allowed) {
      expect(suspended.reason).toContain("Suspended");
    }
  });
});

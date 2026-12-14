import { describe, expect, it, vi } from "vitest";
import {
  UPDATER_NETWORK_FETCH_ENABLED,
  assessUpdateSnapshotImpact,
  formatUpdateSnapshotWarning,
} from "./app-updater.ts";
import type { UpdateSnapshotImpact } from "./ipc-types.ts";

describe("app-updater offline snapshot guard", () => {
  it("keeps automatic network fetching disabled until M3-4", () => {
    expect(UPDATER_NETWORK_FETCH_ENABLED).toBe(false);
  });

  it("invokes the read-only assess_update_snapshot_impact command", async () => {
    const sample: UpdateSnapshotImpact = {
      blockingWarningRequired: true,
      affectedVms: [
        {
          vmId: "mac-1",
          vmName: "Mac OS 9.2.2",
          snapshotCount: 2,
          hasSuspendedState: true,
          mismatchedBuildIds: ["0.9.9"],
          unreadableCount: 0,
        },
      ],
      totalSnapshots: 2,
      unreadableManifests: 0,
    };
    const invokeMock = vi.fn().mockResolvedValue(sample);

    const result = await assessUpdateSnapshotImpact(invokeMock);

    expect(invokeMock).toHaveBeenCalledWith("assess_update_snapshot_impact");
    expect(result).toEqual(sample);
  });

  it("formats a warning only when blockingWarningRequired is true", () => {
    expect(
      formatUpdateSnapshotWarning({
        blockingWarningRequired: false,
        affectedVms: [],
        totalSnapshots: 0,
        unreadableManifests: 0,
      }),
    ).toBeNull();

    const msg = formatUpdateSnapshotWarning({
      blockingWarningRequired: true,
      affectedVms: [
        {
          vmId: "mac-1",
          vmName: "Workstation",
          snapshotCount: 1,
          hasSuspendedState: true,
          mismatchedBuildIds: [],
          unreadableCount: 1,
        },
      ],
      totalSnapshots: 1,
      unreadableManifests: 1,
    });
    expect(msg).toContain("1 saved snapshot across 1 Mac");
    expect(msg).toContain("1 snapshot manifest(s) could not be read");
  });
});

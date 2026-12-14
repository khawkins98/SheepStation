import type { UpdateSnapshotImpact } from "./ipc-types.ts";

/**
 * Updater network fetching remains disabled until M3-4 publishes Developer ID
 * signed and notarised macOS releases.
 */
export const UPDATER_NETWORK_FETCH_ENABLED = false as const;

export type UpdaterInvoke = <T>(cmd: string, args?: Record<string, unknown>) => Promise<T>;

/**
 * Offline read-only preflight querying the Rust backend for any Macs with
 * saved snapshots or suspended hibernation state that an app upgrade could
 * invalidate.
 */
export async function assessUpdateSnapshotImpact(
  invokeFn: UpdaterInvoke,
): Promise<UpdateSnapshotImpact> {
  return invokeFn<UpdateSnapshotImpact>("assess_update_snapshot_impact");
}

/**
 * Formats a blocking user-facing warning when saved Mac snapshots or
 * unreadable snapshot manifests exist before an app upgrade. Returns `null`
 * when no warning is required.
 */
export function formatUpdateSnapshotWarning(impact: UpdateSnapshotImpact): string | null {
  if (!impact.blockingWarningRequired) {
    return null;
  }
  const macCount = impact.affectedVms.length;
  const macWord = macCount === 1 ? "Mac" : "Macs";
  const snapWord = impact.totalSnapshots === 1 ? "snapshot" : "snapshots";
  const parts = [
    `${impact.totalSnapshots} saved ${snapWord} across ${macCount} ${macWord} may no longer restore after upgrading SheepStation.`,
  ];
  if (impact.unreadableManifests > 0) {
    parts.push(
      `${impact.unreadableManifests} snapshot manifest(s) could not be read and require review before updating.`,
    );
  }
  parts.push("Shut down any suspended Macs before installing an application update.");
  return parts.join(" ");
}

/**
 * Pure formatting, state decisions, and markup for Mac snapshots.
 *
 * Kept independent of DOM globals and Tauri IPC so every user-facing string,
 * disabled-state rule, and escaping contract is verified directly in Vitest.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import type { SnapshotSummary } from "./ipc-types.ts";

export interface RunningSnapshotAction {
  action: "save-snapshot" | "suspend-to-disk";
  label: string;
  title: string;
  disabled: boolean;
}

export interface SnapshotRowView {
  id: string;
  title: string;
  timestamp: string;
  meta: string;
  canRestore: boolean;
  restoreTitle: string;
  canDelete: boolean;
}

export function formatSnapshotTimestamp(createdUnixMs: number): string {
  if (!Number.isFinite(createdUnixMs) || createdUnixMs <= 0) {
    return "Unknown time";
  }
  const date = new Date(createdUnixMs);
  if (Number.isNaN(date.getTime())) {
    return "Unknown time";
  }
  const pad = (n: number) => String(n).padStart(2, "0");
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
}

export function formatSnapshotRam(ramSizeBytes: number): string {
  if (!Number.isFinite(ramSizeBytes) || ramSizeBytes <= 0) {
    return "0 MB RAM";
  }
  const mib = Math.round(ramSizeBytes / (1024 * 1024));
  if (mib >= 1024 && mib % 1024 === 0) {
    return `${mib / 1024} GB RAM`;
  }
  return `${mib} MB RAM`;
}

export function shortSnapshotDigest(snapshotDigest: string): string {
  const trimmed = snapshotDigest.trim().toLowerCase();
  if (!trimmed) return "unknown";
  return trimmed.slice(0, 12);
}

export function snapshotDisplayTitle(snapshot: SnapshotSummary): string {
  const named = snapshot.name?.trim();
  if (named) return named;
  if (snapshot.createdUnixMs > 0) {
    return `Snapshot · ${formatSnapshotTimestamp(snapshot.createdUnixMs)}`;
  }
  return snapshot.id;
}

export function snapshotMetaLine(snapshot: SnapshotSummary): string {
  const parts = [
    formatSnapshotRam(snapshot.ramSizeBytes),
    `Digest ${shortSnapshotDigest(snapshot.snapshotDigest)}`,
  ];
  if (snapshot.romVersion.trim()) {
    parts.push(`ROM ${snapshot.romVersion.trim()}`);
  }
  if (snapshot.writableDiskCount > 0) {
    parts.push(
      snapshot.writableDiskCount === 1
        ? "1 disk"
        : `${snapshot.writableDiskCount} disks`,
    );
  }
  return parts.join(" · ");
}

export function runningSnapshotActions(isBusy: boolean): RunningSnapshotAction[] {
  return [
    {
      action: "save-snapshot",
      label: "Save Snapshot",
      title: "Capture this running Mac's memory, devices, and disk state.",
      disabled: isBusy,
    },
    {
      action: "suspend-to-disk",
      label: "Suspend & Close",
      title: "Save a snapshot of this Mac to disk and stop it cleanly.",
      disabled: isBusy,
    },
  ];
}

export function snapshotRowView(
  snapshot: SnapshotSummary,
  options: { isRunning: boolean; isBusy: boolean },
): SnapshotRowView {
  const canRestore = !options.isRunning && !options.isBusy;
  const restoreTitle = options.isBusy
    ? "Another snapshot action is in progress for this Mac."
    : options.isRunning
      ? "Shut down or suspend this Mac before restoring a snapshot."
      : "Restore this Mac from this snapshot.";
  return {
    id: snapshot.id,
    title: snapshotDisplayTitle(snapshot),
    timestamp: formatSnapshotTimestamp(snapshot.createdUnixMs),
    meta: snapshotMetaLine(snapshot),
    canRestore,
    restoreTitle,
    canDelete: !options.isBusy,
  };
}

export function snapshotEmptyMessage(isRunning: boolean): string {
  return isRunning
    ? "No snapshots yet. Save a snapshot or suspend this Mac to capture its memory and disk state."
    : "No snapshots yet. Start this Mac to save a snapshot or suspend it to disk.";
}

export function renderSnapshotsSection(options: {
  macId: string;
  isRunning: boolean;
  isBusy: boolean;
  busyLabel?: string | null;
  snapshots: SnapshotSummary[];
  resyncRtc: boolean;
  loaded: boolean;
}): string {
  const idAttr = escapeAttr(options.macId);
  const countBadge = options.snapshots.length > 0
    ? `<span class="snapshots-panel__count">${options.snapshots.length}</span>`
    : "";
  const busyStatus = options.isBusy && options.busyLabel
    ? `<div class="snapshots-panel__status" role="status">${escapeHtml(options.busyLabel)}</div>`
    : "";
  const resyncToggle = !options.isRunning && options.snapshots.length > 0
    ? `<label class="snapshots-panel__toggle">
        <input type="checkbox" data-snapshot-resync-rtc="${idAttr}"${options.resyncRtc ? " checked" : ""}${options.isBusy ? " disabled" : ""} />
        <span>Sync Mac clock to host time</span>
      </label>`
    : "";

  let body: string;
  if (!options.loaded && options.snapshots.length === 0) {
    body = `<p class="ss-text-muted snapshots-panel__empty">Loading snapshots…</p>`;
  } else if (options.snapshots.length === 0) {
    body = `<p class="ss-text-muted snapshots-panel__empty">${escapeHtml(snapshotEmptyMessage(options.isRunning))}</p>`;
  } else {
    const items = options.snapshots.map((snapshot) => {
      const row = snapshotRowView(snapshot, {
        isRunning: options.isRunning,
        isBusy: options.isBusy,
      });
      const snapIdAttr = escapeAttr(row.id);
      return `
        <li class="snapshot-row" data-snapshot-id="${snapIdAttr}">
          <div class="snapshot-row__info">
            <div class="snapshot-row__title">${escapeHtml(row.title)}</div>
            <div class="snapshot-row__meta ss-text-muted">${escapeHtml(row.timestamp)} · ${escapeHtml(row.meta)}</div>
          </div>
          <div class="snapshot-row__actions">
            <button class="btn btn-secondary btn-sm"
                    data-action="restore-snapshot"
                    data-id="${idAttr}"
                    data-snapshot-id="${snapIdAttr}"
                    title="${escapeAttr(row.restoreTitle)}"${row.canRestore ? "" : " disabled"}>Restore</button>
            <button class="btn btn-secondary btn-sm btn-danger-hover"
                    data-action="delete-snapshot"
                    data-id="${idAttr}"
                    data-snapshot-id="${snapIdAttr}"
                    title="Delete this snapshot from disk."${row.canDelete ? "" : " disabled"}>Delete</button>
          </div>
        </li>`;
    }).join("");
    body = `<ul class="snapshots-panel__list">${items}</ul>`;
  }

  return `
    <section class="snapshots-panel" aria-label="Mac snapshots">
      <div class="snapshots-panel__header">
        <strong class="snapshots-panel__heading">Snapshots${countBadge}</strong>
        ${resyncToggle}
      </div>
      ${busyStatus}
      ${body}
    </section>`;
}

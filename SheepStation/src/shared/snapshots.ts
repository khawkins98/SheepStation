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
  meta: string;
  canRestore: boolean;
  /** The suspended session is resumed, not gone back to: it is the same action as the main button. */
  restoreLabel: "Resume" | "Restore";
  restoreTitle: string;
  canDelete: boolean;
}

export const SUSPENDED_SNAPSHOT_NAME = "Suspended";

export function isSuspendedSnapshot(snapshot: SnapshotSummary): boolean {
  return snapshot.name?.trim() === SUSPENDED_SNAPSHOT_NAME;
}

export function findActiveSuspendedSnapshot(snapshots: SnapshotSummary[]): SnapshotSummary | null {
  return snapshots.find((snapshot) => isSuspendedSnapshot(snapshot)) ?? null;
}

export function primaryLaunchButtonLabel(hasSuspendedSnapshot: boolean): string {
  return hasSuspendedSnapshot ? "Resume" : "Start Up";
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

export function snapshotDisplayTitle(snapshot: SnapshotSummary): string {
  const named = snapshot.name?.trim();
  if (named) return named;
  if (snapshot.createdUnixMs > 0) {
    return `Snapshot · ${formatSnapshotTimestamp(snapshot.createdUnixMs)}`;
  }
  return snapshot.id;
}

export function snapshotMetaLine(snapshot: SnapshotSummary): string {
  // An unnamed snapshot already shows its time as the title.
  const parts = snapshot.name?.trim() ? [formatSnapshotTimestamp(snapshot.createdUnixMs)] : [];
  parts.push(formatSnapshotRam(snapshot.ramSizeBytes));
  if (snapshot.writableDiskCount > 0) {
    parts.push(
      snapshot.writableDiskCount === 1
        ? "1 disk"
        : `${snapshot.writableDiskCount} disks`,
    );
  }
  return parts.join(" · ");
}

export function runningSnapshotActions(isBusy: boolean, restriction?: string | null): RunningSnapshotAction[] {
  return [
    {
      action: "save-snapshot",
      label: "Save Snapshot",
      title: restriction ?? "Capture this running Mac's memory, devices, and disk state.",
      disabled: isBusy || Boolean(restriction),
    },
    {
      action: "suspend-to-disk",
      label: "Suspend & Close",
      title: restriction ?? "Save a snapshot of this Mac to disk and stop it cleanly.",
      disabled: isBusy || Boolean(restriction),
    },
  ];
}

export function snapshotRowView(
  snapshot: SnapshotSummary,
  options: { isRunning: boolean; isBusy: boolean; restoreRestriction?: string | null },
): SnapshotRowView {
  const canRestore = !options.isRunning && !options.isBusy && !options.restoreRestriction;
  const restoreTitle = options.isBusy
    ? "Another snapshot action is in progress for this Mac."
    : options.isRunning
      ? "Shut down or suspend this Mac before restoring a snapshot."
      : isSuspendedSnapshot(snapshot)
        ? "Continue where you left off."
        : "Restore this Mac from this snapshot.";
  return {
    id: snapshot.id,
    title: snapshotDisplayTitle(snapshot),
    meta: snapshotMetaLine(snapshot),
    canRestore,
    restoreLabel: isSuspendedSnapshot(snapshot) ? "Resume" : "Restore",
    restoreTitle: options.restoreRestriction ?? restoreTitle,
    canDelete: !options.isBusy,
  };
}

export function snapshotEmptyMessage(isRunning: boolean): string {
  return isRunning
    ? "No snapshots yet. Save a snapshot or suspend this Mac to capture its memory and disk state."
    : "No snapshots yet. Start this Mac to save a snapshot or suspend it to disk.";
}

export type SnapshotActionKind = "save" | "suspend" | "restore" | "delete";

const SNAPSHOT_ACTION_LEAD: Record<SnapshotActionKind, string> = {
  save: "Couldn't save snapshot",
  suspend: "Couldn't suspend this Mac",
  restore: "Couldn't restore this Mac from snapshot",
  delete: "Couldn't delete snapshot",
};

const REDUNDANT_SNAPSHOT_ERROR_PREFIXES = [
  /^couldn't save snapshot:\s*/i,
  /^couldn't suspend this mac:\s*/i,
  /^couldn't restore this mac from snapshot:\s*/i,
  /^couldn't delete snapshot:\s*/i,
  /^could not save snapshot:\s*/i,
  /^could not suspend this mac:\s*/i,
  /^could not restore this mac from snapshot:\s*/i,
  /^could not delete snapshot:\s*/i,
  /^error:\s*/i,
  /^snapshot (?:save|suspend|restore|delete) (?:failed|refused):\s*/i,
  /^snapshot (?:failed|refused):\s*/i,
  /^refused:\s*/i,
];

function extractRawSnapshotError(rawError: unknown): string {
  if (rawError instanceof Error) {
    return rawError.message.trim();
  }
  if (typeof rawError === "string") {
    return rawError.trim();
  }
  if (
    typeof rawError === "object"
    && rawError !== null
    && "message" in rawError
    && typeof (rawError as { message: unknown }).message === "string"
  ) {
    return (rawError as { message: string }).message.trim();
  }
  if (rawError === null || rawError === undefined) {
    return "";
  }
  return String(rawError).trim();
}

function stripRedundantSnapshotErrorPrefixes(message: string): string {
  let cleaned = message.trim();
  let changed = true;
  while (changed && cleaned.length > 0) {
    changed = false;
    for (const prefix of REDUNDANT_SNAPSHOT_ERROR_PREFIXES) {
      const next = cleaned.replace(prefix, "").trim();
      if (next !== cleaned) {
        cleaned = next;
        changed = true;
      }
    }
  }
  return cleaned;
}

/**
 * Formats snapshot save, suspend, and restore failures into plain-language,
 * actionable user messages using Mac vocabulary.
 */
export function formatSnapshotActionError(
  action: SnapshotActionKind,
  rawError: unknown,
): string {
  const lead = SNAPSHOT_ACTION_LEAD[action];
  const raw = extractRawSnapshotError(rawError);

  if ((action === "save" || action === "suspend") && /extfs has open host file handles/i.test(raw)) {
    return `${lead}: close any open files in the Shared Folder inside Mac OS and try again.`;
  }

  if (/in-flight dma/i.test(raw)) {
    return `${lead}: Mac OS is busy with disk or network activity right now. Wait a moment and try again.`;
  }

  if (action === "restore" && /sha256 mismatch|modified disk refused|size mismatch/i.test(raw)) {
    return `${lead}: a disk image changed since this snapshot was saved, so SheepStation refused to restore it.`;
  }

  if (action === "restore" && /format_version mismatch|schema_version|unsupported .*version/i.test(raw)) {
    return `${lead}: this snapshot was created by an incompatible version of SheepStation and cannot be restored.`;
  }

  if ((action === "save" || action === "suspend") && /not running|not connected/i.test(raw)) {
    return `${lead}: this Mac isn't running. Start this Mac first and try again.`;
  }

  if (
    action === "restore"
    && /^snapshot restore failed during mac startup\.?$/i.test(raw)
  ) {
    return `${lead}: this Mac exited during startup.`;
  }

  const cleaned = stripRedundantSnapshotErrorPrefixes(raw)
    // Normalize any unsanitized backend wording to Mac vocabulary.
    .replace(/\bvirtual machines\b/gi, "Macs")
    .replace(/\bvirtual machine\b/gi, "Mac")
    .replace(/\b[V]Ms\b/g, "Macs")
    .replace(/\b[V]M\b/g, "Mac");

  if (!cleaned || /^snapshot (?:save|suspend|restore|delete) (?:failed|refused)\.?$/i.test(cleaned)) {
    return `${lead}.`;
  }

  return `${lead}: ${cleaned}`;
}

export function renderSnapshotsSection(options: {
  macId: string;
  isRunning: boolean;
  isBusy: boolean;
  busyLabel?: string | null;
  saveRestriction?: string | null;
  restoreRestriction?: string | null;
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
    body = options.saveRestriction ? "" : `<p class="ss-text-muted snapshots-panel__empty">${escapeHtml(snapshotEmptyMessage(options.isRunning))}</p>`;
  } else {
    const items = options.snapshots.map((snapshot) => {
      const row = snapshotRowView(snapshot, {
        isRunning: options.isRunning,
        isBusy: options.isBusy,
        restoreRestriction: options.restoreRestriction,
      });
      const snapIdAttr = escapeAttr(row.id);
      return `
        <li class="snapshot-row" data-snapshot-id="${snapIdAttr}">
          <div class="snapshot-row__info">
            <div class="snapshot-row__title">${escapeHtml(row.title)}</div>
            <div class="snapshot-row__meta ss-text-muted">${escapeHtml(row.meta)}</div>
          </div>
          <div class="snapshot-row__actions">
            <button class="btn btn-secondary btn-sm"
                    data-action="restore-snapshot"
                    data-id="${idAttr}"
                    data-snapshot-id="${snapIdAttr}"
                    title="${escapeAttr(row.restoreTitle)}"${row.canRestore ? "" : " disabled"}>${row.restoreLabel}</button>
            <button class="btn btn-secondary btn-sm btn-danger-hover"
                    data-action="delete-snapshot"
                    data-id="${idAttr}"
                    data-snapshot-id="${snapIdAttr}"
                    title="Delete this snapshot from disk."${row.canDelete ? "" : " disabled"}>Delete</button>
          </div>
        </li>`;
    }).join("");
    body = `${options.isRunning && !options.saveRestriction ? '<p class="ss-text-muted snapshots-panel__empty">Shut down or suspend this Mac to restore a snapshot.</p>' : ""}<ul class="snapshots-panel__list">${items}</ul>`;
  }

  return `
    <section class="snapshots-panel" aria-label="Mac snapshots">
      <div class="snapshots-panel__header">
        <strong class="snapshots-panel__heading">Snapshots${countBadge}</strong>
        ${resyncToggle}
      </div>
      ${busyStatus}
      ${options.saveRestriction ? `<p class="ss-text-muted snapshots-panel__empty">${escapeHtml(options.saveRestriction)}</p>` : ""}
      ${body}
    </section>`;
}
